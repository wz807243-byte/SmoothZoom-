#include "app/single_instance.hpp"
#include "app/tray_app.hpp"
#include "core/config.hpp"
#include "core/logger.hpp"
#include "zoom/display_info.hpp"
#include "zoom/dxgi_gpu_backend.hpp"
#include "zoom/magnification_backend.hpp"
#include "zoom/touch_pinch_backend.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>

namespace {

std::filesystem::path get_executable_path() {
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0 || len >= std::size(buf)) {
        return std::filesystem::current_path() / L"SmoothZoom.exe";
    }
    return std::filesystem::path(buf, buf + len);
}

void enable_per_monitor_dpi_awareness() noexcept {
    // Defense-in-depth alongside embedded app.manifest
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;

    using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    FARPROC proc = GetProcAddress(user32, "SetProcessDpiAwarenessContext");
    SetDpiCtxFn fn = nullptr;
    if (proc) {
        std::memcpy(&fn, &proc, sizeof(fn));
        if (!fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
            fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
        }
    }
}

LONG WINAPI unhandled_exception_guard(EXCEPTION_POINTERS* info) {
    const DWORD code = (info && info->ExceptionRecord) ? info->ExceptionRecord->ExceptionCode : 0;
    SZ_LOG_FATAL("CrashGuard", "Unhandled exception 0x{:08X}; performing emergency 1.0x zoom reset", code);
    sz::Logger::instance().flush();
    sz::MagnificationBackend::emergency_reset();
    return EXCEPTION_EXECUTE_HANDLER;
}

bool has_command_arg(const wchar_t* cmd_line, std::wstring_view flag) {
    return cmd_line != nullptr && std::wstring_view(cmd_line).find(flag) != std::wstring_view::npos;
}

