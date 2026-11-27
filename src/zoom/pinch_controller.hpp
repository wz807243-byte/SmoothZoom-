#pragma once

#include "core/config.hpp"
#include "core/types.hpp"

namespace sz {

enum class TouchAction {
    None = 0,
    Down = 1,
    Update = 2,
    Up = 3,
};

struct PinchFrame {
    TouchAction action = TouchAction::None;
    PointI finger0{0, 0};
    PointI finger1{0, 0};
};

// Pure, deterministic two-finger touch pinch gesture synthesizer (zero Win32 dependencies).
// Generates cursor-anchored, log-radius smoothed pinch contacts with safe window-edge clamping
// and seamless boundary ratcheting ("re-grip").
class PinchController {
public:
    explicit PinchController(const AppConfig& config = AppConfig{});

    void set_config(const AppConfig& config);
    const AppConfig& config() const noexcept { return config_; }

    // Feed fractional mouse wheel notches (raw_delta / 120.0).
    // Returns false if window_bounds is too small for a safe two-finger pinch gesture.
    bool apply_wheel(double wheel_notches, PointD cursor, const Rect& window_bounds);

    // Request a smooth pinch-out reset gesture (for pinch-only apps on reset hotkey/middle-click).
    bool request_pinch_out_reset(PointD cursor, const Rect& window_bounds);

    // Advance gesture state machine by dt_sec and produce the touch frame to inject (if any).
    PinchFrame step(double dt_sec, PointD cursor, bool modifier_held);

    // Immediately force fingers up on shutdown/pause/mode switch so no stuck touch contact can remain.
    PinchFrame force_release();

    bool is_active() const noexcept { return phase_ != Phase::Idle; }
    bool should_sleep() const noexcept { return phase_ == Phase::Idle; }
    bool has_contacts_down() const noexcept { return contacts_down_; }

    // Helper: check if a window rect is large enough to safely place two diagonal touch points.
    static bool can_fit_in_bounds(const Rect& window_bounds) noexcept;

private:
    enum class Phase {
        Idle,
        Active,
        BrakeBeforeUp, // Hold contacts stationary briefly so target app touch-velocity decays to 0 before UP
        RatchetLift,
    };

    bool begin_stroke(double log_delta, PointD cursor, const Rect& window_bounds);
    void compute_fingers(double radius, PointI& out_f0, PointI& out_f1) const noexcept;
    void split_target_and_overflow(double desired_log_r) noexcept;
    static double smooth_alpha(double dt_sec, double tau_ms) noexcept;

    AppConfig config_;
    Phase phase_ = Phase::Idle;
    bool contacts_down_ = false;
    bool need_down_ = false;
    bool lift_sent_ = false;
    bool brake_for_ratchet_ = false;

    PointD center_{0.0, 0.0};
    PointD anchor_cursor_{0.0, 0.0};
    Rect current_bounds_{0, 0, 0, 0};

    double r_min_ = 34.0;
    double r_max_ = 360.0;
    double current_log_r_ = 0.0;
    double target_log_r_ = 0.0;
    double overflow_log_ratio_ = 0.0;

    PointD next_cursor_{0.0, 0.0};
    Rect next_bounds_{0, 0, 0, 0};

    PointI last_f0_{0, 0};
    PointI last_f1_{0, 0};
    double idle_hold_sec_ = 0.0;
    double brake_elapsed_sec_ = 0.0;
    double ratchet_cooldown_sec_ = 0.0;
};

} // namespace sz
