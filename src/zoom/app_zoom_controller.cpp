#include "zoom/app_zoom_controller.hpp"

#include <algorithm>
#include <cmath>

namespace sz {

namespace {

constexpr double kRemainderDecayMs = 350.0;
constexpr int kMaxStepsPerBurst = 3;

} // namespace

AppZoomController::AppZoomController(const AppConfig& config) : config_(config) {
    config_.sanitize();
}

void AppZoomController::set_config(const AppConfig& config) {
    config_ = config;
    config_.sanitize();
}

int AppZoomController::feed_wheel(double wheel_notches, double now_ms) {
    if (!std::isfinite(wheel_notches) || wheel_notches == 0.0) {
        return 0;
    }

    const double effective = config_.invert_wheel ? -wheel_notches : wheel_notches;

    // Discard stale fractional touchpad residue after brief idle pause
    if (has_input_ && (now_ms - last_input_ms_) > kRemainderDecayMs) {
        accumulator_ = 0.0;
    }

    // If user reversed direction cleanly, clear opposite-sign fractional residue
    if ((accumulator_ > 0.0 && effective < 0.0) || (accumulator_ < 0.0 && effective > 0.0)) {
        accumulator_ = 0.0;
    }

    accumulator_ += effective;
    last_input_ms_ = now_ms;
    has_input_ = true;

    const double abs_acc = std::abs(accumulator_);
    if (abs_acc < 0.999) {
        return 0;
    }

    // Respect minimum step interval so ultra-fast free-spin wheels don't flood Electron IPC
    if ((now_ms - last_emit_ms_) < config_.app_zoom_min_interval_ms) {
        // Clamp queued accumulator so it never runs away far past user intent
        accumulator_ = std::clamp(accumulator_, -3.0, 3.0);
        return 0;
    }

    int steps = static_cast<int>(std::trunc(accumulator_ + (accumulator_ > 0.0 ? 1e-4 : -1e-4)));
    steps = std::clamp(steps, -kMaxStepsPerBurst, kMaxStepsPerBurst);
    accumulator_ -= static_cast<double>(steps);
    last_emit_ms_ = now_ms;
    return steps;
}

} // namespace sz
