#include "zoom/zoom_engine.hpp"

#include "core/logger.hpp"
#include "input/input_hook.hpp"
#include "zoom/app_zoom_backend.hpp"
#include "zoom/app_zoom_controller.hpp"
#include "zoom/display_info.hpp"
#include "zoom/window_target.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <dwmapi.h>
#include <windows.h>

#include <cmath>
#include <future>

namespace sz {

ZoomEngine::ZoomEngine(std::unique_ptr<IZoomBackend> mag_backend,
                       std::unique_ptr<IZoomBackend> dxgi_backend,
                       std::unique_ptr<ITouchPinchBackend> touch_backend)
    : backend_(std::move(mag_backend)),
      dxgi_backend_(std::move(dxgi_backend)),
      touch_backend_(std::move(touch_backend)) {}

ZoomEngine::~ZoomEngine() {
    stop();
}

bool ZoomEngine::start(const AppConfig& initial_config, ZoomStateCallback state_cb) {
    if (running_.load(std::memory_order_acquire)) {
        return true;
    }

    state_cb_ = std::move(state_cb);
    stop_requested_.store(false, std::memory_order_release);

    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    qpc_to_ms_ = (freq.QuadPart > 0) ? (1000.0 / static_cast<double>(freq.QuadPart)) : 1.0;

    AppConfig sanitized = initial_config;
    sanitized.sanitize();
    wheel_debounce_ms_.store(sanitized.wheel_debounce_ms, std::memory_order_relaxed);
    wheel_reverse_debounce_ms_.store(sanitized.wheel_reverse_debounce_ms, std::memory_order_relaxed);
    wheel_debouncer_.set_config(sanitized);
    wheel_debouncer_.reset();

    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ev) {
        SZ_LOG_ERROR("Engine", "CreateEventW failed (Win32 error {})", GetLastError());
        return false;
    }
    wake_event_ = ev;

    std::promise<bool> init_promise;
    std::future<bool> init_future = init_promise.get_future();

    running_.store(true, std::memory_order_release);
    render_thread_ = std::thread(&ZoomEngine::render_loop, this, initial_config, &init_promise);

    const bool ok = init_future.get();
    if (!ok) {
        stop();
        return false;
    }

    SZ_LOG_INFO("Engine",
                "ZoomEngine started (mode={}, global_backend={}, dxgi_active={}, mag='{}', touch='{}', touch_available={})",
                to_string(initial_config.zoom_mode),
                to_string(initial_config.global_backend),
                dxgi_gpu_active_.load(std::memory_order_relaxed),
                backend_ ? backend_->name() : "none",
                touch_backend_ ? touch_backend_->name() : "none",
                touch_pinch_available_.load(std::memory_order_relaxed));
    return true;
}

void ZoomEngine::stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        if (wake_event_) {
            CloseHandle(static_cast<HANDLE>(wake_event_));
            wake_event_ = nullptr;
        }
        return;
    }

    stop_requested_.store(true, std::memory_order_release);
    wake_render_thread();

    if (render_thread_.joinable()) {
        render_thread_.join();
    }

    if (wake_event_) {
        CloseHandle(static_cast<HANDLE>(wake_event_));
        wake_event_ = nullptr;
    }

    active_hint_.store(false, std::memory_order_relaxed);
    current_zoom_.store(1.0f, std::memory_order_relaxed);
    SZ_LOG_INFO("Engine", "ZoomEngine stopped");
}

void ZoomEngine::wake_render_thread() noexcept {
    if (wake_event_) {
        SetEvent(static_cast<HANDLE>(wake_event_));
    }
}

void ZoomEngine::on_wheel_delta(int raw_wheel_delta) noexcept {
    if (raw_wheel_delta == 0 || paused_.load(std::memory_order_relaxed)) {
        return;
    }

    // Debounce at exact hardware arrival time BEFORE any frame batching can merge bounce ticks
    AppConfig debounce_cfg;
    debounce_cfg.wheel_debounce_ms = wheel_debounce_ms_.load(std::memory_order_relaxed);
    debounce_cfg.wheel_reverse_debounce_ms = wheel_reverse_debounce_ms_.load(std::memory_order_relaxed);
    wheel_debouncer_.set_config(debounce_cfg);

    LARGE_INTEGER now_qpc{};
    QueryPerformanceCounter(&now_qpc);
    const double now_ms = static_cast<double>(now_qpc.QuadPart) * qpc_to_ms_;

    const int filtered = wheel_debouncer_.filter(raw_wheel_delta, now_ms);
    if (filtered == 0) {
        return;
    }

    pending_wheel_delta_.fetch_add(filtered, std::memory_order_acq_rel);
    wake_render_thread();
}

