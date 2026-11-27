#include "zoom/zoom_controller.hpp"

#include <algorithm>
#include <cmath>

namespace sz {

namespace {

constexpr double kZoomConvergeEps = 1e-4;
constexpr double kZoomOneSnap = 1.0005;
constexpr double kPanConvergePx = 0.05;
constexpr double kMinDtSec = 0.0005;
constexpr double kMaxDtSec = 0.05;

PointD rect_center(const Rect& r) noexcept {
    return PointD{
        static_cast<double>(r.left) + static_cast<double>(r.width()) * 0.5,
        static_cast<double>(r.top) + static_cast<double>(r.height()) * 0.5,
    };
}

} // namespace

ZoomController::ZoomController(const AppConfig& config) : config_(config) {
    config_.sanitize();
}

void ZoomController::set_config(const AppConfig& config) {
    const FollowMode prev_mode = config_.follow_mode;
    config_ = config;
    config_.sanitize();

    const double max_log = std::log(config_.max_zoom);
    if (target_log_zoom_ > max_log) {
        target_log_zoom_ = max_log;
    }

    if (prev_mode != config_.follow_mode) {
        if (config_.follow_mode == FollowMode::EdgePush || config_.follow_mode == FollowMode::Fixed) {
            target_offset_ = current_offset_;
            edge_zoom_anchoring_ = false;
            edge_initialized_ = true;
        }
        settled_idle_sec_ = 0.0;
    }
}

double ZoomController::smooth_alpha(double dt_sec, double tau_ms) noexcept {
    if (tau_ms <= 0.5) {
        return 1.0;
    }
    return 1.0 - std::exp(-dt_sec / (tau_ms * 0.001));
}

void ZoomController::snap_focus_to_cursor(PointD cursor, const Rect& active_monitor) noexcept {
    focus_ = cursor;
    focus_initialized_ = true;
    debounced_cursor_ = cursor;
    cursor_locked_ = true;
    cursor_still_sec_ = 0.0;
    monitor_center_ = rect_center(active_monitor);
    monitor_center_initialized_ = true;
}

bool ZoomController::apply_wheel(double wheel_notches,
                                 PointD cursor,
                                 const Rect& /*virtual_screen*/,
                                 const Rect& active_monitor) {
    if (!std::isfinite(wheel_notches) || wheel_notches == 0.0) {
        return false;
    }

    const double effective_notches = config_.invert_wheel ? -wheel_notches : wheel_notches;
    const bool currently_idle = (current_log_zoom_ <= kZoomConvergeEps && target_log_zoom_ <= kZoomConvergeEps);

    if (currently_idle && effective_notches < 0.0) {
        // Already at 1.0x and scrolling out: ignore to avoid pointless wakeups.
        return false;
    }

    if (currently_idle) {
        snap_focus_to_cursor(cursor, active_monitor);
        current_offset_ = {0.0, 0.0};
        target_offset_ = {0.0, 0.0};
        anchor_cursor_ = cursor;
        anchor_visual_ = cursor;
        edge_zoom_anchoring_ = true;
        edge_initialized_ = true;
    } else if (config_.follow_mode == FollowMode::EdgePush || config_.follow_mode == FollowMode::Fixed) {
        // Re-capture visual screen coordinate of the cursor ONLY if the cursor intentionally moved
        // outside cursor_deadzone_px; prevents finger-on-wheel micro-tremor from jittering the anchor!
        const double z = std::exp(current_log_zoom_);
        const double move_dist = std::hypot(cursor.x - anchor_cursor_.x, cursor.y - anchor_cursor_.y);
        const bool keep_locked_anchor =
            edge_initialized_ && edge_zoom_anchoring_ &&
            (config_.cursor_deadzone_px > 0.0 && move_dist <= config_.cursor_deadzone_px);
        if (!keep_locked_anchor) {
            anchor_cursor_ = cursor;
            anchor_visual_.x = (cursor.x - current_offset_.x) * z;
            anchor_visual_.y = (cursor.y - current_offset_.y) * z;
            edge_zoom_anchoring_ = true;
        }
    }

    const double cur_target = std::exp(target_log_zoom_);
    double next_target = cur_target * std::pow(config_.zoom_step, effective_notches);

    if (effective_notches < 0.0 && next_target < config_.snap_to_one_threshold) {
        next_target = 1.0;
    }

    next_target = std::clamp(next_target, config_.min_zoom, config_.max_zoom);
    target_log_zoom_ = (next_target <= 1.0) ? 0.0 : std::log(next_target);

    last_cursor_ = cursor;
    has_cursor_ = true;
    settled_idle_sec_ = 0.0;
    return true;
}

bool ZoomController::request_reset() {
    if (current_log_zoom_ == 0.0 && target_log_zoom_ == 0.0) {
        return false;
    }
    target_log_zoom_ = 0.0;
    settled_idle_sec_ = 0.0;
    return true;
}

ZoomTransform ZoomController::step(double dt_sec,
                                   PointD cursor,
                                   const Rect& virtual_screen,
                                   const Rect& active_monitor) {
    dt_sec = std::clamp(dt_sec, kMinDtSec, kMaxDtSec);

    // 1. Frame-rate-independent exponential smoothing in log-zoom space
    const double az = smooth_alpha(dt_sec, config_.zoom_smooth_ms);
    current_log_zoom_ += (target_log_zoom_ - current_log_zoom_) * az;
    if (std::abs(target_log_zoom_ - current_log_zoom_) < kZoomConvergeEps) {
        current_log_zoom_ = target_log_zoom_;
    }

    double z = std::exp(current_log_zoom_);
    if (target_log_zoom_ == 0.0 && z < kZoomOneSnap) {
        current_log_zoom_ = 0.0;
        z = 1.0;
    }

    // 2. Exact valid offset range across the virtual screen [V_L, V_R] x [V_T, V_B]
    // Under MagSetFullscreenTransform: visual = (desktop - offset) * Z.
    // Keeping desktop edges covering the virtual display requires:
    //   V_L * (1 - 1/Z) <= offset_x <= V_R * (1 - 1/Z)
    const double factor = 1.0 - (1.0 / z);
    const double min_ox = static_cast<double>(virtual_screen.left) * factor;
    const double max_ox = static_cast<double>(virtual_screen.right) * factor;
    const double min_oy = static_cast<double>(virtual_screen.top) * factor;
    const double max_oy = static_cast<double>(virtual_screen.bottom) * factor;

    const double ap = smooth_alpha(dt_sec, config_.pan_smooth_ms);

    // Cursor micro-jitter deadzone hysteresis (absorbs 1-3px optical sensor noise while holding mouse still)
    if (!has_cursor_) {
        debounced_cursor_ = cursor;
        last_cursor_ = cursor;
        cursor_locked_ = true;
        cursor_still_sec_ = 0.0;
    }

    const double raw_step_dist = std::hypot(cursor.x - last_cursor_.x, cursor.y - last_cursor_.y);
    const double deadzone = config_.cursor_deadzone_px;
    PointD effective_cursor = cursor;

    if (deadzone > 0.0 && z > 1.0) {
        const double dist_from_anchor = std::hypot(cursor.x - debounced_cursor_.x, cursor.y - debounced_cursor_.y);
        if (cursor_locked_) {
            if (dist_from_anchor > deadzone) {
                cursor_locked_ = false;
                cursor_still_sec_ = 0.0;
                debounced_cursor_ = cursor;
            }
        } else {
            debounced_cursor_ = cursor;
            if (raw_step_dist < 0.75) {
                cursor_still_sec_ += dt_sec;
                if (cursor_still_sec_ >= 0.08) {
                    cursor_locked_ = true;
                }
            } else {
                cursor_still_sec_ = 0.0;
            }
        }
        effective_cursor = debounced_cursor_;
    } else {
        debounced_cursor_ = cursor;
        cursor_locked_ = false;
        cursor_still_sec_ = 0.0;
    }

    const bool cursor_moved = has_cursor_ &&
                              (deadzone > 0.0 && z > 1.0
                                   ? !cursor_locked_ && raw_step_dist > 0.25
                                   : raw_step_dist > 0.25);

    double ox = 0.0;
    double oy = 0.0;
    pan_converged_ = true;

    if (z <= 1.0) {
        ox = 0.0;
        oy = 0.0;
        current_offset_ = {0.0, 0.0};
        target_offset_ = {0.0, 0.0};
        focus_ = effective_cursor;
        focus_initialized_ = true;
        debounced_cursor_ = cursor;
        cursor_locked_ = true;
        cursor_still_sec_ = 0.0;
        monitor_center_ = rect_center(active_monitor);
        monitor_center_initialized_ = true;
        edge_zoom_anchoring_ = false;
        pan_converged_ = true;
    } else if (config_.follow_mode == FollowMode::Proportional) {
        if (!focus_initialized_) {
            snap_focus_to_cursor(effective_cursor, active_monitor);
        }

        focus_.x += (effective_cursor.x - focus_.x) * ap;
        focus_.y += (effective_cursor.y - focus_.y) * ap;
        if (std::abs(effective_cursor.x - focus_.x) < kPanConvergePx) focus_.x = effective_cursor.x;
        if (std::abs(effective_cursor.y - focus_.y) < kPanConvergePx) focus_.y = effective_cursor.y;

        pan_converged_ = (focus_.x == effective_cursor.x && focus_.y == effective_cursor.y);

        // Exact cursor-anchored proportional transform:
        // visual(focus) = (focus - focus*(1 - 1/Z)) * Z = focus (zero drift while zooming!)
        ox = std::clamp(focus_.x * factor, min_ox, max_ox);
        oy = std::clamp(focus_.y * factor, min_oy, max_oy);

        current_offset_ = {ox, oy};
        target_offset_ = {ox, oy};
        monitor_center_ = rect_center(active_monitor);
        monitor_center_initialized_ = true;
    } else if (config_.follow_mode == FollowMode::Centered) {
        if (!focus_initialized_) {
            snap_focus_to_cursor(effective_cursor, active_monitor);
        }

        focus_.x += (effective_cursor.x - focus_.x) * ap;
        focus_.y += (effective_cursor.y - focus_.y) * ap;
        if (std::abs(effective_cursor.x - focus_.x) < kPanConvergePx) focus_.x = effective_cursor.x;
        if (std::abs(effective_cursor.y - focus_.y) < kPanConvergePx) focus_.y = effective_cursor.y;

        const PointD mc = rect_center(active_monitor);
        if (!monitor_center_initialized_) {
            monitor_center_ = mc;
            monitor_center_initialized_ = true;
        }
        monitor_center_.x += (mc.x - monitor_center_.x) * ap;
        monitor_center_.y += (mc.y - monitor_center_.y) * ap;
        if (std::abs(mc.x - monitor_center_.x) < kPanConvergePx) monitor_center_.x = mc.x;
        if (std::abs(mc.y - monitor_center_.y) < kPanConvergePx) monitor_center_.y = mc.y;

        pan_converged_ = (focus_.x == effective_cursor.x && focus_.y == effective_cursor.y &&
                          monitor_center_.x == mc.x && monitor_center_.y == mc.y);

        // Place focus_ at visual center of active monitor: (focus - offset) * Z = monitor_center
        ox = std::clamp(focus_.x - monitor_center_.x / z, min_ox, max_ox);
        oy = std::clamp(focus_.y - monitor_center_.y / z, min_oy, max_oy);

        current_offset_ = {ox, oy};
        target_offset_ = {ox, oy};
    } else if (config_.follow_mode == FollowMode::Fixed) {
        // Fixed (no mouse following): zoom smoothly anchored at the wheel-start cursor point,
        // and keep viewport completely stationary when moving the mouse afterwards!
        if (!edge_initialized_) {
            current_offset_ = {std::clamp(anchor_cursor_.x * factor, min_ox, max_ox),
                               std::clamp(anchor_cursor_.y * factor, min_oy, max_oy)};
            target_offset_ = current_offset_;
            edge_initialized_ = true;
        }

        if (edge_zoom_anchoring_) {
            target_offset_.x = std::clamp(anchor_cursor_.x - anchor_visual_.x / z, min_ox, max_ox);
            target_offset_.y = std::clamp(anchor_cursor_.y - anchor_visual_.y / z, min_oy, max_oy);
            current_offset_ = target_offset_;
        } else {
            current_offset_.x = std::clamp(current_offset_.x, min_ox, max_ox);
            current_offset_.y = std::clamp(current_offset_.y, min_oy, max_oy);
            target_offset_ = current_offset_;
        }

        ox = current_offset_.x;
        oy = current_offset_.y;
        pan_converged_ = true;
        focus_ = cursor;
        focus_initialized_ = true;
    } else {
        // FollowMode::EdgePush
        if (!edge_initialized_) {
            current_offset_ = {std::clamp(effective_cursor.x * factor, min_ox, max_ox),
                               std::clamp(effective_cursor.y * factor, min_oy, max_oy)};
            target_offset_ = current_offset_;
            edge_initialized_ = true;
        }

        if (cursor_moved) {
            edge_zoom_anchoring_ = false;
        }

        if (edge_zoom_anchoring_) {
            target_offset_.x = std::clamp(effective_cursor.x - anchor_visual_.x / z, min_ox, max_ox);
            target_offset_.y = std::clamp(effective_cursor.y - anchor_visual_.y / z, min_oy, max_oy);
            current_offset_ = target_offset_;
            pan_converged_ = true;
        } else {
            // Keep target_offset_ within current valid zoom bounds first (handles zoom-out gracefully)
            target_offset_.x = std::clamp(target_offset_.x, min_ox, max_ox);
            target_offset_.y = std::clamp(target_offset_.y, min_oy, max_oy);

            const double vis_x = (effective_cursor.x - target_offset_.x) * z;
            const double vis_y = (effective_cursor.y - target_offset_.y) * z;

            const double mx = config_.edge_margin_ratio * static_cast<double>(active_monitor.width());
            const double my = config_.edge_margin_ratio * static_cast<double>(active_monitor.height());

            const double left_bound = static_cast<double>(active_monitor.left) + mx;
            const double right_bound = static_cast<double>(active_monitor.right) - mx;
            const double top_bound = static_cast<double>(active_monitor.top) + my;
            const double bottom_bound = static_cast<double>(active_monitor.bottom) - my;

            if (vis_x < left_bound) {
                target_offset_.x = effective_cursor.x - left_bound / z;
            } else if (vis_x > right_bound) {
                target_offset_.x = effective_cursor.x - right_bound / z;
            }

            if (vis_y < top_bound) {
                target_offset_.y = effective_cursor.y - top_bound / z;
            } else if (vis_y > bottom_bound) {
                target_offset_.y = effective_cursor.y - bottom_bound / z;
            }

            target_offset_.x = std::clamp(target_offset_.x, min_ox, max_ox);
            target_offset_.y = std::clamp(target_offset_.y, min_oy, max_oy);

            current_offset_.x += (target_offset_.x - current_offset_.x) * ap;
            current_offset_.y += (target_offset_.y - current_offset_.y) * ap;
            if (std::abs(target_offset_.x - current_offset_.x) < kPanConvergePx) {
                current_offset_.x = target_offset_.x;
            }
            if (std::abs(target_offset_.y - current_offset_.y) < kPanConvergePx) {
                current_offset_.y = target_offset_.y;
            }

            pan_converged_ = (current_offset_.x == target_offset_.x &&
                              current_offset_.y == target_offset_.y);
        }

        ox = current_offset_.x;
        oy = current_offset_.y;
        focus_ = effective_cursor;
        focus_initialized_ = true;
    }

    // 3. Convergence & idle sleep tracking
    const bool zoom_converged = (current_log_zoom_ == target_log_zoom_);
    const bool cursor_stationary =
        (config_.follow_mode == FollowMode::Fixed) ? true : (has_cursor_ && !cursor_moved);
    last_cursor_ = cursor;
    has_cursor_ = true;

    if (zoom_converged && pan_converged_ && cursor_stationary) {
        settled_idle_sec_ += dt_sec;
    } else {
        settled_idle_sec_ = 0.0;
    }

    if (z <= 1.0) {
        return ZoomTransform{1.0f, 0, 0, 0.0f, 0.0f, 1.0f, 0, 0};
    }

    const int rounded_ox = static_cast<int>(std::lround(ox));
    const int rounded_oy = static_cast<int>(std::lround(oy));

    // Least-squares sub-pixel quantization stabilizer for integer-offset Windows Magnification API:
    // Because MagSetFullscreenTransform(Z, int_x, int_y) truncates/rounds offsets to integers,
    // naive rounding causes +-0.5*Z screen-pixel sawtooth cursor jitter during smooth zoom sweeps.
    // Jointly choosing the best (floor/ceil) integer offset pair and micro-nudging mag_zoom within +-0.6%
    // cuts visual cursor jitter by 5x-10x while keeping DxgiGpuBackend's float (zoom, offset_xf, offset_yf) pure!
    double mag_z = z;
    int mag_ox = rounded_ox;
    int mag_oy = rounded_oy;

    if (z > 1.02) {
        const PointD anchor_pt =
            ((config_.follow_mode == FollowMode::Fixed || config_.follow_mode == FollowMode::EdgePush) &&
             edge_zoom_anchoring_)
                ? anchor_cursor_
                : focus_;
        const double target_vx = (anchor_pt.x - ox) * z;
        const double target_vy = (anchor_pt.y - oy) * z;

        const int ox_lo = static_cast<int>(std::floor(ox));
        const int ox_hi = static_cast<int>(std::ceil(ox));
        const int oy_lo = static_cast<int>(std::floor(oy));
        const int oy_hi = static_cast<int>(std::ceil(oy));

        const int min_ix = static_cast<int>(std::ceil(min_ox - 1e-6));
        const int max_ix = static_cast<int>(std::floor(max_ox + 1e-6));
        const int min_iy = static_cast<int>(std::ceil(min_oy - 1e-6));
        const int max_iy = static_cast<int>(std::floor(max_oy + 1e-6));

        const double z_min_nudge = std::max(1.0, z * 0.994);
        const double z_max_nudge = std::min(config_.max_zoom, z * 1.006);

        double best_err2 = 1e30;
        const int cand_x[2] = {std::clamp(ox_lo, min_ix, max_ix), std::clamp(ox_hi, min_ix, max_ix)};
        const int cand_y[2] = {std::clamp(oy_lo, min_iy, max_iy), std::clamp(oy_hi, min_iy, max_iy)};

        for (int ix : cand_x) {
            for (int iy : cand_y) {
                const double dx = anchor_pt.x - static_cast<double>(ix);
                const double dy = anchor_pt.y - static_cast<double>(iy);
                const double denom = dx * dx + dy * dy;
                double z_try = z;
                if (denom > 100.0) {
                    z_try = std::clamp((dx * target_vx + dy * target_vy) / denom, z_min_nudge, z_max_nudge);
                }
                const double ex = dx * z_try - target_vx;
                const double ey = dy * z_try - target_vy;
                const double err2 = ex * ex + ey * ey;
                if (err2 < best_err2) {
                    best_err2 = err2;
                    mag_ox = ix;
                    mag_oy = iy;
                    mag_z = z_try;
                }
            }
        }
    }

    return ZoomTransform{
        static_cast<float>(z),
        rounded_ox,
        rounded_oy,
        static_cast<float>(ox),
        static_cast<float>(oy),
        static_cast<float>(mag_z),
        mag_ox,
        mag_oy,
    };
}

double ZoomController::current_zoom() const noexcept {
    return std::exp(current_log_zoom_);
}

double ZoomController::target_zoom() const noexcept {
    return std::exp(target_log_zoom_);
}

bool ZoomController::is_zoomed() const noexcept {
    return current_log_zoom_ > 0.0 || target_log_zoom_ > 0.0;
}

bool ZoomController::is_animating() const noexcept {
    return current_log_zoom_ != target_log_zoom_ || !pan_converged_;
}

bool ZoomController::should_sleep() const noexcept {
    if (current_log_zoom_ == 0.0 && target_log_zoom_ == 0.0) {
        return true;
    }
    return !is_animating() && settled_idle_sec_ >= kIdleSleepDelaySec;
}

} // namespace sz
