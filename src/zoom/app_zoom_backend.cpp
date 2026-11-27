#include "zoom/app_zoom_backend.hpp"

#include "core/logger.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

namespace sz {

namespace {

inline bool is_vk_down(int vk) noexcept {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

INPUT make_key_input(WORD vk, bool key_up) noexcept {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    in.ki.dwFlags = key_up ? KEYEVENTF_KEYUP : 0;
    return in;
}

bool ensure_target_foreground(PointD cursor) noexcept {
    POINT pt{
        static_cast<LONG>(std::lround(cursor.x)),
        static_cast<LONG>(std::lround(cursor.y)),
    };
    HWND hwnd = WindowFromPoint(pt);
    if (!hwnd) {
        return false;
    }
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (!root) {
        root = hwnd;
    }
    HWND fg = GetForegroundWindow();
    if (fg == root) {
        return true;
    }

    // Only attempt gentle activation; if Windows blocks foreground change, do NOT zoom the wrong window.
    if (SetForegroundWindow(root)) {
        return GetForegroundWindow() == root;
    }
    return false;
}

} // namespace

bool AppZoomBackend::uses_numpad_zero_reset(std::string_view process_name) noexcept {
    std::string lower;
    lower.reserve(process_name.size());
    for (char c : process_name) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return lower == "antigravity.exe" ||
           lower == "code.exe" ||
           lower == "code - insiders.exe" ||
           lower == "cursor.exe" ||
           lower == "windsurf.exe" ||
           lower == "trae.exe";
}

bool AppZoomBackend::dispatch(AppZoomAction action,
                              int repeat_count,
                              PointD cursor,
                              std::string_view process_name) noexcept {
    if (repeat_count <= 0) {
        return false;
    }
    repeat_count = std::clamp(repeat_count, 1, 5);

    if (!ensure_target_foreground(cursor)) {
        SZ_LOG_DEBUG("AppZoom",
                     "Target window under cursor (proc='{}') is not foreground; skipping key injection",
                     process_name);
        return false;
    }

    WORD target_vk = VK_OEM_PLUS;
    switch (action) {
        case AppZoomAction::ZoomIn:
            target_vk = VK_OEM_PLUS;
            break;
        case AppZoomAction::ZoomOut:
            target_vk = VK_OEM_MINUS;
            break;
        case AppZoomAction::Reset:
            target_vk = uses_numpad_zero_reset(process_name) ? VK_NUMPAD0 : static_cast<WORD>('0');
            repeat_count = 1;
            break;
    }

    // Snapshot currently held modifier keys so we can cleanly isolate Ctrl+<key>
    const bool lctrl = is_vk_down(VK_LCONTROL);
    const bool rctrl = is_vk_down(VK_RCONTROL);
    const bool lalt = is_vk_down(VK_LMENU);
    const bool ralt = is_vk_down(VK_RMENU);
    const bool lshift = is_vk_down(VK_LSHIFT);
    const bool rshift = is_vk_down(VK_RSHIFT);
    const bool lwin = is_vk_down(VK_LWIN);
    const bool rwin = is_vk_down(VK_RWIN);

    const bool has_ctrl = lctrl || rctrl;
    const bool has_alt_or_win = lalt || ralt || lwin || rwin;

    std::vector<INPUT> seq;
    seq.reserve(24);

    // 1. Mask Alt/Win with unassigned VK 0xE8 before temporarily releasing them so
    //    neither the window menu bar nor the Windows Start Menu activates.
    if (has_alt_or_win) {
        seq.push_back(make_key_input(0xE8, false));
        seq.push_back(make_key_input(0xE8, true));
    }

    // 2. Temporarily lift conflicting modifiers
    if (lalt)   seq.push_back(make_key_input(VK_LMENU, true));
    if (ralt)   seq.push_back(make_key_input(VK_RMENU, true));
    if (lshift) seq.push_back(make_key_input(VK_LSHIFT, true));
    if (rshift) seq.push_back(make_key_input(VK_RSHIFT, true));
    if (lwin)   seq.push_back(make_key_input(VK_LWIN, true));
    if (rwin)   seq.push_back(make_key_input(VK_RWIN, true));

    // 3. Ensure Ctrl is down
    if (!has_ctrl) {
        seq.push_back(make_key_input(VK_LCONTROL, false));
    }

    // 4. Emit target zoom key(s)
    for (int i = 0; i < repeat_count; ++i) {
        seq.push_back(make_key_input(target_vk, false));
        seq.push_back(make_key_input(target_vk, true));
    }

    // 5. Release artificial Ctrl if user wasn't physically holding Ctrl
    if (!has_ctrl) {
        seq.push_back(make_key_input(VK_LCONTROL, true));
    }

    // 6. Restore user's physically held modifiers so continued scrolling keeps working seamlessly
    if (lwin)   seq.push_back(make_key_input(VK_LWIN, false));
    if (rwin)   seq.push_back(make_key_input(VK_RWIN, false));
    if (lshift) seq.push_back(make_key_input(VK_LSHIFT, false));
    if (rshift) seq.push_back(make_key_input(VK_RSHIFT, false));
    if (lalt)   seq.push_back(make_key_input(VK_LMENU, false));
    if (ralt)   seq.push_back(make_key_input(VK_RMENU, false));

    // Keep Alt/Win masked after restoring so final physical release doesn't pop Start/menu
    if (has_alt_or_win) {
        seq.push_back(make_key_input(0xE8, false));
        seq.push_back(make_key_input(0xE8, true));
    }

    const UINT sent = SendInput(static_cast<UINT>(seq.size()), seq.data(), sizeof(INPUT));
    if (sent != seq.size()) {
        SZ_LOG_WARN("AppZoom",
                    "SendInput sent {}/{} events for proc='{}' (err={})",
                    sent,
                    seq.size(),
                    process_name,
                    GetLastError());
        return false;
    }

    SZ_LOG_DEBUG("AppZoom",
                 "Dispatched action={} x{} (vk=0x{:02X}) to proc='{}'",
                 static_cast<int>(action),
                 repeat_count,
                 target_vk,
                 process_name);
    return true;
}

bool AppZoomBackend::dispatch_ctrl_wheel(int raw_wheel_delta,
                                         PointD cursor,
                                         std::string_view process_name) noexcept {
    (void)cursor;
    if (raw_wheel_delta == 0) {
        return false;
    }

    const bool lctrl = is_vk_down(VK_LCONTROL);
    const bool rctrl = is_vk_down(VK_RCONTROL);
    const bool lalt = is_vk_down(VK_LMENU);
    const bool ralt = is_vk_down(VK_RMENU);
    const bool lshift = is_vk_down(VK_LSHIFT);
    const bool rshift = is_vk_down(VK_RSHIFT);
    const bool lwin = is_vk_down(VK_LWIN);
    const bool rwin = is_vk_down(VK_RWIN);

    const bool has_ctrl = lctrl || rctrl;
    const bool has_alt_or_win = lalt || ralt || lwin || rwin;

    std::vector<INPUT> seq;
    seq.reserve(20);

    if (has_alt_or_win) {
        seq.push_back(make_key_input(0xE8, false));
        seq.push_back(make_key_input(0xE8, true));
    }

    if (lalt)   seq.push_back(make_key_input(VK_LMENU, true));
    if (ralt)   seq.push_back(make_key_input(VK_RMENU, true));
    if (lshift) seq.push_back(make_key_input(VK_LSHIFT, true));
    if (rshift) seq.push_back(make_key_input(VK_RSHIFT, true));
    if (lwin)   seq.push_back(make_key_input(VK_LWIN, true));
    if (rwin)   seq.push_back(make_key_input(VK_RWIN, true));

    if (!has_ctrl) {
        seq.push_back(make_key_input(VK_LCONTROL, false));
    }

    INPUT wheel{};
    wheel.type = INPUT_MOUSE;
    wheel.mi.dwFlags = MOUSEEVENTF_WHEEL;
    wheel.mi.mouseData = static_cast<DWORD>(raw_wheel_delta);
    wheel.mi.dwExtraInfo = static_cast<ULONG_PTR>(kSyntheticInputMagic);
    seq.push_back(wheel);

    if (!has_ctrl) {
        seq.push_back(make_key_input(VK_LCONTROL, true));
    }

    if (lwin)   seq.push_back(make_key_input(VK_LWIN, false));
    if (rwin)   seq.push_back(make_key_input(VK_RWIN, false));
    if (lshift) seq.push_back(make_key_input(VK_LSHIFT, false));
    if (rshift) seq.push_back(make_key_input(VK_RSHIFT, false));
    if (lalt)   seq.push_back(make_key_input(VK_LMENU, false));
    if (ralt)   seq.push_back(make_key_input(VK_RMENU, false));

    if (has_alt_or_win) {
        seq.push_back(make_key_input(0xE8, false));
        seq.push_back(make_key_input(0xE8, true));
    }

    const UINT sent = SendInput(static_cast<UINT>(seq.size()), seq.data(), sizeof(INPUT));
    if (sent != seq.size()) {
        SZ_LOG_WARN("AppZoom",
                    "Ctrl+Wheel SendInput sent {}/{} events for proc='{}' (err={})",
                    sent,
                    seq.size(),
                    process_name,
                    GetLastError());
        return false;
    }

    SZ_LOG_DEBUG("AppZoom", "Dispatched Ctrl+Wheel delta={} to proc='{}'", raw_wheel_delta, process_name);
    return true;
}

} // namespace sz