void ZoomEngine::on_cursor_moved() noexcept {
    if (!active_hint_.load(std::memory_order_relaxed)) {
        return;
    }
    pending_cursor_move_.store(true, std::memory_order_release);
    if (sleeping_.load(std::memory_order_acquire)) {
        wake_render_thread();
    }
}

void ZoomEngine::request_reset() noexcept {
    pending_reset_.store(true, std::memory_order_release);
    wake_render_thread();
}

void ZoomEngine::request_zoom_step(int notch_steps) noexcept {
    if (notch_steps == 0 || paused_.load(std::memory_order_relaxed)) {
        return;
    }
    pending_hotkey_steps_.fetch_add(notch_steps, std::memory_order_acq_rel);
    wake_render_thread();
}

void ZoomEngine::update_config(const AppConfig& config) {
    AppConfig sanitized = config;
    sanitized.sanitize();
    wheel_debounce_ms_.store(sanitized.wheel_debounce_ms, std::memory_order_relaxed);
    wheel_reverse_debounce_ms_.store(sanitized.wheel_reverse_debounce_ms, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        pending_config_ = std::move(sanitized);
    }
    config_dirty_.store(true, std::memory_order_release);
    wake_render_thread();
}

void ZoomEngine::notify_display_changed() noexcept {
    pending_display_change_.store(true, std::memory_order_release);
    wake_render_thread();
}

void ZoomEngine::set_paused(bool paused) noexcept {
    const bool prev = paused_.exchange(paused, std::memory_order_acq_rel);
    if (prev == paused) {
        return;
    }
    SZ_LOG_INFO("Engine", "Zoom engine {}", paused ? "PAUSED" : "RESUMED");
    if (paused) {
        request_reset();
    }
}

std::string ZoomEngine::last_target_process() const {
    std::lock_guard<std::mutex> lock(target_mutex_);
    return last_target_process_;
}

