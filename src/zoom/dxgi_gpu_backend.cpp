#include "zoom/dxgi_gpu_backend.hpp"

#include "core/logger.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d10.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#ifndef WS_EX_NOREDIRECTIONBITMAP
#define WS_EX_NOREDIRECTIONBITMAP 0x00200000L
#endif

namespace sz {

namespace {

constexpr DWORD kWdaExcludeFromCapture = 0x00000011;
constexpr wchar_t kOverlayWindowClass[] = L"SmoothZoomDxgiOverlayClass";
constexpr float kZoomActiveEps = 1.0005f;
constexpr int kMaxConsecutiveFailures = 12;

template <typename Fn>
Fn load_proc(HMODULE mod, const char* proc_name) noexcept {
    if (!mod) return nullptr;
    FARPROC raw = GetProcAddress(mod, proc_name);
    Fn fn = nullptr;
    if (raw) {
        std::memcpy(&fn, &raw, sizeof(fn));
    }
    return fn;
}

std::string wide_to_utf8(const wchar_t* wstr) {
    if (!wstr || wstr[0] == L'\0') return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<std::size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}

// Lightweight RAII COM smart pointer (avoids WRL dependency on MinGW).
template <typename T>
class ComPtr {
public:
    ComPtr() noexcept = default;
    ~ComPtr() noexcept { reset(); }

    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    ComPtr(ComPtr&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            reset();
            ptr_ = other.ptr_;
            other.ptr_ = nullptr;
        }
        return *this;
    }

    void reset(T* p = nullptr) noexcept {
        if (ptr_) {
            ptr_->Release();
        }
        ptr_ = p;
    }

    T* get() const noexcept { return ptr_; }
    T* operator->() const noexcept { return ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

    T** put() noexcept {
        reset();
        return &ptr_;
    }

    void** put_void() noexcept {
        reset();
        return reinterpret_cast<void**>(&ptr_);
    }

    template <typename U>
    HRESULT as(ComPtr<U>& out) const noexcept {
        if (!ptr_) return E_POINTER;
        return ptr_->QueryInterface(__uuidof(U), out.put_void());
    }

private:
    T* ptr_ = nullptr;
};

struct alignas(16) UpscaleCB {
    float src_size[2];      // virtual atlas width, height
    float src_origin[2];    // virtual atlas desktop top-left (left, top)
    float mon_origin[2];    // current monitor desktop top-left (left, top)
    float offset_xy[2];     // sub-pixel zoom transform offset (offset_xf, offset_yf)
    float inv_zoom;         // 1.0f / zoom
    float pad[3];
};

struct alignas(16) CasCB {
    float tex_size[2];      // monitor backbuffer width, height
    float eff_sharpness;    // effective CAS sharpness [0..1]
    float pad;
};

// Shared vertex shader: fullscreen triangle via SV_VertexID (no vertex buffer needed).
constexpr const char kVsSource[] = R"(
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut vs_main(uint vid : SV_VertexID) {
    VSOut o;
    o.uv = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(o.uv.x * 2.0 - 1.0, 1.0 - o.uv.y * 2.0, 0.0, 1.0);
    return o;
}
)";

// Pass 1: 16-tap Anti-Ringing Catmull-Rom Bicubic upscaler.
// Reconstructs crisp diagonal UI/text strokes with zero staircase aliasing and clamps to the
// local 2x2 texel envelope to eliminate ringing halos on high-contrast code/text editors.
constexpr const char kPsUpscaleSource[] = R"(
Texture2D<float4> srcTex : register(t0);

cbuffer UpscaleParams : register(b0) {
    float2 src_size;
    float2 src_origin;
    float2 mon_origin;
    float2 offset_xy;
    float  inv_zoom;
    float3 _pad0;
};

float4 ps_upscale(float4 sv_pos : SV_Position) : SV_Target {
    // Convert output monitor pixel center -> virtual screen coord -> source desktop coord -> source texel coord
    float2 screen_pos = mon_origin + sv_pos.xy;
    float2 desktop_pos = offset_xy + screen_pos * inv_zoom;
    float2 tc = (desktop_pos - src_origin) - 0.5;

    float2 base_f = floor(tc);
    float2 f = tc - base_f;
    float2 f2 = f * f;
    float2 f3 = f2 * f;

    // Catmull-Rom (Keys a = -0.5) cubic interpolation weights
    float2 w0 = -0.5 * f3 + 1.0 * f2 - 0.5 * f;
    float2 w1 =  1.5 * f3 - 2.5 * f2 + 1.0;
    float2 w2 = -1.5 * f3 + 2.0 * f2 + 0.5 * f;
    float2 w3 =  0.5 * f3 - 0.5 * f2;

    float wx[4] = { w0.x, w1.x, w2.x, w3.x };
    float wy[4] = { w0.y, w1.y, w2.y, w3.y };

    int2 base = int2(base_f);
    int2 max_coord = int2(src_size) - int2(1, 1);

    float3 sum = float3(0.0, 0.0, 0.0);
    float3 min_c = float3(1.0, 1.0, 1.0);
    float3 max_c = float3(0.0, 0.0, 0.0);

    [unroll]
    for (int j = 0; j < 4; ++j) {
        int cy = clamp(base.y + (j - 1), 0, max_coord.y);
        float3 row_sum = float3(0.0, 0.0, 0.0);
        [unroll]
        for (int i = 0; i < 4; ++i) {
            int cx = clamp(base.x + (i - 1), 0, max_coord.x);
            float3 s = srcTex.Load(int3(cx, cy, 0)).rgb;
            row_sum += s * wx[i];
            if ((i == 1 || i == 2) && (j == 1 || j == 2)) {
                min_c = min(min_c, s);
                max_c = max(max_c, s);
            }
        }
        sum += row_sum * wy[j];
    }

    // Strict anti-ringing clamp prevents dark/bright halos around high-contrast text
    float3 res = clamp(sum, min_c, max_c);
    return float4(res, 1.0);
}
)";

