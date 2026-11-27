#include "zoom/pinch_controller.hpp"

#include <algorithm>
#include <cmath>

namespace sz {

namespace {

constexpr double kDiagUnit = 0.7071067811865475; // 1 / sqrt(2)
constexpr int kInsetLeft = 12;
constexpr int kInsetTop = 12;
constexpr int kInsetRight = 26; // Extra clearance for typical browser vertical scrollbars
constexpr int kInsetBottom = 12;
constexpr int kMinSafeWidth = 110;
constexpr int kMinSafeHeight = 110;

constexpr double kMinRadiusPx = 34.0;
constexpr double kMaxRadiusCapPx = 400.0;
constexpr double kLogConvergeEps = 1e-3;
constexpr double kRatchetOverflowMin = 0.025;
constexpr double kMaxOverflowLogRatio = 1.25; // Cap queued ratchet overflow when over-scrolling at browser max zoom
constexpr double kZeroVelocityBrakeSec = 0.055; // Hold fingers stationary 55ms before UP to kill touch-inertia fling
constexpr double kRatchetCooldownSec = 0.025;
constexpr double kReanchorCursorDistPx = 56.0;
constexpr double kReleaseMoveDistPx = 64.0;
constexpr double kMinDtSec = 0.0005;
constexpr double kMaxDtSec = 0.05;

Rect make_safe_rect(const Rect& b) noexcept {
    return Rect{
        b.left + kInsetLeft,
        b.top + kInsetTop,
        b.right - kInsetRight,
        b.bottom - kInsetBottom,
    };
}

} // namespace

PinchController::PinchController(const AppConfig& config) : config_(config) {
    config_.sanitize();
}

void PinchController::set_config(const AppConfig& config) {
    config_ = config;
    config_.sanitize();
}

bool PinchController::can_fit_in_bounds(const Rect& window_bounds) noexcept {
    const Rect safe = make_safe_rect(window_bounds);
    return safe.width() >= kMinSafeWidth && safe.height() >= kMinSafeHeight;
}

double PinchController::smooth_alpha(double dt_sec, double tau_ms) noexcept {
    if (tau_ms <= 0.5) {
        return 1.0;
    }
    return 1.0 - std::exp(-dt_sec / (tau_ms * 0.001));
}

void PinchController::compute_fingers(double radius, PointI& out_f0, PointI& out_f1) const noexcept {
    const double dx = radius * kDiagUnit;
    const double dy = radius * kDiagUnit;
    out_f0 = PointI{
        static_cast<int>(std::lround(center_.x - dx)),
        static_cast<int>(std::lround(center_.y - dy)),
    };
    out_f1 = PointI{
        static_cast<int>(std::lround(center_.x + dx)),
        static_cast<int>(std::lround(center_.y + dy)),
    };
}

void PinchController::split_target_and_overflow(double desired_log_r) noexcept {
    const double log_min = std::log(r_min_);
    const double log_max = std::log(r_max_);
    if (desired_log_r > log_max) {
        target_log_r_ = log_max;
        overflow_log_ratio_ = std::min(desired_log_r - log_max, kMaxOverflowLogRatio);
    } else if (desired_log_r < log_min) {
        target_log_r_ = log_min;
        overflow_log_ratio_ = std::max(desired_log_r - log_min, -kMaxOverflowLogRatio);
    } else {
        target_log_r_ = desired_log_r;
        overflow_log_ratio_ = 0.0;
    }
}

bool PinchController::begin_stroke(double log_delta, PointD cursor, const Rect& window_bounds) {
    if (!can_fit_in_bounds(window_bounds)) {
        return false;
    }

    const Rect safe = make_safe_rect(window_bounds);
    const double half_w = static_cast<double>(safe.width()) * 0.5;
    const double half_h = static_cast<double>(safe.height()) * 0.5;

    const double desired_margin = std::min({96.0, half_w, half_h});
    const double min_cx = static_cast<double>(safe.left) + desired_margin;
    const double max_cx = static_cast<double>(safe.right) - desired_margin;
    const double min_cy = static_cast<double>(safe.top) + desired_margin;
    const double max_cy = static_cast<double>(safe.bottom) - desired_margin;

    center_.x = std::clamp(cursor.x, min_cx, max_cx);
    center_.y = std::clamp(cursor.y, min_cy, max_cy);
    anchor_cursor_ = cursor;
    current_bounds_ = window_bounds;

    const double avail_x = std::min(center_.x - static_cast<double>(safe.left),
                                    static_cast<double>(safe.right) - center_.x);
    const double avail_y = std::min(center_.y - static_cast<double>(safe.top),
                                    static_cast<double>(safe.bottom) - center_.y);
    const double max_diag_r = std::min(avail_x, avail_y) / kDiagUnit;

    r_min_ = kMinRadiusPx;
    r_max_ = std::min(max_diag_r, kMaxRadiusCapPx);
    if (r_max_ <= r_min_ + 18.0) {
        return false;
    }

    double r0 = 0.0;
    if (log_delta >= 0.0) {
        r0 = std::clamp(r_max_ * 0.25, r_min_ + 16.0, std::min(92.0, r_max_ * 0.5));
    } else {
        r0 = std::clamp(r_max_ * 0.80, std::min(r_max_ - 16.0, 150.0), std::min(320.0, r_max_));
    }

    current_log_r_ = std::log(r0);
    overflow_log_ratio_ = 0.0;
    split_target_and_overflow(current_log_r_ + log_delta);

    phase_ = Phase::Active;
    need_down_ = true;
    lift_sent_ = false;
    brake_for_ratchet_ = false;
    idle_hold_sec_ = 0.0;
    brake_elapsed_sec_ = 0.0;
    ratchet_cooldown_sec_ = 0.0;
    return true;
}

bool PinchController::apply_wheel(double wheel_notches, PointD cursor, const Rect& window_bounds) {
    if (!std::isfinite(wheel_notches) || wheel_notches == 0.0) {
        return false;
    }

    const double effective = config_.invert_wheel ? -wheel_notches : wheel_notches;
    const double log_delta = effective * std::log(config_.pinch_zoom_step);

    if (phase_ == Phase::Idle) {
        return begin_stroke(log_delta, cursor, window_bounds);
    }

    if (phase_ == Phase::RatchetLift) {
        overflow_log_ratio_ = std::clamp(overflow_log_ratio_ + log_delta, -kMaxOverflowLogRatio, kMaxOverflowLogRatio);
        next_cursor_ = cursor;
        if (can_fit_in_bounds(window_bounds)) {
            next_bounds_ = window_bounds;
        }
        return true;
    }

    if (phase_ == Phase::BrakeBeforeUp) {
        // Contacts are still down! If we were braking to release (not ratcheting), seamlessly resume Active.
        if (!brake_for_ratchet_) {
            phase_ = Phase::Active;
            brake_elapsed_sec_ = 0.0;
            idle_hold_sec_ = 0.0;
            const double desired = target_log_r_ + overflow_log_ratio_ + log_delta;
            split_target_and_overflow(desired);
            return true;
        }
        overflow_log_ratio_ = std::clamp(overflow_log_ratio_ + log_delta, -kMaxOverflowLogRatio, kMaxOverflowLogRatio);
        next_cursor_ = cursor;
        if (can_fit_in_bounds(window_bounds)) {
            next_bounds_ = window_bounds;
        }
        return true;
    }

    // Phase::Active
    const double moved_dist = std::hypot(cursor.x - anchor_cursor_.x, cursor.y - anchor_cursor_.y);
    if (moved_dist > kReanchorCursorDistPx && can_fit_in_bounds(window_bounds)) {
        // Brake to zero velocity first, then lift and re-anchor at new cursor position
        phase_ = Phase::BrakeBeforeUp;
        brake_for_ratchet_ = true;
        brake_elapsed_sec_ = idle_hold_sec_;
        overflow_log_ratio_ = std::clamp(log_delta, -kMaxOverflowLogRatio, kMaxOverflowLogRatio);
        next_cursor_ = cursor;
        next_bounds_ = window_bounds;
        return true;
    }

    const double desired = target_log_r_ + overflow_log_ratio_ + log_delta;
    split_target_and_overflow(desired);
    idle_hold_sec_ = 0.0;
    return true;
}

bool PinchController::request_pinch_out_reset(PointD cursor, const Rect& window_bounds) {
    const double reset_log_delta = -std::log(5.0);
    if (phase_ == Phase::Idle) {
        return begin_stroke(reset_log_delta, cursor, window_bounds);
    }
    if (phase_ == Phase::Active || phase_ == Phase::BrakeBeforeUp) {
        phase_ = Phase::Active;
        brake_for_ratchet_ = false;
        brake_elapsed_sec_ = 0.0;
        split_target_and_overflow(current_log_r_ + reset_log_delta);
        idle_hold_sec_ = 0.0;
        return true;
    }
    overflow_log_ratio_ = std::clamp(reset_log_delta, -kMaxOverflowLogRatio, kMaxOverflowLogRatio);
    next_cursor_ = cursor;
    if (can_fit_in_bounds(window_bounds)) {
        next_bounds_ = window_bounds;
    }
    return true;
}

PinchFrame PinchController::step(double dt_sec, PointD cursor, bool modifier_held) {
    dt_sec = std::clamp(dt_sec, kMinDtSec, kMaxDtSec);

    if (phase_ == Phase::Idle) {
        return PinchFrame{};
    }

    // 1. BrakeBeforeUp: hold fingers completely stationary for >=55ms before lifting so
    //    Chromium / DirectManipulation touch velocity decays to 0 px/s (prevents top-left inertia fling!)
    if (phase_ == Phase::BrakeBeforeUp) {
        if (!modifier_held) {
            // User released modifier: cancel any pending ratchet immediately!
            brake_for_ratchet_ = false;
            overflow_log_ratio_ = 0.0;
        }

        brake_elapsed_sec_ += dt_sec;
        if (brake_elapsed_sec_ < kZeroVelocityBrakeSec && contacts_down_) {
            // Emit stationary Update at exact last coordinates to explicitly feed zero delta to velocity tracker
            return PinchFrame{TouchAction::Update, last_f0_, last_f1_};
        }

        if (brake_for_ratchet_ && std::abs(overflow_log_ratio_) >= kRatchetOverflowMin) {
            phase_ = Phase::RatchetLift;
            lift_sent_ = true;
            ratchet_cooldown_sec_ = 0.0;
            brake_for_ratchet_ = false;
            if (contacts_down_) {
                contacts_down_ = false;
                return PinchFrame{TouchAction::Up, last_f0_, last_f1_};
            }
            return PinchFrame{};
        }

        phase_ = Phase::Idle;
        overflow_log_ratio_ = 0.0;
        brake_for_ratchet_ = false;
        if (contacts_down_) {
            contacts_down_ = false;
            return PinchFrame{TouchAction::Up, last_f0_, last_f1_};
        }
        return PinchFrame{};
    }

    // 2. RatchetLift: wait brief cooldown after UP before landing fresh DOWN stroke
    if (phase_ == Phase::RatchetLift) {
        if (!modifier_held) {
            // User released modifier during ratchet cooldown: stop cleanly, do NOT start a phantom stroke!
            overflow_log_ratio_ = 0.0;
            if (!lift_sent_ && contacts_down_) {
                contacts_down_ = false;
                phase_ = Phase::Idle;
                return PinchFrame{TouchAction::Up, last_f0_, last_f1_};
            }
            phase_ = Phase::Idle;
            lift_sent_ = false;
            return PinchFrame{};
        }

        if (!lift_sent_) {
            lift_sent_ = true;
            ratchet_cooldown_sec_ = 0.0;
            if (contacts_down_) {
                contacts_down_ = false;
                return PinchFrame{TouchAction::Up, last_f0_, last_f1_};
            }
            return PinchFrame{};
        }

        ratchet_cooldown_sec_ += dt_sec;
        if (ratchet_cooldown_sec_ < kRatchetCooldownSec) {
            return PinchFrame{};
        }

        if (std::abs(overflow_log_ratio_) >= kRatchetOverflowMin) {
            const double carry = overflow_log_ratio_;
            overflow_log_ratio_ = 0.0;
            const Rect bounds = can_fit_in_bounds(next_bounds_) ? next_bounds_ : current_bounds_;
            if (begin_stroke(carry, next_cursor_, bounds)) {
                need_down_ = false;
                contacts_down_ = true;
                compute_fingers(std::exp(current_log_r_), last_f0_, last_f1_);
                return PinchFrame{TouchAction::Down, last_f0_, last_f1_};
            }
        }

        phase_ = Phase::Idle;
        lift_sent_ = false;
        overflow_log_ratio_ = 0.0;
        return PinchFrame{};
    }

    // 3. Phase::Active
    if (need_down_) {
        need_down_ = false;
        contacts_down_ = true;
        compute_fingers(std::exp(current_log_r_), last_f0_, last_f1_);
        return PinchFrame{TouchAction::Down, last_f0_, last_f1_};
    }

    // If user released modifier key while over-scrolling past max zoom:
    // immediately cancel queued overflow and brake cleanly to zero velocity before lifting!
    if (!modifier_held) {
        overflow_log_ratio_ = 0.0;
    }

    const double alpha = smooth_alpha(dt_sec, config_.pinch_smooth_ms);
    current_log_r_ += (target_log_r_ - current_log_r_) * alpha;
    if (std::abs(target_log_r_ - current_log_r_) < kLogConvergeEps) {
        current_log_r_ = target_log_r_;
    }

    PointI f0{};
    PointI f1{};
    compute_fingers(std::exp(current_log_r_), f0, f1);

    const bool converged = (current_log_r_ == target_log_r_);

    if (f0 != last_f0_ || f1 != last_f1_) {
        last_f0_ = f0;
        last_f1_ = f1;
        idle_hold_sec_ = 0.0;
        return PinchFrame{TouchAction::Update, f0, f1};
    }

    if (converged && modifier_held && std::abs(overflow_log_ratio_) >= kRatchetOverflowMin) {
        // Reached radius boundary with pending extra zoom: BRAKE to zero velocity first, then ratchet!
        phase_ = Phase::BrakeBeforeUp;
        brake_for_ratchet_ = true;
        brake_elapsed_sec_ = idle_hold_sec_;
        next_cursor_ = anchor_cursor_;
        next_bounds_ = current_bounds_;
        return PinchFrame{TouchAction::Update, last_f0_, last_f1_};
    }

    if (converged) {
        idle_hold_sec_ += dt_sec;
        const double release_delay_sec = config_.pinch_release_delay_ms * 0.001;
        const double cursor_drift = std::hypot(cursor.x - anchor_cursor_.x, cursor.y - anchor_cursor_.y);

        if (!modifier_held || idle_hold_sec_ >= release_delay_sec || cursor_drift > kReleaseMoveDistPx) {
            if (idle_hold_sec_ < kZeroVelocityBrakeSec && contacts_down_) {
                phase_ = Phase::BrakeBeforeUp;
                brake_for_ratchet_ = false;
                brake_elapsed_sec_ = idle_hold_sec_;
                return PinchFrame{TouchAction::Update, last_f0_, last_f1_};
            }
            phase_ = Phase::Idle;
            overflow_log_ratio_ = 0.0;
            if (contacts_down_) {
                contacts_down_ = false;
                return PinchFrame{TouchAction::Up, last_f0_, last_f1_};
            }
        }
    }

    return PinchFrame{};
}

PinchFrame PinchController::force_release() {
    phase_ = Phase::Idle;
    need_down_ = false;
    lift_sent_ = false;
    brake_for_ratchet_ = false;
    overflow_log_ratio_ = 0.0;
    idle_hold_sec_ = 0.0;
    brake_elapsed_sec_ = 0.0;
    if (contacts_down_) {
        contacts_down_ = false;
        return PinchFrame{TouchAction::Up, last_f0_, last_f1_};
    }
    return PinchFrame{};
}

} // namespace sz
