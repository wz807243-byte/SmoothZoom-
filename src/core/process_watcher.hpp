#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace sz {

// Anti-cheat-safe process watcher:
// Uses CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) exclusively — NEVER calls OpenProcess()
// on game processes (100% friendly to Easy Anti-Cheat / Vanguard / BattlEye).
// Detects matching games/apps whether they are foreground, fullscreen, minimized, or in the background.
class ProcessWatcher {
public:
    // Pure unit-testable matcher: returns the first matching process name (lowercase) or empty string.
    static std::string find_matching_process(const std::vector<std::string>& running_procs,
                                             const std::vector<std::string>& blocklist);

    // Enumerates all running process basenames (UTF-8 lowercase, e.g. "r5apex.exe") without OpenProcess.
    static std::vector<std::string> enumerate_running_processes();

    // Convenience: returns first currently running process in blocklist, or empty if none is running.
    static std::string find_active_excluded_process(const std::vector<std::string>& blocklist);

    // Enumerates deduplicated process basenames of currently visible top-level application windows
    // (for quick selection inside the tray manager UI; excludes SmoothZoom and system shell noise).
    static std::vector<std::string> enumerate_visible_window_processes();
};

} // namespace sz
