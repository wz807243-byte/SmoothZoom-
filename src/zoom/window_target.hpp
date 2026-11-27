#pragma once

#include "core/config.hpp"
#include "core/types.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace sz {

enum class HybridRouteKind {
    GlobalMagnifier = 0,
    LosslessPinch = 1,
    AppKeyZoom = 2,
    AppCtrlWheel = 3,
};

struct WindowTargetInfo {
    std::string process_name;      // Lowercase UTF-8 exe basename, e.g. "chrome.exe"
    std::string root_process_name; // Lowercase UTF-8 root-window exe basename (for UWP hosts)
    std::string class_name;        // Lowercase Win32 window class name under cursor
    Rect client_bounds{0, 0, 0, 0};
    bool valid = false;
};

class WindowTargetMatcher {
public:
    static bool is_desktop_shell(const WindowTargetInfo& target) noexcept;
    static bool is_chromium_render_window(const WindowTargetInfo& target) noexcept;

    // Pure platform-independent matching logic (unit-testable)
    static bool matches_process_list(const WindowTargetInfo& target,
                                     const std::vector<std::string>& allowlist) noexcept;

    static bool matches_pinch_target(const WindowTargetInfo& target,
                                     const std::vector<std::string>& allowlist) noexcept {
        return matches_process_list(target, allowlist);
    }

    static bool matches_app_zoom_target(const WindowTargetInfo& target,
                                        const std::vector<std::string>& allowlist) noexcept {
        return matches_process_list(target, allowlist);
    }

    // Unified 6-step priority resolver for HybridAuto mode (100% pure & unit-testable):
    //   1. mag_only_apps -> GlobalMagnifier
    //   2. pinch_apps (if touch_available && pinch_fits) -> LosslessPinch
    //   3. ctrl_wheel_apps (if enable_app_zoom) -> AppCtrlWheel
    //   4. app_zoom_apps (if enable_app_zoom) -> AppKeyZoom
    //   5. auto_detect_electron_app_zoom && Chrome_RenderWidgetHostHWND -> AppKeyZoom
    //   6. Fallback -> GlobalMagnifier
    static HybridRouteKind resolve_hybrid_route(const WindowTargetInfo& target,
                                                const AppConfig& config,
                                                bool touch_available,
                                                bool pinch_fits) noexcept;

    // Query live Win32 window & process under screen point (cursor)
    static WindowTargetInfo query_at_point(PointD screen_point);
};

} // namespace sz
