#pragma once

#include "core/types.hpp"

#include <string_view>

namespace sz {

// Abstract backend interface so native Magnification API and DXGI/D3D11 GPU backends plug in cleanly.
class IZoomBackend {
public:
    virtual ~IZoomBackend() = default;

    virtual bool initialize(bool bitmap_smoothing) = 0;
    virtual void shutdown() = 0;
    virtual bool apply_transform(const ZoomTransform& transform) = 0;
    virtual bool set_bitmap_smoothing(bool enabled) = 0;
    virtual std::string_view name() const noexcept = 0;

    // Optional capabilities for live-capture GPU backends (e.g. DXGI Desktop Duplication + D3D11 CAS).
    virtual bool needs_continuous_present() const noexcept { return false; }
    virtual bool set_sharpen_strength(float /*strength*/) { return true; }
    virtual void pump_messages() noexcept {}
    virtual void on_display_changed() noexcept {}
    virtual bool tick_present(const ZoomTransform& transform, bool transform_changed) {
        return transform_changed ? apply_transform(transform) : true;
    }
};

// Native Windows Magnification API backend (dynamically loads Magnification.dll).
class MagnificationBackend final : public IZoomBackend {
public:
    MagnificationBackend() = default;
    ~MagnificationBackend() override;

    MagnificationBackend(const MagnificationBackend&) = delete;
    MagnificationBackend& operator=(const MagnificationBackend&) = delete;

    bool initialize(bool bitmap_smoothing) override;
    void shutdown() override;
    bool apply_transform(const ZoomTransform& transform) override;
    bool set_bitmap_smoothing(bool enabled) override;
    std::string_view name() const noexcept override { return "Windows Magnification API"; }

    // Best-effort emergency reset callable from crash/termination handlers.
    static void emergency_reset() noexcept;

private:
    struct ApiTable;
    ApiTable* api_ = nullptr;
    bool initialized_ = false;
    int consecutive_failures_ = 0;
};

} // namespace sz