int run_smoke_test(const sz::AppConfig& cfg) {
    SZ_LOG_INFO("SmokeTest", "Starting runtime smoke test");
    sz::MagnificationBackend backend;
    if (!backend.initialize(cfg.bitmap_smoothing)) {
        SZ_LOG_ERROR("SmokeTest", "MagnificationBackend::initialize failed");
        return 10;
    }

    // Verify benign identity transform roundtrip
    if (!backend.apply_transform(sz::ZoomTransform{1.0f, 0, 0})) {
        SZ_LOG_ERROR("SmokeTest", "MagSetFullscreenTransform(1.0, 0, 0) failed");
        backend.shutdown();
        return 11;
    }

    // Exercise a subtle live transform and immediately return to 1.0x
    if (!backend.apply_transform(sz::ZoomTransform{1.02f, 0, 0})) {
        SZ_LOG_ERROR("SmokeTest", "MagSetFullscreenTransform(1.02, 0, 0) failed");
        backend.shutdown();
        return 12;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    backend.apply_transform(sz::ZoomTransform{1.0f, 0, 0});
    backend.shutdown();

    // Verify DXGI + D3D11 GPU Sharpening backend initialization & benign frame roundtrip
    sz::DxgiGpuBackend dxgi_backend;
    dxgi_backend.set_sharpen_strength(static_cast<float>(cfg.gpu_sharpen_strength));
    if (!dxgi_backend.initialize(cfg.bitmap_smoothing)) {
        SZ_LOG_WARN("SmokeTest", "DxgiGpuBackend unavailable in current session (fallback to Magnification API works)");
    } else {
        SZ_LOG_INFO("SmokeTest", "DxgiGpuBackend initialized: {}", dxgi_backend.name());
        dxgi_backend.apply_transform(sz::ZoomTransform{1.05f, 0, 0, 0.0f, 0.0f});
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        dxgi_backend.apply_transform(sz::ZoomTransform{1.0f, 0, 0, 0.0f, 0.0f});
        dxgi_backend.shutdown();
    }

    // Verify lossless synthetic touch pinch backend initialization on this OS
    sz::TouchPinchBackend touch_backend;
    if (!touch_backend.initialize()) {
        SZ_LOG_WARN("SmokeTest", "TouchPinchBackend unavailable in current session/environment");
    } else {
        SZ_LOG_INFO("SmokeTest", "TouchPinchBackend initialized: {}", touch_backend.name());
        touch_backend.shutdown();
    }

    // Verify unified hybrid engine startup & zero-CPU sleep lifecycle
    sz::ZoomEngine engine;
    if (!engine.start(cfg)) {
        SZ_LOG_ERROR("SmokeTest", "ZoomEngine::start failed");
        return 13;
    }
    SZ_LOG_INFO("SmokeTest",
                "ZoomEngine touch_pinch_available={}, dxgi_gpu_active={}, dxgi_gpu_available={}",
                engine.is_touch_pinch_available(),
                engine.is_dxgi_gpu_active(),
                engine.is_dxgi_gpu_available());
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    engine.stop();

    SZ_LOG_INFO("SmokeTest", "Runtime smoke test PASSED");
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, PWSTR pCmdLine, int /*nCmdShow*/) {
    enable_per_monitor_dpi_awareness();
    SetUnhandledExceptionFilter(unhandled_exception_guard);

    const bool smoke_test = has_command_arg(pCmdLine, L"--smoke-test");

    const std::filesystem::path exe_path = get_executable_path();
    const std::filesystem::path exe_dir = exe_path.parent_path();
    const std::filesystem::path config_path = exe_dir / L"config.ini";
    const std::filesystem::path log_path = exe_dir / L"logs" / L"smoothzoom.log";

    // Load or bootstrap config.ini
    sz::AppConfig config;
    std::string cfg_err;
    bool created_default_cfg = false;
    if (!std::filesystem::exists(config_path)) {
        config.sanitize();
        sz::ConfigStore::save(config_path, config, &cfg_err);
        created_default_cfg = true;
    } else if (!sz::ConfigStore::load(config_path, config, &cfg_err)) {
        config.sanitize();
    }

    // Initialize rotating file logger
    sz::Logger::instance().init(log_path, config.log_level, config.log_max_file_size_kb, config.log_max_files);
    SZ_LOG_INFO("Main", "================ SmoothZoom v{} starting ================", SMOOTHZOOM_VERSION);
    if (created_default_cfg) {
        SZ_LOG_INFO("Main", "Generated default configuration file: {}", config_path.string());
    } else if (!cfg_err.empty()) {
        SZ_LOG_WARN("Main", "Config load issue ({}); using defaults", cfg_err);
    }

    const sz::Rect vs = sz::DisplayInfo::query_virtual_screen();
    SZ_LOG_INFO("Main",
                "Virtual desktop: [{}, {} -> {}, {}] ({}x{})",
                vs.left, vs.top, vs.right, vs.bottom, vs.width(), vs.height());

    if (smoke_test) {
        const int rc = run_smoke_test(config);
        sz::Logger::instance().shutdown();
        return rc;
    }

    sz::SingleInstanceGuard instance_guard(L"Local\\SmoothZoom_SingleInstance_Mutex_v1");
    if (instance_guard.is_already_running()) {
        SZ_LOG_WARN("Main", "Another instance of SmoothZoom is already running; exiting");
        const bool zh = (config.language == sz::UiLanguage::Chinese);
        MessageBoxW(nullptr,
                    zh ? L"SmoothZoom 已经在后台运行，请在右下角系统托盘查看图标。"
                       : L"SmoothZoom is already running in the background. Check the system tray.",
                    L"SmoothZoom",
                    MB_OK | MB_ICONINFORMATION);
        sz::Logger::instance().shutdown();
        return 0;
    }

    sz::TrayApp app(hInstance, exe_path, config_path);
    if (!app.initialize(config)) {
        SZ_LOG_ERROR("Main", "TrayApp initialization failed; aborting");
        const bool zh = (config.language == sz::UiLanguage::Chinese);
        MessageBoxW(nullptr,
                    zh ? L"SmoothZoom 初始化失败，请查看 logs\\smoothzoom.log 获取详细错误信息。"
                       : L"SmoothZoom failed to initialize. See logs\\smoothzoom.log for details.",
                    zh ? L"SmoothZoom 启动失败" : L"SmoothZoom Startup Error",
                    MB_OK | MB_ICONERROR);
        sz::Logger::instance().shutdown();
        return 1;
    }

    const int exit_code = app.run_message_loop();
    app.shutdown();

    SZ_LOG_INFO("Main", "SmoothZoom exited cleanly (code={})", exit_code);
    sz::Logger::instance().shutdown();
    return exit_code;
}