// Pass 2: AMD FidelityFX CAS (Contrast Adaptive Sharpening) in output screen space.
// Adaptively sharpens blurred low-contrast edges while throttling already-sharp transitions.
constexpr const char kPsCasSource[] = R"(
Texture2D<float4> upTex : register(t0);

cbuffer CasParams : register(b0) {
    float2 tex_size;
    float  eff_sharpness;
    float  _pad0;
};

float4 ps_cas(float4 sv_pos : SV_Position) : SV_Target {
    int2 p = int2(sv_pos.xy);
    int2 maxp = int2(tex_size) - int2(1, 1);

    float3 e = upTex.Load(int3(clamp(p, int2(0, 0), maxp), 0)).rgb;
    if (eff_sharpness <= 0.001) {
        return float4(e, 1.0);
    }

    float3 a = upTex.Load(int3(clamp(p + int2(-1, -1), int2(0, 0), maxp), 0)).rgb;
    float3 b = upTex.Load(int3(clamp(p + int2( 0, -1), int2(0, 0), maxp), 0)).rgb;
    float3 c = upTex.Load(int3(clamp(p + int2( 1, -1), int2(0, 0), maxp), 0)).rgb;
    float3 d = upTex.Load(int3(clamp(p + int2(-1,  0), int2(0, 0), maxp), 0)).rgb;
    float3 f = upTex.Load(int3(clamp(p + int2( 1,  0), int2(0, 0), maxp), 0)).rgb;
    float3 g = upTex.Load(int3(clamp(p + int2(-1,  1), int2(0, 0), maxp), 0)).rgb;
    float3 h = upTex.Load(int3(clamp(p + int2( 0,  1), int2(0, 0), maxp), 0)).rgb;
    float3 i = upTex.Load(int3(clamp(p + int2( 1,  1), int2(0, 0), maxp), 0)).rgb;

    // Soft min and max across cross + 3x3 corners
    float3 mnRGB = min(min(min(d, e), min(f, b)), h);
    float3 mnRGB2 = min(mnRGB, min(min(a, c), min(g, i)));
    mnRGB += mnRGB2;

    float3 mxRGB = max(max(max(d, e), max(f, b)), h);
    float3 mxRGB2 = max(mxRGB, max(max(a, c), max(g, i)));
    mxRGB += mxRGB2;

    float3 inv_mx = 1.0 / max(mxRGB, float3(1e-5, 1e-5, 1e-5));
    float3 ampRGB = saturate(min(mnRGB, 2.0 - mxRGB) * inv_mx);
    ampRGB = sqrt(ampRGB);

    float peak = -1.0 / lerp(8.0, 5.0, saturate(eff_sharpness));
    float3 wRGB = ampRGB * peak;
    float3 inv_weight = 1.0 / (1.0 + 4.0 * wRGB);

    float3 outRGB = saturate(((b + d + f + h) * wRGB + e) * inv_weight);
    return float4(outRGB, 1.0);
}
)";

LRESULT CALLBACK overlay_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ERASEBKGND:
            return 1;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

using D3D11CreateDeviceFn = HRESULT(WINAPI*)(
    IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
    ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
using CreateDXGIFactory1Fn = HRESULT(WINAPI*)(REFIID, void**);
using D3DCompileFn = HRESULT(WINAPI*)(
    LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR,
    UINT, UINT, ID3DBlob**, ID3DBlob**);
using DCompositionCreateDeviceFn = HRESULT(WINAPI*)(IDXGIDevice*, REFIID, void**);

} // namespace

struct DxgiGpuBackend::Impl {
    struct OutputSlot {
        Rect bounds{};
        ComPtr<IDXGIOutput1> output1;
        ComPtr<IDXGIOutputDuplication> dupl;
        ComPtr<ID3D11Texture2D> desktop_copy_tex;
        ComPtr<ID3D11ShaderResourceView> desktop_copy_srv;

        ComPtr<ID3D11Texture2D> upscaled_tex;
        ComPtr<ID3D11RenderTargetView> upscaled_rtv;
        ComPtr<ID3D11ShaderResourceView> upscaled_srv;

        ComPtr<IDXGISwapChain1> swap_chain;
        ComPtr<ID3D11RenderTargetView> backbuffer_rtv;

        ComPtr<IDCompositionTarget> dcomp_target;
        ComPtr<IDCompositionVisual> dcomp_visual;

        HWND hwnd = nullptr;
        bool has_frame = false;
    };

    HMODULE d3d11_mod = nullptr;
    HMODULE dxgi_mod = nullptr;
    HMODULE compiler_mod = nullptr;
    HMODULE dcomp_mod = nullptr;

    D3D11CreateDeviceFn fn_d3d11_create = nullptr;
    CreateDXGIFactory1Fn fn_create_factory = nullptr;
    D3DCompileFn fn_d3d_compile = nullptr;
    DCompositionCreateDeviceFn fn_dcomp_create = nullptr;

    ComPtr<IDXGIFactory2> factory2;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDCompositionDevice> dcomp_device;
    D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;

    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps_upscale;
    ComPtr<ID3D11PixelShader> ps_cas;
    ComPtr<ID3D11Buffer> upscale_cb;
    ComPtr<ID3D11Buffer> cas_cb;
    ComPtr<ID3D11RasterizerState> rs_state;
    ComPtr<ID3D11BlendState> blend_state;
    ComPtr<ID3D11DepthStencilState> ds_state;

    std::vector<OutputSlot> outputs;
    Rect virtual_bounds{};
    ComPtr<ID3D11Texture2D> atlas_tex;
    ComPtr<ID3D11ShaderResourceView> atlas_srv;

