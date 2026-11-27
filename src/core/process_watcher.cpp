#include "core/process_watcher.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <unordered_set>

namespace sz {

namespace {

std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string wide_to_utf8_lower(const wchar_t* wstr) {
    if (!wstr || wstr[0] == L'\0') {
        return {};
    }
    const int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) {
        return {};
    }
    std::string out(static_cast<std::size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return to_lower_ascii(std::move(out));
}

bool is_shell_noise_process(std::string_view proc) noexcept {
    return proc.empty() ||
           proc == "smoothzoom.exe" ||
           proc == "explorer.exe" ||
           proc == "textinputhost.exe" ||
           proc == "shellexperiencehost.exe" ||
           proc == "startmenuexperiencehost.exe" ||
           proc == "searchhost.exe" ||
           proc == "applicationframehost.exe" ||
           proc == "systemsettings.exe";
}

} // namespace

std::string ProcessWatcher::find_matching_process(const std::vector<std::string>& running_procs,
                                                  const std::vector<std::string>& blocklist) {
    if (running_procs.empty() || blocklist.empty()) {
        return {};
    }

    std::unordered_set<std::string> blocked;
    blocked.reserve(blocklist.size());
    for (const auto& entry : blocklist) {
        std::string lower = to_lower_ascii(entry);
        if (!lower.empty()) {
            blocked.insert(std::move(lower));
        }
    }
    if (blocked.empty()) {
        return {};
    }

    for (const auto& proc : running_procs) {
        std::string lower = to_lower_ascii(proc);
        if (blocked.find(lower) != blocked.end()) {
            return lower;
        }
    }
    return {};
}

std::vector<std::string> ProcessWatcher::enumerate_running_processes() {
    std::vector<std::string> result;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return result;
    }

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            std::string name = wide_to_utf8_lower(pe.szExeFile);
            if (!name.empty()) {
                result.push_back(std::move(name));
            }
        } while (Process32NextW(snap, &pe));
    }

    CloseHandle(snap);
    return result;
}

std::string ProcessWatcher::find_active_excluded_process(const std::vector<std::string>& blocklist) {
    if (blocklist.empty()) {
        return {};
    }
    return find_matching_process(enumerate_running_processes(), blocklist);
}

std::vector<std::string> ProcessWatcher::enumerate_visible_window_processes() {
    // Map PID -> process basename using Toolhelp32 snapshot (zero OpenProcess calls!)
    std::unordered_map<DWORD, std::string> pid_to_name;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return {};
    }

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            std::string name = wide_to_utf8_lower(pe.szExeFile);
            if (!name.empty()) {
                pid_to_name.emplace(pe.th32ProcessID, std::move(name));
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    struct EnumCtx {
        const std::unordered_map<DWORD, std::string>* pid_map;
        std::unordered_set<std::string> seen;
        std::vector<std::string> list;
    } ctx{&pid_to_name, {}, {}};

    EnumWindows(
        [](HWND hwnd, LPARAM lParam) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lParam);
            if (!IsWindowVisible(hwnd)) {
                return TRUE;
            }
            if (GetWindowTextLengthW(hwnd) <= 0) {
                return TRUE;
            }
            const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) != 0) {
                return TRUE;
            }
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == 0) {
                return TRUE;
            }
            auto it = c->pid_map->find(pid);
            if (it != c->pid_map->end() && !is_shell_noise_process(it->second)) {
                if (c->seen.insert(it->second).second) {
                    c->list.push_back(it->second);
                }
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    std::sort(ctx.list.begin(), ctx.list.end());
    return ctx.list;
}

} // namespace sz
