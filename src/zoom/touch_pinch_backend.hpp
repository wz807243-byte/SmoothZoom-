#pragma once

#include "zoom/pinch_controller.hpp"

#include <string_view>

namespace sz {

class ITouchPinchBackend {
public:
    virtual ~ITouchPinchBackend() = default;

    virtual bool initialize() = 0;
    virtual void shutdown() = 0;
    virtual bool inject(const PinchFrame& frame) = 0;
    virtual bool is_available() const noexcept = 0;
    virtual std::string_view name() const noexcept = 0;
};

// Native Windows synthetic two-finger touch backend:
// Prefers Windows 10 1809+ CreateSyntheticPointerDevice/InjectSyntheticPointerInput,
// with automatic fallback to InitializeTouchInjection/InjectTouchInput.
class TouchPinchBackend final : public ITouchPinchBackend {
public:
    TouchPinchBackend() = default;
    ~TouchPinchBackend() override;

    TouchPinchBackend(const TouchPinchBackend&) = delete;
    TouchPinchBackend& operator=(const TouchPinchBackend&) = delete;

    bool initialize() override;
    void shutdown() override;
    bool inject(const PinchFrame& frame) override;
    bool is_available() const noexcept override { return available_; }
    std::string_view name() const noexcept override;

private:
    struct Impl;
    Impl* impl_ = nullptr;
    bool available_ = false;
    int consecutive_failures_ = 0;
};

} // namespace sz
