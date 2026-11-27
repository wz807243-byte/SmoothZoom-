#pragma once

#include "core/config.hpp"
#include "input/wheel_debouncer.hpp"
#include "zoom/dxgi_gpu_backend.hpp"
#include "zoom/magnification_backend.hpp"
#include "zoom/pinch_controller.hpp"
#include "zoom/touch_pinch_backend.hpp"
#include "zoom/zoom_controller.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace sz {

// Coordinates Lossless Virtual Touch-Pinch, DXGI + D3D11 GPU Sharpening, and Windows Magnification API
// on a single VSync-paced render thread with 0% CPU idle sleep.
class ZoomEngine {
public:
    using ZoomStateCallback = std::function<void(bool zoomed, float zoom_level)>;

    explicit ZoomEngine(
        std::unique_ptr<IZoomBackend> mag_backend = std::make_unique<MagnificationBackend>(),
        std::unique_ptr<IZoomBackend> dxgi_backend = std::make_unique<DxgiGpuBackend>(),
        std::unique_ptr<ITouchPinchBackend> touch_backend = std::make_unique<TouchPinchBackend>());
    ~ZoomEngine();

    ZoomEngine(const ZoomEngine&) = delete;
    ZoomEngine& operator=(const ZoomEngine&) = delete;

    bool start(const AppConfig& initial_config, ZoomStateCallback state_cb = {});
    void stop();

    // Hot-path lock-free notifications (safe to call directly from WH_MOUSE_LL hook)
    void on_wheel_delta(int raw_wheel_delta) noexcept;
    void on_cursor_moved() noexcept;

    // Control actions (safe from UI thread)
    void request_reset() noexcept;
    void request_zoom_step(int notch_steps) noexcept;
    void update_config(const AppConfig& config);
    void notify_display_changed() noexcept;
    void set_paused(bool paused) noexcept;

    bool is_paused() const noexcept { return paused_.load(std::memory_order_relaxed); }
    bool is_zoomed() const noexcept { return active_hint_.load(std::memory_order_relaxed); }
    bool is_touch_pinch_available() const noexcept {
        return touch_pinch_available_.load(std::memory_order_relaxed);
    }
    bool is_dxgi_gpu_active() const noexcept {
        return dxgi_gpu_active_.load(std::memory_order_relaxed);
    }
    bool is_dxgi_gpu_available() const noexcept {
        return dxgi_gpu_available_.load(std::memory_order_relaxed);
    }
    float current_zoom() const noexcept { return current_zoom_.load(std::memory_order_relaxed); }

    // Last non-desktop application process name interacted with (for one-click tray learning)
    std::string last_target_process() const;

private:
    void render_loop(AppConfig initial_config, void* init_promise_ptr);
    void wake_render_thread() noexcept;

    std::unique_ptr<IZoomBackend> backend_;
    std::unique_ptr<IZoomBackend> dxgi_backend_;
    std::unique_ptr<ITouchPinchBackend> touch_backend_;
    ZoomStateCallback state_cb_;

    std::thread render_thread_;
    void* wake_event_ = nullptr; // HANDLE

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> active_hint_{false};
    std::atomic<bool> sleeping_{true};
    std::atomic<bool> touch_pinch_available_{false};
    std::atomic<bool> dxgi_gpu_active_{false};
    std::atomic<bool> dxgi_gpu_available_{false};
    std::atomic<float> current_zoom_{1.0f};

    // Lock-free pending input signals from hook/UI threads
    std::atomic<int> pending_wheel_delta_{0};
    std::atomic<int> pending_hotkey_steps_{0};
    std::atomic<bool> pending_reset_{false};
    std::atomic<bool> pending_cursor_move_{false};
    std::atomic<bool> pending_display_change_{false};

    // Arrival-time mechanical wheel debouncer (called only on hook thread, configured atomically)
    WheelDebouncer wheel_debouncer_{};
    std::atomic<double> wheel_debounce_ms_{18.0};
    std::atomic<double> wheel_reverse_debounce_ms_{65.0};
    double qpc_to_ms_ = 0.0;

    // Cold-path config synchronization
    std::mutex config_mutex_;
    AppConfig pending_config_{};
    std::atomic<bool> config_dirty_{false};

    mutable std::mutex target_mutex_;
    std::string last_target_process_;
};

} // namespace sz
