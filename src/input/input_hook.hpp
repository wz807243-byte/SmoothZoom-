#pragma once

#include "core/types.hpp"

#include <atomic>
#include <cstdint>
#include <functional>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace sz {

// Ultra-lightweight WH_MOUSE_LL hook:
// - Does NOT install WH_KEYBOARD_LL (zero typing latency)
// - Supports arbitrary keyboard modifier/key triggers AND mouse side buttons (XButton1/XButton2)
// - Smart tap-vs-hold for mouse side buttons: clicking side button alone replays normal Back/Forward;
//   holding side button + scrolling zooms smoothly without triggering Back/Forward!
class InputHook {
public:
    struct Callbacks {
        std::function<void(int raw_wheel_delta)> on_wheel;
        std::function<void()> on_cursor_move;
        std::function<void()> on_mask_modifier;              // Suppresses Start Menu / Alt menu bar
        std::function<void(WORD xbutton)> on_replay_xbutton; // Replays normal side-button click if tapped without zoom
    };

    struct HardwareCursorState {
        PointD pos{0.0, 0.0};
        std::uint64_t move_seq = 0;
        bool valid = false;
    };

    InputHook() = default;
    ~InputHook();

    InputHook(const InputHook&) = delete;
    InputHook& operator=(const InputHook&) = delete;

    bool install(const TriggerBinding& trigger, Callbacks callbacks);
    void uninstall();

    void set_trigger(const TriggerBinding& trigger) noexcept;
    void set_paused(bool paused) noexcept;

    static bool is_trigger_pressed(const TriggerBinding& binding) noexcept;
    static void send_modifier_mask_key() noexcept;
    static void replay_xbutton_click(WORD xbutton) noexcept;

    // Latest genuine hardware mouse coordinate (strictly ignores injected & touch-promoted moves)
    static HardwareCursorState hardware_cursor() noexcept;
    // Touch guard: ignores untagged touch-to-mouse WM_MOUSEMOVE landing near active synthetic fingers
    static void set_touch_guard(bool active, PointI finger0 = {0, 0}, PointI finger1 = {0, 0}) noexcept;

private:
    static std::uint64_t pack_trigger(const TriggerBinding& b) noexcept;
    static TriggerBinding unpack_trigger(std::uint64_t packed) noexcept;

    static LRESULT CALLBACK low_level_mouse_proc(int nCode, WPARAM wParam, LPARAM lParam);
    LRESULT handle_mouse_event(WPARAM wParam, const MSLLHOOKSTRUCT* ms) noexcept;

    HHOOK mouse_hook_ = nullptr;
    Callbacks callbacks_;

    std::atomic<std::uint64_t> packed_trigger_{0};
    std::atomic<bool> paused_{false};

    // Hook-thread-only state for mouse side button tap-vs-hold & one-shot menu mask
    bool side_btn_intercepted_ = false;
    bool side_btn_used_for_zoom_ = false;
    WORD intercepted_xbutton_ = 0;
    bool menu_mask_sent_ = false;

    static InputHook* active_instance_;
};

} // namespace sz
