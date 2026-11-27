#include "zoom/magnification_backend.hpp"

#include "core/logger.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstring>

namespace sz {

namespace {

template <typename Fn>
Fn load_proc(HMODULE mod, const char* symbol) noexcept {
    FARPROC proc = GetProcAddress(mod, symbol);
    Fn fn = nullptr;
    if (proc) {
        std::memcpy(&fn, &proc, sizeof(fn));
    }
    return fn;
}

} // namespace

struct MagnificationBackend::ApiTable {
    using MagInitializeFn = BOOL(WINAPI*)();
    using MagUninitializeFn = BOOL(WINAPI*)();
    using MagSetFullscreenTransformFn = BOOL(WINAPI*)(float, int, int);
    using MagGetFullscreenTransformFn = BOOL(WINAPI*)(float*, int*, int*);
    using MagSetFullscreenUseBitmapSmoothingFn = BOOL(WINAPI*)(BOOL);

    HMODULE module = nullptr;
    MagInitializeFn MagInitialize = nullptr;
    MagUninitializeFn MagUninitialize = nullptr;
    MagSetFullscreenTransformFn MagSetFullscreenTransform = nullptr;
    MagGetFullscreenTransformFn MagGetFullscreenTransform = nullptr;
    MagSetFullscreenUseBitmapSmoothingFn MagSetFullscreenUseBitmapSmoothing = nullptr;
};

MagnificationBackend::~MagnificationBackend() {
    shutdown();
}

bool MagnificationBackend::initialize(bool bitmap_smoothing) {
    if (initialized_) {
        return true;
    }

    auto* api = new ApiTable();
    api->module = LoadLibraryW(L"Magnification.dll");
    if (!api->module) {
        const DWORD err = GetLastError();
        SZ_LOG_ERROR("MagBackend", "Failed to load Magnification.dll (Win32 error {})", err);
        delete api;
        return false;
    }

    api->MagInitialize = load_proc<ApiTable::MagInitializeFn>(api->module, "MagInitialize");
    api->MagUninitialize = load_proc<ApiTable::MagUninitializeFn>(api->module, "MagUninitialize");
    api->MagSetFullscreenTransform = load_proc<ApiTable::MagSetFullscreenTransformFn>(
        api->module, "MagSetFullscreenTransform");
    api->MagGetFullscreenTransform = load_proc<ApiTable::MagGetFullscreenTransformFn>(
        api->module, "MagGetFullscreenTransform");
    api->MagSetFullscreenUseBitmapSmoothing = load_proc<ApiTable::MagSetFullscreenUseBitmapSmoothingFn>(
        api->module, "MagSetFullscreenUseBitmapSmoothing");

    if (!api->MagInitialize || !api->MagUninitialize || !api->MagSetFullscreenTransform) {
        SZ_LOG_ERROR("MagBackend", "Magnification.dll is missing required fullscreen API exports");
        FreeLibrary(api->module);
        delete api;
        return false;
    }

    if (!api->MagInitialize()) {
        const DWORD err = GetLastError();
        SZ_LOG_ERROR("MagBackend", "MagInitialize() failed (Win32 error {})", err);
        FreeLibrary(api->module);
        delete api;
        return false;
    }

    api_ = api;
    initialized_ = true;
    consecutive_failures_ = 0;

    // Ensure clean 1.0x baseline
    api_->MagSetFullscreenTransform(1.0f, 0, 0);

    if (api_->MagSetFullscreenUseBitmapSmoothing) {
        const BOOL ok = api_->MagSetFullscreenUseBitmapSmoothing(bitmap_smoothing ? TRUE : FALSE);
        SZ_LOG_INFO("MagBackend",
                    "Magnification API initialized (bitmap_smoothing={}, applied={})",
                    bitmap_smoothing,
                    ok ? "ok" : "failed");
    } else {
        SZ_LOG_WARN("MagBackend",
                    "Magnification API initialized (optional MagSetFullscreenUseBitmapSmoothing unavailable)");
    }

    return true;
}

void MagnificationBackend::shutdown() {
    if (!api_) {
        initialized_ = false;
        return;
    }

    if (initialized_) {
        if (api_->MagSetFullscreenTransform) {
            api_->MagSetFullscreenTransform(1.0f, 0, 0);
        }
        if (api_->MagUninitialize) {
            api_->MagUninitialize();
        }
        SZ_LOG_INFO("MagBackend", "Magnification API shut down and reset to 1.0x");
    }

    if (api_->module) {
        FreeLibrary(api_->module);
    }

    delete api_;
    api_ = nullptr;
    initialized_ = false;
}

bool MagnificationBackend::apply_transform(const ZoomTransform& transform) {
    if (!initialized_ || !api_ || !api_->MagSetFullscreenTransform) {
        return false;
    }

    const float raw_zoom = (transform.mag_zoom > 1.0f || transform.zoom <= 1.0f) ? transform.mag_zoom : transform.zoom;
    const float clamped_zoom = raw_zoom < 1.0f ? 1.0f : raw_zoom;
    const int ox = (transform.mag_offset_x != 0 || transform.offset_x == 0) ? transform.mag_offset_x : transform.offset_x;
    const int oy = (transform.mag_offset_y != 0 || transform.offset_y == 0) ? transform.mag_offset_y : transform.offset_y;
    const BOOL ok = api_->MagSetFullscreenTransform(clamped_zoom, ox, oy);
    if (!ok) {
        ++consecutive_failures_;
        if (consecutive_failures_ == 1 || (consecutive_failures_ % 60) == 0) {
            const DWORD err = GetLastError();
            SZ_LOG_WARN("MagBackend",
                        "MagSetFullscreenTransform({:.3f}, {}, {}) failed (error={}, streak={})",
                        clamped_zoom,
                        ox,
                        oy,
                        err,
                        consecutive_failures_);
        }
        return false;
    }

    if (consecutive_failures_ > 0) {
        SZ_LOG_INFO("MagBackend", "MagSetFullscreenTransform recovered after {} failure(s)", consecutive_failures_);
        consecutive_failures_ = 0;
    }
    return true;
}

bool MagnificationBackend::set_bitmap_smoothing(bool enabled) {
    if (!initialized_ || !api_ || !api_->MagSetFullscreenUseBitmapSmoothing) {
        return false;
    }
    const BOOL ok = api_->MagSetFullscreenUseBitmapSmoothing(enabled ? TRUE : FALSE);
    SZ_LOG_INFO("MagBackend", "Set bitmap_smoothing={} -> {}", enabled, ok ? "ok" : "failed");
    return ok != FALSE;
}

void MagnificationBackend::emergency_reset() noexcept {
    HMODULE mod = GetModuleHandleW(L"Magnification.dll");
    if (!mod) {
        return;
    }
    auto set_fn = load_proc<BOOL(WINAPI*)(float, int, int)>(mod, "MagSetFullscreenTransform");
    auto uninit_fn = load_proc<BOOL(WINAPI*)()>(mod, "MagUninitialize");
    if (set_fn) {
        set_fn(1.0f, 0, 0);
    }
    if (uninit_fn) {
        uninit_fn();
    }
}

} // namespace sz
