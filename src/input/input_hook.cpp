#include "input/input_hook.hpp"

#include "core/logger.hpp"

namespace sz {

InputHook* InputHook::active_instance_ = nullptr;

namespace {

inline bool is_vk_down(int vk) noexcept {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

// Official Microsoft touch-to-mouse promotion signature (MI_WP_SIGNATURE)
constexpr std::uintptr_t kTouchMouseSigMask = 0xFFFFFF00ULL;
constexpr std::uintptr_t kTouchMouseSig = 0xFF515700ULL;

std::atomic<int> g_hw_cursor_x{0};
std::atomic<int> g_hw_cursor_y{0};
std::atomic<bool> g_hw_cursor_valid{false};
std::atomic<std::uint64_t> g_hw_move_seq{0};

std::atomic<bool> g_touch_guard_active{false};
std::atomic<int> g_touch_f0_x{0};
std::atomic<int> g_touch_f0_y{0};
std::atomic<int> g_touch_f1_x{0};
std::atomic<int> g_touch_f1_y{0};

std::atomic<bool> g_xbutton1_held{false};
std::atomic<bool> g_xbutton2_held{false};

inline bool near_point(POINT pt, int tx, int ty, int radius) noexcept {
    const int dx = static_cast<int>(pt.x) - tx;
    const int dy = static_cast<int>(pt.y) - ty;
    return (dx >= -radius && dx <= radius && dy >= -radius && dy <= radius);
}

bool match_keyboard_modifiers(const TriggerBinding& binding) noexcept {
    const bool ctrl = is_vk_down(VK_CONTROL);
    const bool alt = is_vk_down(VK_MENU);
    const bool shift = is_vk_down(VK_SHIFT);
    const bool win = is_vk_down(VK_LWIN) || is_vk_down(VK_RWIN);
    return ctrl == binding.ctrl &&
           alt == binding.alt &&
           shift == binding.shift &&
           win == binding.win;
}

} // namespace

std::uint64_t InputHook::pack_trigger(const TriggerBinding& b) noexcept {
    std::uint64_t v = 0;
    if (b.ctrl) v |= 1ULL << 0;
    if (b.alt) v |= 1ULL << 1;
    if (b.shift) v |= 1ULL << 2;
    if (b.win) v |= 1ULL << 3;
    v |= (static_cast<std::uint64_t>(static_cast<std::uint32_t>(b.extra_vk)) & 0xFFFFULL) << 8;
    return v;
}

TriggerBinding InputHook::unpack_trigger(std::uint64_t packed) noexcept {
    TriggerBinding b{false, false, false, false, 0};
    b.ctrl = (packed & (1ULL << 0)) != 0;
    b.alt = (packed & (1ULL << 1)) != 0;
    b.shift = (packed & (1ULL << 2)) != 0;
    b.win = (packed & (1ULL << 3)) != 0;
    b.extra_vk = static_cast<int>((packed >> 8) & 0xFFFFULL);
    return b;
}

InputHook::~InputHook() {
    uninstall();
}

bool InputHook::install(const TriggerBinding& trigger, Callbacks callbacks) {
    if (mouse_hook_ != nullptr) {
        return true;
    }

    packed_trigger_.store(pack_trigger(trigger), std::memory_order_release);
    callbacks_ = std::move(callbacks);
    side_btn_intercepted_ = false;
    side_btn_used_for_zoom_ = false;
    intercepted_xbutton_ = 0;
    g_xbutton1_held.store(false, std::memory_order_relaxed);
    g_xbutton2_held.store(false, std::memory_order_relaxed);
    active_instance_ = this;

    mouse_hook_ = SetWindowsHookExW(WH_MOUSE_LL, low_level_mouse_proc, GetModuleHandleW(nullptr), 0);
    if (!mouse_hook_) {
        const DWORD err = GetLastError();
        active_instance_ = nullptr;
        SZ_LOG_ERROR("InputHook", "SetWindowsHookExW(WH_MOUSE_LL) failed (Win32 error {})", err);
        return false;
    }

    SZ_LOG_INFO("InputHook", "Low-level mouse hook installed (trigger={})", format_trigger_config(trigger));
    return true;
}

void InputHook::uninstall() {
    if (mouse_hook_) {
        UnhookWindowsHookEx(mouse_hook_);
        mouse_hook_ = nullptr;
        SZ_LOG_INFO("InputHook", "Low-level mouse hook uninstalled");
    }
    side_btn_intercepted_ = false;
    side_btn_used_for_zoom_ = false;
    g_xbutton1_held.store(false, std::memory_order_relaxed);
    g_xbutton2_held.store(false, std::memory_order_relaxed);
    if (active_instance_ == this) {
        active_instance_ = nullptr;
    }
}

void InputHook::set_trigger(const TriggerBinding& trigger) noexcept {
    packed_trigger_.store(pack_trigger(trigger), std::memory_order_release);
    if (!trigger.uses_xbutton()) {
        g_xbutton1_held.store(false, std::memory_order_relaxed);
        g_xbutton2_held.store(false, std::memory_order_relaxed);
    }
}

void InputHook::set_paused(bool paused) noexcept {
    paused_.store(paused, std::memory_order_relaxed);
    if (paused) {
        g_xbutton1_held.store(false, std::memory_order_relaxed);
        g_xbutton2_held.store(false, std::memory_order_relaxed);
    }
}

bool InputHook::is_trigger_pressed(const TriggerBinding& binding) noexcept {
    if (!binding.is_valid()) {
        return false;
    }
    if (!match_keyboard_modifiers(binding)) {
        return false;
    }
    if (binding.extra_vk == 0) {
        return true;
    }
    if (binding.uses_xbutton1()) {
        return g_xbutton1_held.load(std::memory_order_acquire) || is_vk_down(VK_XBUTTON1);
    }
    if (binding.uses_xbutton2()) {
        return g_xbutton2_held.load(std::memory_order_acquire) || is_vk_down(VK_XBUTTON2);
    }
    return is_vk_down(binding.extra_vk);
}

void InputHook::send_modifier_mask_key() noexcept {
    // If Ctrl is already held, Windows natively suppresses solo Alt-menu / Win-Start-Menu activation.
    // For solo Alt / solo Win, pulse VK_CONTROL instead of a non-modifier key (e.g. 0xE8) so Windows
    // MouseVanish ("hide pointer while typing") & Electron editor cursor flicker are NEVER triggered!
    if (is_vk_down(VK_CONTROL)) {
        return;
    }
    INPUT inputs[2]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_CONTROL;
    inputs[0].ki.dwExtraInfo = static_cast<ULONG_PTR>(kSyntheticInputMagic);
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = VK_CONTROL;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[1].ki.dwExtraInfo = static_cast<ULONG_PTR>(kSyntheticInputMagic);
    SendInput(2, inputs, sizeof(INPUT));
}

void InputHook::replay_xbutton_click(WORD xbutton) noexcept {
    if (xbutton != XBUTTON1 && xbutton != XBUTTON2) {
        return;
    }
    INPUT inputs[2]{};
    inputs[0].type = INPUT_MOUSE;
    inputs[0].mi.dwFlags = MOUSEEVENTF_XDOWN;
    inputs[0].mi.mouseData = xbutton;
    inputs[0].mi.dwExtraInfo = static_cast<ULONG_PTR>(kSyntheticInputMagic);

    inputs[1].type = INPUT_MOUSE;
    inputs[1].mi.dwFlags = MOUSEEVENTF_XUP;
    inputs[1].mi.mouseData = xbutton;
    inputs[1].mi.dwExtraInfo = static_cast<ULONG_PTR>(kSyntheticInputMagic);

    SendInput(2, inputs, sizeof(INPUT));
}

InputHook::HardwareCursorState InputHook::hardware_cursor() noexcept {
    HardwareCursorState st;
    st.move_seq = g_hw_move_seq.load(std::memory_order_acquire);
    st.valid = g_hw_cursor_valid.load(std::memory_order_relaxed);
    st.pos.x = static_cast<double>(g_hw_cursor_x.load(std::memory_order_relaxed));
    st.pos.y = static_cast<double>(g_hw_cursor_y.load(std::memory_order_relaxed));
    return st;
}

void InputHook::set_touch_guard(bool active, PointI finger0, PointI finger1) noexcept {
    if (active) {
        g_touch_f0_x.store(finger0.x, std::memory_order_relaxed);
        g_touch_f0_y.store(finger0.y, std::memory_order_relaxed);
        g_touch_f1_x.store(finger1.x, std::memory_order_relaxed);
        g_touch_f1_y.store(finger1.y, std::memory_order_relaxed);
        g_touch_guard_active.store(true, std::memory_order_release);
    } else {
        g_touch_guard_active.store(false, std::memory_order_release);
    }
}

LRESULT CALLBACK InputHook::low_level_mouse_proc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0 && active_instance_ != nullptr && lParam != 0) {
        const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        const LRESULT handled = active_instance_->handle_mouse_event(wParam, ms);
        if (handled != 0) {
            return handled;
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT InputHook::handle_mouse_event(WPARAM wParam, const MSLLHOOKSTRUCT* ms) noexcept {
    // Pass through synthetic mouse events injected by SmoothZoom itself (prevents recursion)
    if (ms && static_cast<std::uintptr_t>(ms->dwExtraInfo) == kSyntheticInputMagic) {
        return 0;
    }

    if (wParam == WM_MOUSEMOVE) {
        if (menu_mask_sent_ && !is_vk_down(VK_MENU) && !is_vk_down(VK_LWIN) && !is_vk_down(VK_RWIN)) {
            menu_mask_sent_ = false;
        }
        const DWORD flags = ms ? ms->flags : 0;
        const std::uintptr_t extra = ms ? static_cast<std::uintptr_t>(ms->dwExtraInfo) : 0;
        const bool is_injected = (flags & (LLMHF_INJECTED | LLMHF_LOWER_IL_INJECTED)) != 0;
        const bool is_touch_promoted = (extra & kTouchMouseSigMask) == kTouchMouseSig;
        bool near_synthetic_finger = false;
        if (ms && g_touch_guard_active.load(std::memory_order_acquire)) {
            const int f0x = g_touch_f0_x.load(std::memory_order_relaxed);
            const int f0y = g_touch_f0_y.load(std::memory_order_relaxed);
            const int f1x = g_touch_f1_x.load(std::memory_order_relaxed);
            const int f1y = g_touch_f1_y.load(std::memory_order_relaxed);
            near_synthetic_finger = near_point(ms->pt, f0x, f0y, 20) || near_point(ms->pt, f1x, f1y, 20);
        }
        if (!is_injected && !is_touch_promoted && !near_synthetic_finger && ms) {
            g_hw_cursor_x.store(static_cast<int>(ms->pt.x), std::memory_order_relaxed);
            g_hw_cursor_y.store(static_cast<int>(ms->pt.y), std::memory_order_relaxed);
            g_hw_cursor_valid.store(true, std::memory_order_relaxed);
            g_hw_move_seq.fetch_add(1, std::memory_order_release);
            if (callbacks_.on_cursor_move) {
                callbacks_.on_cursor_move();
            }
        }
        return 0;
    }

    const TriggerBinding binding = unpack_trigger(packed_trigger_.load(std::memory_order_acquire));

    // Handle Mouse Side Button UP even if paused mid-press so button state never sticks
    if (wParam == WM_XBUTTONUP && ms) {
        const WORD xbtn = HIWORD(ms->mouseData);
        if (xbtn == XBUTTON1) g_xbutton1_held.store(false, std::memory_order_release);
        if (xbtn == XBUTTON2) g_xbutton2_held.store(false, std::memory_order_release);

        if (side_btn_intercepted_ && xbtn == intercepted_xbutton_) {
            side_btn_intercepted_ = false;
            const bool used_for_zoom = side_btn_used_for_zoom_;
            side_btn_used_for_zoom_ = false;
            intercepted_xbutton_ = 0;

            // If user just clicked the side button without scrolling/zooming, replay normal Back/Forward click!
            if (!used_for_zoom && callbacks_.on_replay_xbutton) {
                callbacks_.on_replay_xbutton(xbtn);
            }
            return 1;
        }
        return 0;
    }

    if (paused_.load(std::memory_order_relaxed)) {
        return 0;
    }

    if (wParam == WM_XBUTTONDOWN && ms) {
        const WORD xbtn = HIWORD(ms->mouseData);
        const bool matches_xbtn =
            (xbtn == XBUTTON1 && binding.uses_xbutton1()) ||
            (xbtn == XBUTTON2 && binding.uses_xbutton2());
        if (matches_xbtn && match_keyboard_modifiers(binding)) {
            if (xbtn == XBUTTON1) g_xbutton1_held.store(true, std::memory_order_release);
            if (xbtn == XBUTTON2) g_xbutton2_held.store(true, std::memory_order_release);
            side_btn_intercepted_ = true;
            side_btn_used_for_zoom_ = false;
            intercepted_xbutton_ = xbtn;
            return 1; // Defer Back/Forward until we know whether user scrolls to zoom or taps
        }
        return 0;
    }

    if (wParam == WM_MOUSEWHEEL && ms) {
        if (menu_mask_sent_ && !is_vk_down(VK_MENU) && !is_vk_down(VK_LWIN) && !is_vk_down(VK_RWIN)) {
            menu_mask_sent_ = false;
        }
        if (is_trigger_pressed(binding)) {
            const short delta = static_cast<short>(HIWORD(ms->mouseData));
            if (delta != 0 && callbacks_.on_wheel) {
                if (side_btn_intercepted_) {
                    side_btn_used_for_zoom_ = true;
                }
                callbacks_.on_wheel(static_cast<int>(delta));
                if (binding.needs_menu_mask() && !menu_mask_sent_ && callbacks_.on_mask_modifier) {
                    menu_mask_sent_ = true;
                    callbacks_.on_mask_modifier();
                }
            }
            return 1;
        }
        return 0;
    }

    return 0;
}

} // namespace sz
