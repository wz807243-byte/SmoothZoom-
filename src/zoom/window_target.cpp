#include "zoom/window_target.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace sz {

namespace {

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

#ifdef _WIN32
std::string query_process_basename(DWORD pid) {
    if (pid == 0) {
        return {};
    }
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) {
        return {};
    }

    wchar_t path_buf[MAX_PATH * 4]{};
    DWORD size = static_cast<DWORD>(std::size(path_buf));
    std::string result;
    if (QueryFullProcessImageNameW(proc, 0, path_buf, &size) && size > 0) {
        std::filesystem::path p(path_buf, path_buf + size);
        std::wstring fname = p.filename().wstring();
        const int utf8_len = WideCharToMultiByte(
            CP_UTF8, 0, fname.data(), static_cast<int>(fname.size()), nullptr, 0, nullptr, nullptr);
        if (utf8_len > 0) {
            result.resize(static_cast<std::size_t>(utf8_len));
            WideCharToMultiByte(
                CP_UTF8, 0, fname.data(), static_cast<int>(fname.size()), result.data(), utf8_len, nullptr, nullptr);
            for (char& ch : result) {
                if (static_cast<unsigned char>(ch) < 128) {
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                }
            }
        }
    }

    CloseHandle(proc);
    return result;
}

std::string query_window_class(HWND hwnd) {
    wchar_t cls[128]{};
    const int len = GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
    if (len <= 0) {
        return {};
    }
    std::string out;
    out.reserve(static_cast<std::size_t>(len));
    for (int i = 0; i < len; ++i) {
        if (cls[i] < 128) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(cls[i]))));
        }
    }
    return out;
}

Rect query_client_screen_rect(HWND hwnd) {
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) {
        return Rect{};
    }
    POINT tl{rc.left, rc.top};
    POINT br{rc.right, rc.bottom};
    if (!ClientToScreen(hwnd, &tl) || !ClientToScreen(hwnd, &br)) {
        return Rect{};
    }
    return Rect{static_cast<int>(tl.x), static_cast<int>(tl.y), static_cast<int>(br.x), static_cast<int>(br.y)};
}
#endif

} // namespace

bool WindowTargetMatcher::is_desktop_shell(const WindowTargetInfo& target) noexcept {
    return target.class_name == "progman" ||
           target.class_name == "workerw" ||
           target.class_name == "syslistview32" ||
           target.class_name == "shell_traywnd" ||
           target.class_name == "shell_secondarytraywnd";
}

bool WindowTargetMatcher::is_chromium_render_window(const WindowTargetInfo& target) noexcept {
    return target.class_name == "chrome_renderwidgethosthwnd";
}

bool WindowTargetMatcher::matches_process_list(const WindowTargetInfo& target,
                                               const std::vector<std::string>& allowlist) noexcept {
    if (!target.valid || is_desktop_shell(target)) {
        return false;
    }

    const std::string proc = to_lower_ascii(target.process_name);
    const std::string root_proc = to_lower_ascii(target.root_process_name);

    for (const auto& entry : allowlist) {
        if (entry.empty()) continue;
        if (entry == "*") return true;
        if (!proc.empty() && proc == entry) return true;
        if (!root_proc.empty() && root_proc == entry) return true;
    }

    return false;
}

HybridRouteKind WindowTargetMatcher::resolve_hybrid_route(const WindowTargetInfo& target,
                                                          const AppConfig& config,
                                                          bool touch_available,
                                                          bool pinch_fits) noexcept {
    if (!target.valid || is_desktop_shell(target)) {
        return HybridRouteKind::GlobalMagnifier;
    }

    // Step 1: Explicit user override -> force Global Magnification
    if (matches_process_list(target, config.mag_only_apps)) {
        return HybridRouteKind::GlobalMagnifier;
    }

    // Step 2: Explicit Lossless Touch Pinch allowlist
    if (touch_available && pinch_fits && matches_process_list(target, config.pinch_apps)) {
        return HybridRouteKind::LosslessPinch;
    }

    // Step 3-5: Native App Vector Zoom channels (if enabled)
    if (config.enable_app_zoom) {
        // Step 3: Explicit Ctrl + Mouse Wheel allowlist (overrides Electron auto-detect)
        if (matches_process_list(target, config.ctrl_wheel_apps)) {
            return HybridRouteKind::AppCtrlWheel;
        }
        // Step 4: Explicit Ctrl + = / - / 0 allowlist
        if (matches_process_list(target, config.app_zoom_apps)) {
            return HybridRouteKind::AppKeyZoom;
        }
        // Step 5: Auto-detect remaining Electron / Chromium / WebView2 desktop clients
        if (config.auto_detect_electron_app_zoom && is_chromium_render_window(target)) {
            return HybridRouteKind::AppKeyZoom;
        }
    }

    // Step 6: Universal fallback -> Global Magnification
    return HybridRouteKind::GlobalMagnifier;
}

WindowTargetInfo WindowTargetMatcher::query_at_point(PointD screen_point) {
    WindowTargetInfo info;
#ifdef _WIN32
    POINT pt{
        static_cast<LONG>(std::lround(screen_point.x)),
        static_cast<LONG>(std::lround(screen_point.y)),
    };

    HWND hwnd = WindowFromPoint(pt);
    if (!hwnd) {
        return info;
    }

    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (!root) {
        root = hwnd;
    }

    DWORD child_pid = 0;
    GetWindowThreadProcessId(hwnd, &child_pid);
    DWORD root_pid = 0;
    GetWindowThreadProcessId(root, &root_pid);

    info.process_name = query_process_basename(child_pid);
    info.root_process_name = (root_pid == child_pid) ? info.process_name : query_process_basename(root_pid);
    info.class_name = query_window_class(hwnd);

    // Prefer exact child viewport client bounds (e.g. Chrome_RenderWidgetHostHWND excludes tab/URL bar);
    // fall back to root client bounds if child window is unexpectedly tiny/invalid.
    Rect child_rc = query_client_screen_rect(hwnd);
    if (child_rc.width() >= 150 && child_rc.height() >= 150) {
        info.client_bounds = child_rc;
    } else {
        info.client_bounds = query_client_screen_rect(root);
    }

    info.valid = info.client_bounds.is_valid();
#else
    (void)screen_point;
#endif
    return info;
}

} // namespace sz
