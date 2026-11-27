#pragma once

#include "core/config.hpp"

namespace sz {

// Pure, deterministic wheel-to-discrete-step accumulator for native App Vector Zoom (Ctrl + = / -).
// Handles both standard detents (±120) and high-resolution / touchpad fractional deltas smoothly.
class AppZoomController {
public:
    explicit AppZoomController(const AppConfig& config = AppConfig{});

    void set_config(const AppConfig& config);

    // Feed fractional notches (raw_delta / 120.0) with monotonic timestamp in milliseconds.
    // Returns signed number of discrete zoom steps to emit right now (+N = zoom in, -N = zoom out, 0 = accumulate).
    int feed_wheel(double wheel_notches, double now_ms);

    void reset_accumulator() noexcept {
        accumulator_ = 0.0;
        last_input_ms_ = 0.0;
        has_input_ = false;
    }

    double remainder() const noexcept { return accumulator_; }

private:
    AppConfig config_;
    double accumulator_ = 0.0;
    double last_input_ms_ = 0.0;
    double last_emit_ms_ = -1e9;
    bool has_input_ = false;
};

} // namespace sz
