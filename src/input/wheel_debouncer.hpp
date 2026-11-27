#pragma once

#include "core/config.hpp"

namespace sz {

// Pure, deterministic mechanical mouse-wheel debouncer & reverse-glitch suppressor.
// - Preserves high-resolution / precision-touchpad fractional deltas (|raw_delta| < 120).
// - Filters mechanical switch double-bounce (same-direction >=120 within wheel_debounce_ms).
// - Filters encoder reverse-tick glitch (single opposite-direction tick within wheel_reverse_debounce_ms).
class WheelDebouncer {
public:
    explicit WheelDebouncer(const AppConfig& config = AppConfig{});

    void set_config(const AppConfig& config);

    // Filter a raw Win32 wheel delta (120 = 1 standard notch) at monotonic timestamp `now_ms`.
    // Returns 0 if suppressed as mechanical bounce/glitch, or the accepted delta otherwise.
    int filter(int raw_delta, double now_ms) noexcept;

    void reset() noexcept {
        has_last_ = false;
        last_dir_ = 0;
        last_accepted_ms_ = -1e9;
        pending_reverse_count_ = 0;
    }

private:
    AppConfig config_;
    bool has_last_ = false;
    int last_dir_ = 0;
    double last_accepted_ms_ = -1e9;
    int pending_reverse_count_ = 0;
};

} // namespace sz