    bool class_registered = false;
    bool initialized = false;
    bool overlays_visible = false;
    bool display_dirty = false;
    bool force_redraw = false;
    float sharpen_strength = 0.75f;
    int consecutive_failures = 0;

    bool load_dlls() {
        if (!d3d11_mod) d3d11_mod = LoadLibraryW(L"d3d11.dll");
        if (!dxgi_mod) dxgi_mod = LoadLibraryW(L"dxgi.dll");
        if (!compiler_mod) compiler_mod = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!dcomp_mod) dcomp_mod = LoadLibraryW(L"dcomp.dll");

        if (!d3d11_mod || !dxgi_mod || !compiler_mod || !dcomp_mod) {
            SZ_LOG_WARN("DxgiGpu",
                        "Required DLL missing (d3d11={}, dxgi={}, d3dcompiler_47={}, dcomp={})",
                        d3d11_mod != nullptr,
                        dxgi_mod != nullptr,
                        compiler_mod != nullptr,
                        dcomp_mod != nullptr);
            return false;
        }

        fn_d3d11_create = load_proc<D3D11CreateDeviceFn>(d3d11_mod, "D3D11CreateDevice");
        fn_create_factory = load_proc<CreateDXGIFactory1Fn>(dxgi_mod, "CreateDXGIFactory1");
        fn_d3d_compile = load_proc<D3DCompileFn>(compiler_mod, "D3DCompile");
        fn_dcomp_create = load_proc<DCompositionCreateDeviceFn>(dcomp_mod, "DCompositionCreateDevice");

