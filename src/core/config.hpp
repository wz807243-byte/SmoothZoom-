#pragma once

#include "core/types.hpp"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace sz {

struct AppConfig {
    // [Engine]
    UiLanguage language = UiLanguage::English;
    ZoomMode zoom_mode = ZoomMode::HybridAuto;
    GlobalZoomBackend global_backend = GlobalZoomBackend::DxgiGpu;

    // [Pinch] (Lossless synthetic two-finger touch pinch for browsers/PDF/photos/etc.)
    double pinch_zoom_step = 1.20;
    double pinch_smooth_ms = 65.0;
    double pinch_release_delay_ms = 220.0;
    std::vector<std::string> pinch_apps;

    // [AppZoom] (Optional native vector Ctrl+=/−/0 and Ctrl+Wheel zoom; off by default for 60/144Hz smoothness)
    bool enable_app_zoom = false;
    bool auto_detect_electron_app_zoom = false;
    double app_zoom_min_interval_ms = 65.0;
    std::vector<std::string> app_zoom_apps;
    std::vector<std::string> ctrl_wheel_apps;
    std::vector<std::string> mag_only_apps;

    // [Debounce] (Anti-jitter for wheel encoder bounce & optical mouse micro-shake)
    double wheel_debounce_ms = 18.0;
    double wheel_reverse_debounce_ms = 65.0;
    double cursor_deadzone_px = 3.0;

    // [Zoom] (Global fullscreen zoom: DXGI GPU Sharpening or Magnification API)
    double min_zoom = 1.0;
    double max_zoom = 12.0;
    double zoom_step = 1.25;
    double zoom_smooth_ms = 75.0;
    double pan_smooth_ms = 45.0;
    bool bitmap_smoothing = false;
    double gpu_sharpen_strength = 0.75;
    double snap_to_one_threshold = 1.02;

    // [Behavior]
    FollowMode follow_mode = FollowMode::Proportional;
    double edge_margin_ratio = 0.18;
    bool invert_wheel = false;

    // [Input]
    TriggerBinding trigger = TriggerBinding::preset_ctrl_alt();
    bool enable_hotkeys = true;

    // [AutoDisable] (Auto-suspend hooks/hotkeys/engine whenever listed games/apps are running, even in background)
    bool enable_auto_disable = true;
    std::vector<std::string> auto_disable_apps;

    // [Logging]
    LogLevel log_level = LogLevel::Info;
    std::size_t log_max_file_size_kb = 1024;
    std::size_t log_max_files = 5;

    enum class AppRouteOverride {
        Pinch,
        AppKeyZoom,
        CtrlWheelZoom,
        GlobalMagnifierOnly,
    };

    AppConfig();
    void sanitize() noexcept;
    void assign_app_override(std::string_view process_name, AppRouteOverride target);

    static std::vector<std::string> default_pinch_apps();
    static std::vector<std::string> default_app_zoom_apps();
    static std::vector<std::string> default_ctrl_wheel_apps();
    static std::vector<std::string> default_auto_disable_apps();
    static std::string normalize_process_entry(std::string_view raw);
};

class ConfigStore {
public:
    static bool load(const std::filesystem::path& path, AppConfig& out_config, std::string* error_msg = nullptr);
    static bool save(const std::filesystem::path& path, const AppConfig& config, std::string* error_msg = nullptr);
    static AppConfig parse_ini(std::string_view content);
    static std::string serialize_ini(const AppConfig& config);
};

} // namespace sz