void ZoomEngine::render_loop(AppConfig initial_config, void* init_promise_ptr) {
    auto* init_promise = static_cast<std::promise<bool>*>(init_promise_ptr);

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    const bool mag_ok = backend_ ? backend_->initialize(initial_config.bitmap_smoothing) : false;
    bool dxgi_tried = false;
    bool dxgi_ok = false;

    auto ensure_dxgi_initialized = [&](const AppConfig& cfg) -> bool {
        if (!dxgi_backend_) return false;
        if (dxgi_tried) return dxgi_ok;
        dxgi_tried = true;
        dxgi_backend_->set_sharpen_strength(static_cast<float>(cfg.gpu_sharpen_strength));
        dxgi_ok = dxgi_backend_->initialize(cfg.bitmap_smoothing);
        dxgi_gpu_available_.store(dxgi_ok, std::memory_order_relaxed);
        if (!dxgi_ok) {
            SZ_LOG_WARN("Engine",
                        "DXGI + D3D11 GPU backend unavailable; seamlessly falling back to Magnification API");
        }
        return dxgi_ok;
    };

    if (initial_config.global_backend == GlobalZoomBackend::DxgiGpu) {
        ensure_dxgi_initialized(initial_config);
    }

    IZoomBackend* active_global = nullptr;
    if (initial_config.global_backend == GlobalZoomBackend::DxgiGpu && dxgi_ok) {
        active_global = dxgi_backend_.get();
    } else if (mag_ok) {
        active_global = backend_.get();
    } else if (dxgi_ok) {
        active_global = dxgi_backend_.get();
    }
    dxgi_gpu_active_.store(active_global != nullptr && active_global == dxgi_backend_.get(),
                           std::memory_order_relaxed);

    const bool touch_ok = touch_backend_ ? touch_backend_->initialize() : false;
    touch_pinch_available_.store(touch_ok, std::memory_order_relaxed);

    if (!active_global && !touch_ok) {
        init_promise->set_value(false);
        return;
    }
    init_promise->set_value(true);

    AppConfig active_cfg = initial_config;
    active_cfg.sanitize();

    ZoomController mag_controller(active_cfg);
    PinchController pinch_controller(active_cfg);
    AppZoomController app_zoom_controller(active_cfg);

    ZoomTransform last_applied{1.0f, 0, 0};
    bool last_bitmap_smoothing = active_cfg.bitmap_smoothing;
    bool was_zoomed = false;
    float last_reported_zoom = 1.0f;

    LARGE_INTEGER qpc_freq{};
    QueryPerformanceFrequency(&qpc_freq);
    const double inv_qpc_freq =
        (qpc_freq.QuadPart > 0) ? (1.0 / static_cast<double>(qpc_freq.QuadPart)) : (1.0 / 1000.0);

    auto monotonic_ms = [&]() noexcept -> double {
        LARGE_INTEGER t{};
        QueryPerformanceCounter(&t);
        return static_cast<double>(t.QuadPart) * inv_qpc_freq * 1000.0;
    };

    LARGE_INTEGER last_tick{};
    QueryPerformanceCounter(&last_tick);
    bool just_woke_up = true;

    // Anti-drift state for synthetic PT_TOUCH:
    // Windows promotes primary touch contact (finger0, top-left of anchor) into GetCursorPos().
    // We anchor strictly to the true hardware mouse cursor and restore SetCursorPos() after fingers lift!
    PointD saved_pinch_cursor_{0.0, 0.0};
    Rect saved_pinch_bounds_{0, 0, 0, 0};
    std::uint64_t pinch_hw_seq_ = 0;

    bool pending_cursor_restore_ = false;
    PointD cursor_restore_pos_{0.0, 0.0};
    std::uint64_t cursor_restore_hw_seq_ = 0;
    double cursor_restore_after_ms_ = 0.0;

    auto schedule_cursor_restore = [&](double now_ms) {
        const auto hw = InputHook::hardware_cursor();
        pending_cursor_restore_ = true;
        cursor_restore_pos_ = (hw.valid && hw.move_seq != pinch_hw_seq_) ? hw.pos : saved_pinch_cursor_;
        cursor_restore_hw_seq_ = hw.move_seq;
        cursor_restore_after_ms_ = now_ms + 35.0;
    };

    auto resolve_real_cursor = [&](const DisplaySnapshot& disp) -> PointD {
        if (pinch_controller.is_active() || pending_cursor_restore_) {
            const auto hw = InputHook::hardware_cursor();
            const std::uint64_t ref_seq = pinch_controller.is_active() ? pinch_hw_seq_ : cursor_restore_hw_seq_;
            const PointD& ref_pos = pinch_controller.is_active() ? saved_pinch_cursor_ : cursor_restore_pos_;
            if (hw.valid && hw.move_seq != ref_seq) {
                return hw.pos;
            }
            return ref_pos;
        }
        return disp.cursor;
    };

    auto release_pinch_safely = [&]() {
        const PinchFrame up_frame = pinch_controller.force_release();
        if (up_frame.action != TouchAction::None && touch_backend_ && touch_backend_->is_available()) {
            touch_backend_->inject(up_frame);
            schedule_cursor_restore(monotonic_ms());
        }
    };

    auto record_last_target = [&](const WindowTargetInfo& tgt) {
        if (!tgt.valid || WindowTargetMatcher::is_desktop_shell(tgt)) {
            return;
        }
        const std::string& chosen = !tgt.process_name.empty() ? tgt.process_name : tgt.root_process_name;
        if (chosen.empty() || chosen == "smoothzoom.exe" || chosen == "explorer.exe") {
            return;
        }
        std::lock_guard<std::mutex> lock(target_mutex_);
        last_target_process_ = chosen;
    };

    auto decide_route = [&](const DisplaySnapshot& disp, Rect& out_pinch_bounds, WindowTargetInfo& out_tgt) -> HybridRouteKind {
        out_tgt = WindowTargetMatcher::query_at_point(disp.cursor);
        record_last_target(out_tgt);

        if (active_cfg.zoom_mode == ZoomMode::GlobalMagnifier) {
            return HybridRouteKind::GlobalMagnifier;
        }

        const bool touch_avail = (touch_backend_ && touch_backend_->is_available());
        const bool pinch_fits = out_tgt.valid && PinchController::can_fit_in_bounds(out_tgt.client_bounds);

        if (active_cfg.zoom_mode == ZoomMode::LosslessPinch) {
            if (touch_avail) {
                out_pinch_bounds = pinch_fits ? out_tgt.client_bounds : disp.active_monitor;
                return HybridRouteKind::LosslessPinch;
            }
            return HybridRouteKind::GlobalMagnifier;
        }

        const HybridRouteKind kind =
            WindowTargetMatcher::resolve_hybrid_route(out_tgt, active_cfg, touch_avail, pinch_fits);

        switch (kind) {
            case HybridRouteKind::LosslessPinch:
                out_pinch_bounds = out_tgt.client_bounds;
                SZ_LOG_INFO("Engine",
                            "Hybrid route -> Lossless Pinch (proc='{}', class='{}', viewport={}x{})",
                            out_tgt.process_name,
                            out_tgt.class_name,
                            out_pinch_bounds.width(),
                            out_pinch_bounds.height());
                break;
            case HybridRouteKind::AppKeyZoom:
                SZ_LOG_INFO("Engine",
                            "Hybrid route -> App Vector Zoom Ctrl+=/− (proc='{}', class='{}')",
                            out_tgt.process_name,
                            out_tgt.class_name);
                break;
            case HybridRouteKind::AppCtrlWheel:
                SZ_LOG_INFO("Engine",
                            "Hybrid route -> App Ctrl+Wheel Zoom (proc='{}', class='{}')",
                            out_tgt.process_name,
                            out_tgt.class_name);
                break;
            case HybridRouteKind::GlobalMagnifier:
                SZ_LOG_INFO("Engine",
                            "Hybrid route -> Global Magnification (proc='{}', class='{}')",
                            out_tgt.process_name,
                            out_tgt.class_name);
                break;
        }
        return kind;
    };

    auto has_pending_work = [&]() noexcept -> bool {
        return stop_requested_.load(std::memory_order_acquire) ||
               config_dirty_.load(std::memory_order_acquire) ||
               pending_display_change_.load(std::memory_order_acquire) ||
               pending_wheel_delta_.load(std::memory_order_acquire) != 0 ||
               pending_hotkey_steps_.load(std::memory_order_acquire) != 0 ||
               pending_reset_.load(std::memory_order_acquire) ||
               (mag_controller.is_zoomed() && pending_cursor_move_.load(std::memory_order_acquire));
    };

    while (!stop_requested_.load(std::memory_order_acquire)) {
        if (dxgi_ok && dxgi_backend_) {
            dxgi_backend_->pump_messages();
        }

        if (pending_display_change_.exchange(false, std::memory_order_acq_rel) && dxgi_ok && dxgi_backend_) {
            dxgi_backend_->on_display_changed();
        }

        // 1. Apply any pending configuration updates
        if (config_dirty_.exchange(false, std::memory_order_acq_rel)) {
            AppConfig next_cfg;
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                next_cfg = pending_config_;
            }
            const ZoomMode prev_mode = active_cfg.zoom_mode;
            const GlobalZoomBackend prev_gbackend = active_cfg.global_backend;
            const double prev_sharpen = active_cfg.gpu_sharpen_strength;
            active_cfg = next_cfg;
            mag_controller.set_config(active_cfg);
            pinch_controller.set_config(active_cfg);
            app_zoom_controller.set_config(active_cfg);

            if (active_cfg.bitmap_smoothing != last_bitmap_smoothing && mag_ok) {
                backend_->set_bitmap_smoothing(active_cfg.bitmap_smoothing);
                last_bitmap_smoothing = active_cfg.bitmap_smoothing;
            }

            if (std::abs(active_cfg.gpu_sharpen_strength - prev_sharpen) > 1e-4 && dxgi_backend_) {
                dxgi_backend_->set_sharpen_strength(static_cast<float>(active_cfg.gpu_sharpen_strength));
                if (mag_controller.is_zoomed()) {
                    mag_controller.notify_cursor_activity();
                }
            }

            if (prev_gbackend != active_cfg.global_backend ||
                (active_cfg.global_backend == GlobalZoomBackend::DxgiGpu && !dxgi_ok)) {
                IZoomBackend* next_global = active_global;
                if (active_cfg.global_backend == GlobalZoomBackend::DxgiGpu) {
                    if (!dxgi_ok) {
                        dxgi_tried = false; // Allow retry when user explicitly re-selects DXGI GPU backend
                    }
                    if (ensure_dxgi_initialized(active_cfg)) {
                        next_global = dxgi_backend_.get();
                    } else if (mag_ok) {
                        next_global = backend_.get();
                    }
                } else if (mag_ok) {
                    next_global = backend_.get();
                }

                if (next_global != active_global) {
                    if (active_global) {
                        active_global->apply_transform(ZoomTransform{1.0f, 0, 0, 0.0f, 0.0f});
                    }
                    active_global = next_global;
                    dxgi_gpu_active_.store(active_global != nullptr && active_global == dxgi_backend_.get(),
                                           std::memory_order_relaxed);
                    // Force immediate re-apply if currently zoomed
                    last_applied = ZoomTransform{0.0f, 0, 0, 0.0f, 0.0f};
                    if (mag_controller.is_zoomed()) {
                        mag_controller.notify_cursor_activity();
                    }
                    SZ_LOG_INFO("Engine",
                                "Switched active global backend -> '{}'",
                                active_global ? active_global->name() : "none");
                }

                // When user disables DXGI GPU backend, tear down D3D11/DXGI/DirectComposition completely
                // to release 100% of GPU textures, swapchains, and overlay windows immediately.
                if (active_cfg.global_backend == GlobalZoomBackend::Magnification && dxgi_ok && dxgi_backend_) {
                    dxgi_backend_->shutdown();
                    dxgi_ok = false;
                    dxgi_tried = false;
                    dxgi_gpu_available_.store(false, std::memory_order_relaxed);
                    SZ_LOG_INFO("Engine", "DXGI + D3D11 GPU backend closed and GPU resources released");
                }
            }

            if (prev_mode != active_cfg.zoom_mode) {
                release_pinch_safely();
                if (active_cfg.zoom_mode == ZoomMode::LosslessPinch && mag_controller.is_zoomed()) {
                    mag_controller.request_reset();
                }
            }

            SZ_LOG_INFO("Engine",
                        "Applied config: zoom_mode={}, global_backend={}, cas={:.2f}, follow={}, trigger={}",
                        to_string(active_cfg.zoom_mode),
                        to_string(active_cfg.global_backend),
                        active_cfg.gpu_sharpen_strength,
                        to_string(active_cfg.follow_mode),
                        format_trigger_config(active_cfg.trigger));
        }

        // 2. Drain lock-free input events
        const int raw_wheel = pending_wheel_delta_.exchange(0, std::memory_order_acq_rel);
        const int hotkey_steps = pending_hotkey_steps_.exchange(0, std::memory_order_acq_rel);
        const bool reset_req = pending_reset_.exchange(false, std::memory_order_acq_rel);
        const bool cursor_moved = pending_cursor_move_.exchange(false, std::memory_order_acq_rel);

        const bool has_discrete_input = (raw_wheel != 0 || hotkey_steps != 0 || reset_req);

        DisplaySnapshot disp{};
        if (has_discrete_input || mag_controller.is_zoomed() || pinch_controller.is_active() ||
            pending_cursor_restore_ || cursor_moved) {
            disp = DisplayInfo::query();
            disp.cursor = resolve_real_cursor(disp);
        }

        // Complete pending post-pinch cursor restore once Windows finishes touch-up promotion
        if (pending_cursor_restore_) {
            const auto hw = InputHook::hardware_cursor();
            if (hw.valid && hw.move_seq != cursor_restore_hw_seq_) {
                pending_cursor_restore_ = false; // User physically moved mouse; do not override
                InputHook::set_touch_guard(false);
            } else if (!pinch_controller.is_active() && monotonic_ms() >= cursor_restore_after_ms_) {
                SetCursorPos(static_cast<int>(std::lround(cursor_restore_pos_.x)),
                             static_cast<int>(std::lround(cursor_restore_pos_.y)));
                pending_cursor_restore_ = false;
                InputHook::set_touch_guard(false);
                SZ_LOG_DEBUG("Engine",
                             "Restored cursor to ({:.0f}, {:.0f}) after lossless pinch",
                             cursor_restore_pos_.x,
                             cursor_restore_pos_.y);
            }
        }

        if (cursor_moved && mag_controller.is_zoomed()) {
            mag_controller.notify_cursor_activity();
        }

        if (reset_req) {
            if (paused_.load(std::memory_order_relaxed)) {
                release_pinch_safely();
            }
            if (mag_controller.is_zoomed()) {
                if (mag_controller.request_reset()) {
                    SZ_LOG_INFO("Engine", "Smooth magnification reset requested");
                }
            } else if (!paused_.load(std::memory_order_relaxed)) {
                Rect bounds{};
                WindowTargetInfo tgt{};
                const HybridRouteKind route = pinch_controller.is_active()
                                                  ? HybridRouteKind::LosslessPinch
                                                  : decide_route(disp, bounds, tgt);
                if (route == HybridRouteKind::LosslessPinch) {
                    if (!bounds.is_valid()) {
                        tgt = WindowTargetMatcher::query_at_point(disp.cursor);
                        bounds = (tgt.valid && PinchController::can_fit_in_bounds(tgt.client_bounds))
                                     ? tgt.client_bounds
                                     : disp.active_monitor;
                    }
                    if (pinch_controller.request_pinch_out_reset(disp.cursor, bounds)) {
                        saved_pinch_cursor_ = disp.cursor;
                        saved_pinch_bounds_ = bounds;
                        pinch_hw_seq_ = InputHook::hardware_cursor().move_seq;
                        pending_cursor_restore_ = false;
                        SZ_LOG_INFO("Engine", "Lossless pinch-out reset requested");
                    }
                } else if (route == HybridRouteKind::AppKeyZoom || route == HybridRouteKind::AppCtrlWheel) {
                    app_zoom_controller.reset_accumulator();
                    AppZoomBackend::dispatch(AppZoomAction::Reset, 1, disp.cursor, tgt.process_name);
                }
            }
        }

        auto handle_zoom_notches = [&](double notches, const char* source_label) {
            // Conflict-free engine arbitration:
            // 1) If Global Magnification is currently zoomed (>1.0x), keep routing to it until 1.0x.
            // 2) Else if Lossless Pinch gesture is currently active, keep routing to it seamlessly.
            // 3) Else route via unified 6-step HybridAuto resolver.
            if (mag_controller.is_zoomed()) {
                if (mag_controller.apply_wheel(notches, disp.cursor, disp.virtual_screen, disp.active_monitor)) {
                    SZ_LOG_DEBUG("Engine",
                                 "{} ({:.2f} notches) -> Mag target {:.2f}x",
                                 source_label,
                                 notches,
                                 mag_controller.target_zoom());
                }
                return;
            }

            if (pinch_controller.is_active()) {
                // Keep stroke anchored to real hardware mouse (NEVER Windows' touch-promoted finger0!)
                const auto hw = InputHook::hardware_cursor();
                if (hw.valid && hw.move_seq != pinch_hw_seq_) {
                    saved_pinch_cursor_ = hw.pos;
                    pinch_hw_seq_ = hw.move_seq;
                    const WindowTargetInfo tgt = WindowTargetMatcher::query_at_point(saved_pinch_cursor_);
                    if (tgt.valid && PinchController::can_fit_in_bounds(tgt.client_bounds)) {
                        saved_pinch_bounds_ = tgt.client_bounds;
                    }
                }
                pinch_controller.apply_wheel(notches, saved_pinch_cursor_, saved_pinch_bounds_);
                return;
            }

            Rect pinch_bounds{};
            WindowTargetInfo tgt{};
            const HybridRouteKind route = decide_route(disp, pinch_bounds, tgt);

            if (route == HybridRouteKind::LosslessPinch) {
                saved_pinch_cursor_ = disp.cursor;
                saved_pinch_bounds_ = pinch_bounds;
                pinch_hw_seq_ = InputHook::hardware_cursor().move_seq;
                pending_cursor_restore_ = false;
                if (pinch_controller.apply_wheel(notches, saved_pinch_cursor_, saved_pinch_bounds_)) {
                    return;
                }
            } else if (route == HybridRouteKind::AppCtrlWheel) {
                // Route Ctrl+Wheel through AppZoomController debounce/rate-limiter to prevent rapid bursts
                const int steps = app_zoom_controller.feed_wheel(notches, monotonic_ms());
                if (steps == 0) {
                    return;
                }
                const int effective_delta = steps * 120;
                if (AppZoomBackend::dispatch_ctrl_wheel(effective_delta, disp.cursor, tgt.process_name)) {
                    return;
                }
            } else if (route == HybridRouteKind::AppKeyZoom) {
                const int steps = app_zoom_controller.feed_wheel(notches, monotonic_ms());
                if (steps == 0) {
                    return;
                }
                const AppZoomAction act = (steps > 0) ? AppZoomAction::ZoomIn : AppZoomAction::ZoomOut;
                if (AppZoomBackend::dispatch(act, std::abs(steps), disp.cursor, tgt.process_name)) {
                    return;
                }
                // Target couldn't accept focus -> gracefully fall through to Global Magnification
            }

            if (active_global && active_cfg.zoom_mode != ZoomMode::LosslessPinch) {
                if (mag_controller.apply_wheel(notches, disp.cursor, disp.virtual_screen, disp.active_monitor)) {
                    SZ_LOG_DEBUG("Engine",
                                 "{} ({:.2f} notches) -> Global target {:.2f}x",
                                 source_label,
                                 notches,
                                 mag_controller.target_zoom());
                }
            }
        };

        if (raw_wheel != 0) {
            handle_zoom_notches(static_cast<double>(raw_wheel) / 120.0, "Wheel");
        }
        if (hotkey_steps != 0) {
            handle_zoom_notches(static_cast<double>(hotkey_steps), "Hotkey");
        }

        // DXGI GPU backend must keep refreshing live desktop updates (e.g. streaming text/video)
        // while zoomed (>1.0x), even after zoom animation settles; when back at 1.0x it sleeps at 0% CPU/GPU!
        const bool continuous_refresh =
            (active_global && active_global->needs_continuous_present() && mag_controller.is_zoomed());

        // 3. Zero-CPU sleep when idle/settled and no post-pinch cursor restore is pending
        if (!continuous_refresh && mag_controller.should_sleep() && pinch_controller.should_sleep() &&
            !pending_cursor_restore_ && !has_pending_work()) {
            if (active_global && !mag_controller.is_zoomed() &&
                !last_applied.nearly_equals(ZoomTransform{1.0f, 0, 0, 0.0f, 0.0f}, 1e-6f)) {
                ZoomTransform identity{1.0f, 0, 0, 0.0f, 0.0f};
                if (active_global->apply_transform(identity)) {
                    last_applied = identity;
                }
            }

            const bool now_zoomed = mag_controller.is_zoomed();
            active_hint_.store(now_zoomed, std::memory_order_relaxed);
            const float cur_z = static_cast<float>(mag_controller.current_zoom());
            current_zoom_.store(cur_z, std::memory_order_relaxed);

            if (now_zoomed != was_zoomed) {
                was_zoomed = now_zoomed;
                last_reported_zoom = cur_z;
                if (now_zoomed) {
                    SZ_LOG_INFO("Engine", "Global zoom active ({:.2f}x)", cur_z);
                } else {
                    SZ_LOG_INFO("Engine", "Global zoom returned to 1.00x (idle)");
                }
                if (state_cb_) {
                    state_cb_(now_zoomed, cur_z);
                }
            }

            sleeping_.store(true, std::memory_order_release);
            if (has_pending_work()) {
                sleeping_.store(false, std::memory_order_release);
                continue;
            }

            HANDLE ev = static_cast<HANDLE>(wake_event_);
            for (;;) {
                const DWORD wait_rc = MsgWaitForMultipleObjects(1, &ev, FALSE, INFINITE, QS_ALLINPUT);
                if (wait_rc == WAIT_OBJECT_0 + 1) {
                    if (dxgi_ok && dxgi_backend_) {
                        dxgi_backend_->pump_messages();
                    }
                    if (has_pending_work()) {
                        break;
                    }
                    continue;
                }
                break;
            }
            sleeping_.store(false, std::memory_order_release);
            just_woke_up = true;
            continue;
        }

        active_hint_.store(true, std::memory_order_relaxed);

        // 4. Pace frame strictly to DWM VSync
        if (!just_woke_up) {
            const HRESULT hr = DwmFlush();
            if (FAILED(hr)) {
                WaitForSingleObject(static_cast<HANDLE>(wake_event_), 16);
            }
        }

        LARGE_INTEGER now_tick{};
        QueryPerformanceCounter(&now_tick);
        double dt_sec = 1.0 / 60.0;
        if (!just_woke_up) {
            dt_sec = static_cast<double>(now_tick.QuadPart - last_tick.QuadPart) * inv_qpc_freq;
        }
        last_tick = now_tick;
        just_woke_up = false;

        disp = DisplayInfo::query();
        disp.cursor = resolve_real_cursor(disp);

        // 5A. Step Lossless Touch Pinch if active
        if (pinch_controller.is_active()) {
            const bool mod_held = InputHook::is_trigger_pressed(active_cfg.trigger);
            const PinchFrame pf = pinch_controller.step(dt_sec, disp.cursor, mod_held);
            if (pf.action != TouchAction::None && touch_backend_ && touch_backend_->is_available()) {
                InputHook::set_touch_guard(true, pf.finger0, pf.finger1);
                touch_backend_->inject(pf);
                if (pf.action == TouchAction::Up && !pinch_controller.is_active()) {
                    schedule_cursor_restore(monotonic_ms());
                }
            }
        }

        // 5B. Step Global Zoom Backend (DXGI GPU Sharpening or Magnification API) if active
        if (active_global && (!mag_controller.should_sleep() || continuous_refresh)) {
            const ZoomTransform next_tf =
                (!mag_controller.should_sleep())
                    ? mag_controller.step(dt_sec, disp.cursor, disp.virtual_screen, disp.active_monitor)
                    : last_applied;

            const bool tf_changed = !next_tf.nearly_equals(last_applied);
            if (!active_global->tick_present(next_tf, tf_changed)) {
                if (active_global == dxgi_backend_.get() && mag_ok) {
                    SZ_LOG_WARN("Engine",
                                "DXGI GPU backend failed during frame presentation; auto-falling back to Magnification API");
                    dxgi_backend_->shutdown();
                    dxgi_ok = false;
                    dxgi_gpu_available_.store(false, std::memory_order_relaxed);
                    active_global = backend_.get();
                    dxgi_gpu_active_.store(false, std::memory_order_relaxed);
                    if (active_global->apply_transform(next_tf)) {
                        last_applied = next_tf;
                    }
                }
            } else if (tf_changed) {
                last_applied = next_tf;
            }

            const bool now_zoomed = mag_controller.is_zoomed();
            const float cur_z = next_tf.zoom;
            current_zoom_.store(cur_z, std::memory_order_relaxed);

            if (now_zoomed != was_zoomed || std::fabs(cur_z - last_reported_zoom) >= 0.15f) {
                if (now_zoomed != was_zoomed) {
                    if (now_zoomed) {
                        SZ_LOG_INFO("Engine",
                                    "Entered global zoom via {} (target {:.2f}x)",
                                    active_global->name(),
                                    mag_controller.target_zoom());
                    } else {
                        SZ_LOG_INFO("Engine", "Returned to 1.00x");
                    }
                }
                was_zoomed = now_zoomed;
                last_reported_zoom = cur_z;
                if (state_cb_) {
                    state_cb_(now_zoomed, cur_z);
                }
            }
        }
    }

    // Guaranteed clean release of virtual touch contacts, DXGI overlays, & 1.0x reset before exiting thread
    release_pinch_safely();
    InputHook::set_touch_guard(false);
    if (touch_backend_) {
        touch_backend_->shutdown();
    }
    if (dxgi_ok && dxgi_backend_) {
        dxgi_backend_->shutdown();
    }
    if (mag_ok && backend_) {
        backend_->shutdown();
    }
}

} // namespace sz