        if (!fn_d3d11_create || !fn_create_factory || !fn_d3d_compile || !fn_dcomp_create) {
            SZ_LOG_WARN("DxgiGpu", "Failed to resolve one or more D3D11/DXGI/DComp entry points");
            return false;
        }
        return true;
    }

    void unload_compiler_dll() noexcept {
        fn_d3d_compile = nullptr;
        if (compiler_mod) {
            FreeLibrary(compiler_mod);
            compiler_mod = nullptr;
        }
    }

    void unload_dlls() noexcept {
        // Unload shader compiler immediately; keep system graphics DLLs (d3d11/dxgi/dcomp) resident
        // for process lifetime because GPU drivers may maintain internal worker threads inside them.
        unload_compiler_dll();
    }

    bool compile_shader(const char* src, const char* entry, const char* target, ComPtr<ID3DBlob>& out_blob) {
        ComPtr<ID3DBlob> err_blob;
        const HRESULT hr = fn_d3d_compile(
            src,
            std::strlen(src),
            entry,
            nullptr,
            nullptr,
            entry,
            target,
            D3DCOMPILE_OPTIMIZATION_LEVEL3,
            0,
            out_blob.put(),
            err_blob.put());
        if (FAILED(hr)) {
            std::string err_msg;
            if (err_blob && err_blob->GetBufferPointer() && err_blob->GetBufferSize() > 0) {
                err_msg.assign(static_cast<const char*>(err_blob->GetBufferPointer()),
                               err_blob->GetBufferSize());
            }
            SZ_LOG_ERROR("DxgiGpu", "HLSL compile failed for {} ({}): hr=0x{:08X} {}",
                         entry, target, static_cast<unsigned>(hr), err_msg);
            return false;
        }
        return true;
    }

    bool create_pipeline() {
        const char* vs_profile = (feature_level >= D3D_FEATURE_LEVEL_11_0) ? "vs_5_0" : "vs_4_0";
        const char* ps_profile = (feature_level >= D3D_FEATURE_LEVEL_11_0) ? "ps_5_0" : "ps_4_0";

        ComPtr<ID3DBlob> vs_blob;
        ComPtr<ID3DBlob> ps_up_blob;
        ComPtr<ID3DBlob> ps_cas_blob;
        if (!compile_shader(kVsSource, "vs_main", vs_profile, vs_blob) ||
            !compile_shader(kPsUpscaleSource, "ps_upscale", ps_profile, ps_up_blob) ||
            !compile_shader(kPsCasSource, "ps_cas", ps_profile, ps_cas_blob)) {
            return false;
        }

        if (FAILED(device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, vs.put())) ||
            FAILED(device->CreatePixelShader(ps_up_blob->GetBufferPointer(), ps_up_blob->GetBufferSize(), nullptr, ps_upscale.put())) ||
            FAILED(device->CreatePixelShader(ps_cas_blob->GetBufferPointer(), ps_cas_blob->GetBufferSize(), nullptr, ps_cas.put()))) {
            SZ_LOG_ERROR("DxgiGpu", "Failed to create D3D11 shader objects");
            return false;
        }

        D3D11_BUFFER_DESC cb_desc{};
        cb_desc.Usage = D3D11_USAGE_DYNAMIC;
        cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cb_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        cb_desc.ByteWidth = sizeof(UpscaleCB);
        if (FAILED(device->CreateBuffer(&cb_desc, nullptr, upscale_cb.put()))) {
            return false;
        }

        cb_desc.ByteWidth = sizeof(CasCB);
        if (FAILED(device->CreateBuffer(&cb_desc, nullptr, cas_cb.put()))) {
            return false;
        }

        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode = D3D11_FILL_SOLID;
        rs.CullMode = D3D11_CULL_NONE;
        rs.DepthClipEnable = FALSE;
        if (FAILED(device->CreateRasterizerState(&rs, rs_state.put()))) {
            return false;
        }

        D3D11_BLEND_DESC bs{};
        bs.RenderTarget[0].BlendEnable = FALSE;
        bs.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device->CreateBlendState(&bs, blend_state.put()))) {
            return false;
        }

        D3D11_DEPTH_STENCIL_DESC ds{};
        ds.DepthEnable = FALSE;
        ds.StencilEnable = FALSE;
        if (FAILED(device->CreateDepthStencilState(&ds, ds_state.put()))) {
            return false;
        }
        return true;
    }

    void release_duplications() noexcept {
        for (auto& out : outputs) {
            out.dupl.reset();
            out.has_frame = false;
        }
    }

    void hide_overlays() noexcept {
        for (auto& out : outputs) {
            if (out.hwnd) {
                ShowWindow(out.hwnd, SW_HIDE);
            }
        }
        overlays_visible = false;
    }

    void destroy_outputs() noexcept {
        hide_overlays();
        release_duplications();
        atlas_srv.reset();
        atlas_tex.reset();
        for (auto& out : outputs) {
            if (out.dcomp_visual) {
                out.dcomp_visual->SetContent(nullptr);
            }
            out.dcomp_visual.reset();
            out.dcomp_target.reset();
            out.backbuffer_rtv.reset();
            out.swap_chain.reset();
            out.upscaled_srv.reset();
            out.upscaled_rtv.reset();
            out.upscaled_tex.reset();
            out.desktop_copy_srv.reset();
            out.desktop_copy_tex.reset();
            out.output1.reset();
            if (out.hwnd) {
                DestroyWindow(out.hwnd);
                out.hwnd = nullptr;
            }
        }
        outputs.clear();
        if (dcomp_device) {
            dcomp_device->Commit();
        }
        virtual_bounds = Rect{};
    }

    bool ensure_window_class() {
        if (class_registered) return true;
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = overlay_wnd_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kOverlayWindowClass;
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            SZ_LOG_ERROR("DxgiGpu", "RegisterClassExW failed (Win32 error {})", GetLastError());
            return false;
        }
        class_registered = true;
        return true;
    }

    bool rebuild_outputs() {
        destroy_outputs();
        if (!adapter || !device || !factory2 || !dcomp_device) {
            return false;
        }
        if (!ensure_window_class()) {
            return false;
        }

        const HINSTANCE hinst = GetModuleHandleW(nullptr);
        bool bounds_init = false;

        for (UINT idx = 0;; ++idx) {
            ComPtr<IDXGIOutput> output;
            const HRESULT hr_enum = adapter->EnumOutputs(idx, output.put());
            if (hr_enum == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            if (FAILED(hr_enum) || !output) {
                continue;
            }

            DXGI_OUTPUT_DESC desc{};
            if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) {
                continue;
            }

            ComPtr<IDXGIOutput1> output1;
            if (FAILED(output.as(output1))) {
                continue;
            }

            const Rect mon{
                static_cast<int>(desc.DesktopCoordinates.left),
                static_cast<int>(desc.DesktopCoordinates.top),
                static_cast<int>(desc.DesktopCoordinates.right),
                static_cast<int>(desc.DesktopCoordinates.bottom),
            };
            if (!mon.is_valid()) {
                continue;
            }

            OutputSlot slot;
            slot.bounds = mon;
            slot.output1 = std::move(output1);

            const DWORD ex_style = WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT |
                                   WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
            slot.hwnd = CreateWindowExW(
                ex_style,
                kOverlayWindowClass,
                L"SmoothZoomOverlay",
                WS_POPUP,
                mon.left,
                mon.top,
                mon.width(),
                mon.height(),
                nullptr,
                nullptr,
                hinst,
                nullptr);
            if (!slot.hwnd) {
                SZ_LOG_ERROR("DxgiGpu", "CreateWindowExW failed for monitor {} (err={})", idx, GetLastError());
                destroy_outputs();
                return false;
            }

            // CRITICAL: Exclude our overlay from DXGI Desktop Duplication so there is ZERO mirror feedback!
            if (!SetWindowDisplayAffinity(slot.hwnd, kWdaExcludeFromCapture)) {
                SZ_LOG_ERROR("DxgiGpu",
                             "SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE) failed (err={}); aborting DXGI overlay to prevent feedback loop",
                             GetLastError());
                DestroyWindow(slot.hwnd);
                slot.hwnd = nullptr;
                destroy_outputs();
                return false;
            }

            // Create DirectComposition flip-discard swapchain
            DXGI_SWAP_CHAIN_DESC1 sc_desc{};
            sc_desc.Width = static_cast<UINT>(mon.width());
            sc_desc.Height = static_cast<UINT>(mon.height());
            sc_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            sc_desc.SampleDesc.Count = 1;
            sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sc_desc.BufferCount = 2;
            sc_desc.Scaling = DXGI_SCALING_STRETCH;
            sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            sc_desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

            HRESULT hr = factory2->CreateSwapChainForComposition(device.get(), &sc_desc, nullptr, slot.swap_chain.put());
            if (FAILED(hr)) {
                SZ_LOG_ERROR("DxgiGpu", "CreateSwapChainForComposition failed (hr=0x{:08X})", static_cast<unsigned>(hr));
                DestroyWindow(slot.hwnd);
                slot.hwnd = nullptr;
                destroy_outputs();
                return false;
            }

            ComPtr<ID3D11Texture2D> backbuffer;
            hr = slot.swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D), backbuffer.put_void());
            if (FAILED(hr) || FAILED(device->CreateRenderTargetView(backbuffer.get(), nullptr, slot.backbuffer_rtv.put()))) {
                SZ_LOG_ERROR("DxgiGpu", "Failed to create swapchain backbuffer RTV (hr=0x{:08X})", static_cast<unsigned>(hr));
                DestroyWindow(slot.hwnd);
                slot.hwnd = nullptr;
                destroy_outputs();
                return false;
            }

            hr = dcomp_device->CreateTargetForHwnd(slot.hwnd, TRUE, slot.dcomp_target.put());
            if (FAILED(hr) ||
                FAILED(dcomp_device->CreateVisual(slot.dcomp_visual.put())) ||
                FAILED(slot.dcomp_visual->SetContent(slot.swap_chain.get())) ||
                FAILED(slot.dcomp_target->SetRoot(slot.dcomp_visual.get()))) {
                SZ_LOG_ERROR("DxgiGpu", "DirectComposition visual binding failed (hr=0x{:08X})", static_cast<unsigned>(hr));
                DestroyWindow(slot.hwnd);
                slot.hwnd = nullptr;
                destroy_outputs();
                return false;
            }

            // Persistent desktop copy texture (sampled directly for single-monitor setups)
            D3D11_TEXTURE2D_DESC tex_desc{};
            tex_desc.Width = static_cast<UINT>(mon.width());
            tex_desc.Height = static_cast<UINT>(mon.height());
            tex_desc.MipLevels = 1;
            tex_desc.ArraySize = 1;
            tex_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            tex_desc.SampleDesc.Count = 1;
            tex_desc.Usage = D3D11_USAGE_DEFAULT;
            tex_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

            if (FAILED(device->CreateTexture2D(&tex_desc, nullptr, slot.desktop_copy_tex.put())) ||
                FAILED(device->CreateShaderResourceView(slot.desktop_copy_tex.get(), nullptr, slot.desktop_copy_srv.put()))) {
                SZ_LOG_ERROR("DxgiGpu", "Failed to create desktop copy texture/SRV");
                DestroyWindow(slot.hwnd);
                slot.hwnd = nullptr;
                destroy_outputs();
                return false;
            }

            // Intermediate Pass-1 output texture (Anti-Ringing Catmull-Rom -> Pass-2 CAS)
            tex_desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&tex_desc, nullptr, slot.upscaled_tex.put())) ||
                FAILED(device->CreateRenderTargetView(slot.upscaled_tex.get(), nullptr, slot.upscaled_rtv.put())) ||
                FAILED(device->CreateShaderResourceView(slot.upscaled_tex.get(), nullptr, slot.upscaled_srv.put()))) {
                SZ_LOG_ERROR("DxgiGpu", "Failed to create intermediate upscaled texture/RTV/SRV");
                DestroyWindow(slot.hwnd);
                slot.hwnd = nullptr;
                destroy_outputs();
                return false;
            }

            if (!bounds_init) {
                virtual_bounds = mon;
                bounds_init = true;
            } else {
                virtual_bounds.left = std::min(virtual_bounds.left, mon.left);
                virtual_bounds.top = std::min(virtual_bounds.top, mon.top);
                virtual_bounds.right = std::max(virtual_bounds.right, mon.right);
                virtual_bounds.bottom = std::max(virtual_bounds.bottom, mon.bottom);
            }

            outputs.push_back(std::move(slot));
        }

        if (outputs.empty()) {
            SZ_LOG_WARN("DxgiGpu", "No attached desktop outputs found on DXGI adapter");
            return false;
        }

        // For multi-monitor setups, allocate a unified virtual desktop atlas texture so panning across
        // monitor seams samples seamlessly. Single-monitor setups bind outputs[0].desktop_copy_srv directly.
        if (outputs.size() > 1 && virtual_bounds.is_valid()) {
            D3D11_TEXTURE2D_DESC atlas_desc{};
            atlas_desc.Width = static_cast<UINT>(virtual_bounds.width());
            atlas_desc.Height = static_cast<UINT>(virtual_bounds.height());
            atlas_desc.MipLevels = 1;
            atlas_desc.ArraySize = 1;
            atlas_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            atlas_desc.SampleDesc.Count = 1;
            atlas_desc.Usage = D3D11_USAGE_DEFAULT;
            atlas_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&atlas_desc, nullptr, atlas_tex.put())) ||
                FAILED(device->CreateShaderResourceView(atlas_tex.get(), nullptr, atlas_srv.put()))) {
                SZ_LOG_WARN("DxgiGpu", "Multi-monitor virtual atlas creation failed; falling back to per-monitor textures");
                atlas_tex.reset();
                atlas_srv.reset();
            }
        }

        dcomp_device->Commit();
        display_dirty = false;
        SZ_LOG_INFO("DxgiGpu",
                    "Created {} overlay output(s), virtual_bounds=[{}, {} -> {}, {}] ({}x{})",
                    outputs.size(),
                    virtual_bounds.left,
                    virtual_bounds.top,
                    virtual_bounds.right,
                    virtual_bounds.bottom,
                    virtual_bounds.width(),
                    virtual_bounds.height());
        return true;
    }

    bool ensure_duplications() {
        bool any_ok = false;
        for (std::size_t i = 0; i < outputs.size(); ++i) {
            auto& out = outputs[i];
            if (out.dupl) {
                any_ok = true;
                continue;
            }
            const HRESULT hr = out.output1->DuplicateOutput(device.get(), out.dupl.put());
            if (SUCCEEDED(hr) && out.dupl) {
                out.has_frame = false;
                any_ok = true;
            } else {
                SZ_LOG_WARN("DxgiGpu", "DuplicateOutput failed for output {} (hr=0x{:08X})", i, static_cast<unsigned>(hr));
            }
        }
        return any_ok;
    }

    // Returns false ONLY on unrecoverable GPU device loss; ACCESS_LOST is transparently recovered.
    bool capture_frames(UINT timeout_ms, bool& any_updated, bool& all_ready) {
        any_updated = false;
        all_ready = !outputs.empty();

        for (std::size_t i = 0; i < outputs.size(); ++i) {
            auto& out = outputs[i];
            if (!out.dupl) {
                all_ready = false;
                continue;
            }

            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> res;
            const HRESULT hr = out.dupl->AcquireNextFrame(timeout_ms, &info, res.put());

            if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
                if (!out.has_frame) {
                    all_ready = false;
                }
                continue;
            }

            if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_SESSION_DISCONNECTED) {
                SZ_LOG_WARN("DxgiGpu", "DXGI duplication access lost on output {} (hr=0x{:08X}); recreating",
                            i, static_cast<unsigned>(hr));
                out.dupl.reset();
                out.has_frame = false;
                all_ready = false;
                continue;
            }

            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
                SZ_LOG_ERROR("DxgiGpu", "D3D11 device removed/reset (hr=0x{:08X})", static_cast<unsigned>(hr));
                return false;
            }

            if (FAILED(hr) || !res) {
                all_ready = all_ready && out.has_frame;
                continue;
            }

            ComPtr<ID3D11Texture2D> frame_tex;
            if (SUCCEEDED(res.as(frame_tex)) && frame_tex) {
                if (!out.has_frame || info.LastPresentTime.QuadPart != 0 || info.AccumulatedFrames > 0) {
                    D3D11_TEXTURE2D_DESC fdesc{};
                    frame_tex->GetDesc(&fdesc);
                    if (static_cast<int>(fdesc.Width) == out.bounds.width() &&
                        static_cast<int>(fdesc.Height) == out.bounds.height()) {
                        context->CopyResource(out.desktop_copy_tex.get(), frame_tex.get());
                        if (outputs.size() > 1 && atlas_tex) {
                            const UINT dst_x = static_cast<UINT>(out.bounds.left - virtual_bounds.left);
                            const UINT dst_y = static_cast<UINT>(out.bounds.top - virtual_bounds.top);
                            context->CopySubresourceRegion(atlas_tex.get(), 0, dst_x, dst_y, 0,
                                                           out.desktop_copy_tex.get(), 0, nullptr);
                        }
                        out.has_frame = true;
                        any_updated = true;
                    } else {
                        display_dirty = true;
                    }
                }
            }
            out.dupl->ReleaseFrame();
            if (!out.has_frame) {
                all_ready = false;
            }
        }
        return true;
    }

    bool render_and_present(const ZoomTransform& tf) {
        ID3D11ShaderResourceView* null_srv[1] = {nullptr};
        ID3D11RenderTargetView* null_rtv[1] = {nullptr};

        const float blend_factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs.get(), nullptr, 0);
        context->RSSetState(rs_state.get());
        context->OMSetBlendState(blend_state.get(), blend_factor, 0xFFFFFFFF);
        context->OMSetDepthStencilState(ds_state.get(), 0);

        // Smoothly ramp CAS sharpening in over [1.02x, 1.45x] so 1.0x transition has zero pop
        const float t = std::clamp((tf.zoom - 1.02f) / 0.43f, 0.0f, 1.0f);
        const float smooth_ramp = t * t * (3.0f - 2.0f * t);
        const float eff_sharp = std::clamp(sharpen_strength * smooth_ramp, 0.0f, 1.0f);

        const float off_x = (tf.offset_xf != 0.0f || tf.offset_x == 0) ? tf.offset_xf : static_cast<float>(tf.offset_x);
        const float off_y = (tf.offset_yf != 0.0f || tf.offset_y == 0) ? tf.offset_yf : static_cast<float>(tf.offset_y);
        const float inv_z = 1.0f / std::max(tf.zoom, 1.0f);

        const bool use_atlas = (outputs.size() > 1 && atlas_srv);

        for (auto& out : outputs) {
            if (!out.has_frame && !use_atlas) {
                continue;
            }

            D3D11_VIEWPORT vp{};
            vp.TopLeftX = 0.0f;
            vp.TopLeftY = 0.0f;
            vp.Width = static_cast<float>(out.bounds.width());
            vp.Height = static_cast<float>(out.bounds.height());
            vp.MinDepth = 0.0f;
            vp.MaxDepth = 1.0f;
            context->RSSetViewports(1, &vp);

            // --- Pass 1: Anti-Ringing Catmull-Rom Bicubic Upscale -> out.upscaled_rtv ---
            {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (FAILED(context->Map(upscale_cb.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    return false;
                }
                UpscaleCB cb{};
                if (use_atlas) {
                    cb.src_size[0] = static_cast<float>(virtual_bounds.width());
                    cb.src_size[1] = static_cast<float>(virtual_bounds.height());
                    cb.src_origin[0] = static_cast<float>(virtual_bounds.left);
                    cb.src_origin[1] = static_cast<float>(virtual_bounds.top);
                } else {
                    cb.src_size[0] = static_cast<float>(out.bounds.width());
                    cb.src_size[1] = static_cast<float>(out.bounds.height());
                    cb.src_origin[0] = static_cast<float>(out.bounds.left);
                    cb.src_origin[1] = static_cast<float>(out.bounds.top);
                }
                cb.mon_origin[0] = static_cast<float>(out.bounds.left);
                cb.mon_origin[1] = static_cast<float>(out.bounds.top);
                cb.offset_xy[0] = off_x;
                cb.offset_xy[1] = off_y;
                cb.inv_zoom = inv_z;
                std::memcpy(mapped.pData, &cb, sizeof(cb));
                context->Unmap(upscale_cb.get(), 0);

                ID3D11RenderTargetView* rtv = out.upscaled_rtv.get();
                ID3D11ShaderResourceView* srv = use_atlas ? atlas_srv.get() : out.desktop_copy_srv.get();
                ID3D11Buffer* cbuf = upscale_cb.get();

                context->PSSetShaderResources(0, 1, null_srv);
                context->OMSetRenderTargets(1, &rtv, nullptr);
                context->PSSetShader(ps_upscale.get(), nullptr, 0);
                context->PSSetConstantBuffers(0, 1, &cbuf);
                context->PSSetShaderResources(0, 1, &srv);
                context->Draw(3, 0);
                context->PSSetShaderResources(0, 1, null_srv);
            }

            // --- Pass 2: AMD FidelityFX CAS Sharpening -> out.backbuffer_rtv ---
            {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (FAILED(context->Map(cas_cb.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    return false;
                }
                CasCB cb{};
                cb.tex_size[0] = static_cast<float>(out.bounds.width());
                cb.tex_size[1] = static_cast<float>(out.bounds.height());
                cb.eff_sharpness = eff_sharp;
                std::memcpy(mapped.pData, &cb, sizeof(cb));
                context->Unmap(cas_cb.get(), 0);

                ID3D11RenderTargetView* rtv = out.backbuffer_rtv.get();
                ID3D11ShaderResourceView* srv = out.upscaled_srv.get();
                ID3D11Buffer* cbuf = cas_cb.get();

                context->OMSetRenderTargets(1, &rtv, nullptr);
                context->PSSetShader(ps_cas.get(), nullptr, 0);
                context->PSSetConstantBuffers(0, 1, &cbuf);
                context->PSSetShaderResources(0, 1, &srv);
                context->Draw(3, 0);
                context->PSSetShaderResources(0, 1, null_srv);
                context->OMSetRenderTargets(1, null_rtv, nullptr);
            }

            // ZoomEngine already paces the loop strictly to DwmFlush(); Present(0, 0) avoids double-VSync stall.
            const HRESULT hr_pres = out.swap_chain->Present(0, 0);
            if (hr_pres == DXGI_ERROR_DEVICE_REMOVED || hr_pres == DXGI_ERROR_DEVICE_RESET) {
                SZ_LOG_ERROR("DxgiGpu", "SwapChain Present failed: device lost (hr=0x{:08X})",
                             static_cast<unsigned>(hr_pres));
                return false;
            }
        }
        return true;
    }

    void show_overlays() noexcept {
        if (overlays_visible) return;
        dcomp_device->Commit();
        for (auto& out : outputs) {
            if (out.hwnd) {
                SetWindowPos(out.hwnd,
                             HWND_TOPMOST,
                             out.bounds.left,
                             out.bounds.top,
                             out.bounds.width(),
                             out.bounds.height(),
                             SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
        }
        overlays_visible = true;
    }

    void pump() noexcept {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    void cleanup() noexcept {
        destroy_outputs();
        if (context) {
            context->ClearState();
            context->Flush();
        }
        ds_state.reset();
        blend_state.reset();
        rs_state.reset();
        cas_cb.reset();
        upscale_cb.reset();
        ps_cas.reset();
        ps_upscale.reset();
        vs.reset();
        dcomp_device.reset();
        context.reset();
        device.reset();
        adapter.reset();
        factory2.reset();
        if (class_registered) {
            UnregisterClassW(kOverlayWindowClass, GetModuleHandleW(nullptr));
            class_registered = false;
        }
        unload_dlls();
        initialized = false;
        overlays_visible = false;
        consecutive_failures = 0;
    }
};

DxgiGpuBackend::DxgiGpuBackend() : impl_(std::make_unique<Impl>()) {}

DxgiGpuBackend::~DxgiGpuBackend() {
    shutdown();
}

bool DxgiGpuBackend::initialize(bool /*bitmap_smoothing*/) {
    if (impl_->initialized) {
        return true;
    }

    if (!impl_->load_dlls()) {
        impl_->cleanup();
        return false;
    }

    std::string adapter_name;
    bool init_ok = false;

    // Keep all local COM temporaries strictly inside an inner scope so they are released
    // BEFORE impl_->cleanup() runs on any failure path.
    do {
        ComPtr<IDXGIFactory1> factory1;
        HRESULT hr = impl_->fn_create_factory(__uuidof(IDXGIFactory1), factory1.put_void());
        if (FAILED(hr) || FAILED(factory1.as(impl_->factory2))) {
            SZ_LOG_WARN("DxgiGpu", "CreateDXGIFactory1 / IDXGIFactory2 failed (hr=0x{:08X})", static_cast<unsigned>(hr));
            break;
        }

        // Pick the adapter that actually owns attached desktop outputs (critical on hybrid iGPU + dGPU laptops!)
        ComPtr<IDXGIAdapter1> chosen_hw;
        ComPtr<IDXGIAdapter1> chosen_sw;

        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> cand;
            if (factory1->EnumAdapters1(i, cand.put()) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            ComPtr<IDXGIOutput> probe_out;
            bool has_desktop_output = false;
            for (UINT j = 0; cand->EnumOutputs(j, probe_out.put()) != DXGI_ERROR_NOT_FOUND; ++j) {
                DXGI_OUTPUT_DESC od{};
                if (probe_out && SUCCEEDED(probe_out->GetDesc(&od)) && od.AttachedToDesktop) {
                    has_desktop_output = true;
                    break;
                }
            }
            if (!has_desktop_output) {
                continue;
            }
            DXGI_ADAPTER_DESC1 ad{};
            cand->GetDesc1(&ad);
            if ((ad.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
                chosen_hw = std::move(cand);
                adapter_name = wide_to_utf8(ad.Description);
                break;
            } else if (!chosen_sw) {
                chosen_sw = std::move(cand);
                adapter_name = wide_to_utf8(ad.Description);
            }
        }

        impl_->adapter = chosen_hw ? std::move(chosen_hw) : std::move(chosen_sw);
        if (!impl_->adapter) {
            SZ_LOG_WARN("DxgiGpu", "No DXGI adapter with attached desktop outputs found");
            break;
        }

        const D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0,
        };

        hr = impl_->fn_d3d11_create(
            impl_->adapter.get(),
            D3D_DRIVER_TYPE_UNKNOWN,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels,
            static_cast<UINT>(std::size(levels)),
            D3D11_SDK_VERSION,
            impl_->device.put(),
            &impl_->feature_level,
            impl_->context.put());
        if (FAILED(hr)) {
            SZ_LOG_WARN("DxgiGpu", "D3D11CreateDevice failed on '{}' (hr=0x{:08X})", adapter_name, static_cast<unsigned>(hr));
            break;
        }

        ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(impl_->device.as(mt)) && mt) {
            mt->SetMultithreadProtected(TRUE);
        }

        ComPtr<IDXGIDevice> dxgi_dev;
        if (FAILED(impl_->device.as(dxgi_dev)) ||
            FAILED(impl_->fn_dcomp_create(dxgi_dev.get(), __uuidof(IDCompositionDevice), impl_->dcomp_device.put_void()))) {
            SZ_LOG_WARN("DxgiGpu", "DCompositionCreateDevice failed");
            break;
        }

        if (!impl_->create_pipeline()) {
            break;
        }
        // Release d3dcompiler_47.dll right after shaders are compiled (~4 MB RAM saved!)
        impl_->unload_compiler_dll();

        if (!impl_->rebuild_outputs()) {
            break;
        }

        // Verify DXGI Desktop Duplication works right now, then immediately release it until first zoom
        // so 1.0x idle holds ZERO active duplication sessions!
        if (!impl_->ensure_duplications()) {
            SZ_LOG_WARN("DxgiGpu", "DXGI Desktop Duplication probe failed; GPU backend unavailable in this session");
            break;
        }
        impl_->release_duplications();
        init_ok = true;
    } while (false);

    if (!init_ok) {
        impl_->cleanup();
        return false;
    }

    impl_->initialized = true;
    impl_->consecutive_failures = 0;
    SZ_LOG_INFO("DxgiGpu",
                "DXGI + D3D11 GPU Sharpening backend ready (adapter='{}', FL=0x{:X}, outputs={}, cas={:.2f})",
                adapter_name,
                static_cast<unsigned>(impl_->feature_level),
                impl_->outputs.size(),
                impl_->sharpen_strength);
    return true;
}

void DxgiGpuBackend::shutdown() {
    if (!impl_) return;
    if (impl_->initialized) {
        SZ_LOG_INFO("DxgiGpu", "Shutting down DXGI + D3D11 GPU Sharpening backend");
    }
    impl_->cleanup();
}

bool DxgiGpuBackend::set_bitmap_smoothing(bool /*enabled*/) {
    // DXGI GPU backend always uses Anti-Ringing Catmull-Rom + FidelityFX CAS
    return true;
}

bool DxgiGpuBackend::set_sharpen_strength(float strength) {
    impl_->sharpen_strength = std::clamp(strength, 0.0f, 1.0f);
    impl_->force_redraw = true;
    SZ_LOG_INFO("DxgiGpu", "Updated GPU CAS sharpen strength to {:.2f}", impl_->sharpen_strength);
    return true;
}

void DxgiGpuBackend::pump_messages() noexcept {
    if (impl_ && impl_->initialized) {
        impl_->pump();
    }
}

void DxgiGpuBackend::on_display_changed() noexcept {
    if (impl_ && impl_->initialized) {
        impl_->display_dirty = true;
    }
}

bool DxgiGpuBackend::apply_transform(const ZoomTransform& transform) {
    return tick_present(transform, true);
}

bool DxgiGpuBackend::tick_present(const ZoomTransform& transform, bool transform_changed) {
    if (!impl_ || !impl_->initialized) {
        return false;
    }

    impl_->pump();

    // Returning to 1.0x: immediately hide overlays & release DXGI duplication (0% CPU/GPU idle!)
    if (transform.zoom <= kZoomActiveEps) {
        if (impl_->overlays_visible) {
            impl_->hide_overlays();
            impl_->release_duplications();
        } else {
            impl_->release_duplications();
        }
        impl_->consecutive_failures = 0;
        return true;
    }

    if (impl_->display_dirty) {
        SZ_LOG_INFO("DxgiGpu", "Rebuilding DXGI outputs after display configuration change");
        if (!impl_->rebuild_outputs()) {
            return false;
        }
    }

    // Lazily acquire DXGI Desktop Duplication when entering zoom
    if (!impl_->ensure_duplications()) {
        ++impl_->consecutive_failures;
        return impl_->consecutive_failures < kMaxConsecutiveFailures;
    }

    const bool first_frame_needed = !impl_->overlays_visible;
    bool any_updated = false;
    bool all_ready = false;

    if (!impl_->capture_frames(first_frame_needed ? 50 : 0, any_updated, all_ready)) {
        // Device lost -> hide cleanly and signal failure so ZoomEngine falls back to Magnification API
        impl_->hide_overlays();
        impl_->release_duplications();
        return false;
    }

    // On first zoom-in frame, give DWM one extra short poll if initial snapshot wasn't ready yet
    if (first_frame_needed && !all_ready) {
        bool u2 = false;
        if (!impl_->capture_frames(40, u2, all_ready)) {
            impl_->hide_overlays();
            impl_->release_duplications();
            return false;
        }
        any_updated = any_updated || u2;
    }

    bool any_has_frame = false;
    for (const auto& out : impl_->outputs) {
        if (out.has_frame) {
            any_has_frame = true;
            break;
        }
    }
    if (!any_has_frame) {
        ++impl_->consecutive_failures;
        return impl_->consecutive_failures < kMaxConsecutiveFailures;
    }

    // Skip GPU draw + Present completely if neither zoom transform nor desktop contents changed!
    if (!transform_changed && !any_updated && !impl_->force_redraw && impl_->overlays_visible) {
        impl_->consecutive_failures = 0;
        return true;
    }

    if (!impl_->render_and_present(transform)) {
        impl_->hide_overlays();
        impl_->release_duplications();
        return false;
    }

    impl_->force_redraw = false;
    if (!impl_->overlays_visible) {
        impl_->show_overlays();
    }

    impl_->consecutive_failures = 0;
    return true;
}

} // namespace sz
