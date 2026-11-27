#include "zoom/display_info.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>

namespace sz {

namespace {
// Preserve last known valid cursor so transient GetCursorPos failures (UAC / desktop switch)
// NEVER synthesize a bogus (0, 0) top-left jump!
std::atomic<int> g_last_valid_x{0};
std::atomic<int> g_last_valid_y{0};
std::atomic<bool> g_has_valid_cursor{false};
} // namespace

Rect DisplayInfo::query_virtual_screen() noexcept {
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw > 0 && vh > 0) {
        return Rect{vx, vy, vx + vw, vy + vh};
    }

    const int pw = GetSystemMetrics(SM_CXSCREEN);
    const int ph = GetSystemMetrics(SM_CYSCREEN);
    return Rect{0, 0, pw > 0 ? pw : 1920, ph > 0 ? ph : 1080};
}

DisplaySnapshot DisplayInfo::query() noexcept {
    DisplaySnapshot snap;
    snap.virtual_screen = query_virtual_screen();

    POINT pt{0, 0};
    if (GetCursorPos(&pt)) {
        g_last_valid_x.store(static_cast<int>(pt.x), std::memory_order_relaxed);
        g_last_valid_y.store(static_cast<int>(pt.y), std::memory_order_relaxed);
        g_has_valid_cursor.store(true, std::memory_order_relaxed);
        snap.cursor = PointD{static_cast<double>(pt.x), static_cast<double>(pt.y)};
        snap.cursor_valid = true;
    } else if (g_has_valid_cursor.load(std::memory_order_relaxed)) {
        pt.x = g_last_valid_x.load(std::memory_order_relaxed);
        pt.y = g_last_valid_y.load(std::memory_order_relaxed);
        snap.cursor = PointD{static_cast<double>(pt.x), static_cast<double>(pt.y)};
        snap.cursor_valid = true;
    } else {
        // Fallback to center of virtual screen rather than top-left (0, 0)
        pt.x = snap.virtual_screen.left + snap.virtual_screen.width() / 2;
        pt.y = snap.virtual_screen.top + snap.virtual_screen.height() / 2;
        snap.cursor = PointD{static_cast<double>(pt.x), static_cast<double>(pt.y)};
        snap.cursor_valid = false;
    }

    HMONITOR monitor = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    if (monitor != nullptr) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(monitor, &mi)) {
            snap.active_monitor = Rect{
                static_cast<int>(mi.rcMonitor.left),
                static_cast<int>(mi.rcMonitor.top),
                static_cast<int>(mi.rcMonitor.right),
                static_cast<int>(mi.rcMonitor.bottom),
            };
            return snap;
        }
    }

    snap.active_monitor = snap.virtual_screen;
    return snap;
}

} // namespace sz
