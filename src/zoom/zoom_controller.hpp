#pragma once

#include "core/config.hpp"
#include "core/types.hpp"

namespace sz {

// Pure, deterministic zoom & viewport kinematics engine (zero Win32 dependencies).
class ZoomController {
public:
    explicit ZoomController(const AppConfig& config = AppConfig{});

    void set_config(const AppConfig& config);
    const AppConfig& config() const noexcept { return config_; }

    // Apply fractional wheel notches (raw_wheel_delta / 120.0). Positive = zoom in (unless inverted).
    // Returns true if state changed and animation should run.
    bool apply_wheel(double wheel_notches, PointD cursor, const Rect& virtual_screen, const Rect& active_monitor);

    // Smoothly reset zoom back to 1.0x.
    bool request_reset();

    // Notify controller that cursor moved (wakes settled timer when zoomed).
    void notify_cursor_activity() noexcept { settled_idle_sec_ = 0.0; }

    // Advance kinematics by dt_sec and compute the next quantized fullscreen transform.
    ZoomTransform step(double dt_sec, PointD cursor, const Rect& virtual_screen, const Rect& active_monitor);

    double current_zoom() const noexcept;
    double target_zoom() const noexcept;
    bool is_zoomed() const noexcept;
    bool is_animating() const noexcept;

    // True when the render thread can safely sleep at 0% CPU until next input event.
    bool should_sleep() const noexcept;

private:
    static double smooth_alpha(double dt_sec, double tau_ms) noexcept;
    void snap_focus_to_cursor(PointD cursor, const Rect& active_monitor) noexcept;

    AppConfig config_;

    double current_log_zoom_ = 0.0;
    double target_log_zoom_ = 0.0;

    PointD focus_{0.0, 0.0};
    bool focus_initialized_ = false;

    PointD monitor_center_{0.0, 0.0};
    bool monitor_center_initialized_ = false;

    // EdgePush & Fixed anchor state
    PointD current_offset_{0.0, 0.0};
    PointD target_offset_{0.0, 0.0};
    PointD anchor_cursor_{0.0, 0.0};
    PointD anchor_visual_{0.0, 0.0};
    bool edge_zoom_anchoring_ = false;
    bool edge_initialized_ = false;

    PointD last_cursor_{0.0, 0.0};
    PointD debounced_cursor_{0.0, 0.0};
    bool has_cursor_ = false;
    bool cursor_locked_ = true;
    double cursor_still_sec_ = 0.0;
    bool pan_converged_ = true;
    double settled_idle_sec_ = 0.0;

    static constexpr double kIdleSleepDelaySec = 0.12;
};

} // namespace sz
