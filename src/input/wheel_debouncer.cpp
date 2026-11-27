#include "input/wheel_debouncer.hpp"

#include <cstdlib>

namespace sz {

namespace {
constexpr int kStandardDetent = 120;
} // namespace

WheelDebouncer::WheelDebouncer(const AppConfig& config) : config_(config) {
    config_.sanitize();
}

void WheelDebouncer::set_config(const AppConfig& config) {
    config_ = config;
    config_.sanitize();
}

int WheelDebouncer::filter(int raw_delta, double now_ms) noexcept {
    if (raw_delta == 0) {
        return 0;
    }

    const int dir = (raw_delta > 0) ? 1 : -1;
    const int abs_delta = std::abs(raw_delta);

    // High-resolution / precision touchpad fractional deltas (< 120) should pass smoothly
    // unless a spurious opposite-direction micro-glitch occurs immediately after a direction lock.
    if (abs_delta < kStandardDetent) {
        if (has_last_ && dir != last_dir_ && (now_ms - last_accepted_ms_) < config_.wheel_reverse_debounce_ms * 0.5) {
            ++pending_reverse_count_;
            if (pending_reverse_count_ < 2) {
                return 0;
            }
        }
        pending_reverse_count_ = 0;
        has_last_ = true;
        last_dir_ = dir;
        last_accepted_ms_ = now_ms;
        return raw_delta;
    }

    // Standard mechanical wheel detent (|raw_delta| >= 120)
    if (has_last_) {
        const double elapsed_ms = now_ms - last_accepted_ms_;

        if (dir == last_dir_) {
            pending_reverse_count_ = 0;
            // Suppress impossible sub-threshold switch bounce duplicates
            if (elapsed_ms >= 0.0 && elapsed_ms < config_.wheel_debounce_ms) {
                return 0;
            }
        } else {
            // Opposite direction within glitch window: suppress a single stray bounce tick,
            // allow immediate reversal if user intentionally fires a 2nd opposite tick or after window expires.
            if (elapsed_ms >= 0.0 && elapsed_ms < config_.wheel_reverse_debounce_ms) {
                ++pending_reverse_count_;
                if (pending_reverse_count_ < 2) {
                    return 0;
                }
            }
            pending_reverse_count_ = 0;
        }
    }

    has_last_ = true;
    last_dir_ = dir;
    last_accepted_ms_ = now_ms;
    return raw_delta;
}

} // namespace sz
