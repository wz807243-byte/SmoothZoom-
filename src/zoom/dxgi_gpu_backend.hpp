#pragma once

#include "zoom/magnification_backend.hpp"

#include <memory>

namespace sz {

// Hardware-accelerated global zoom backend using:
//   1) DXGI Desktop Duplication (IDXGIOutputDuplication) for zero-CPU-copy VRAM capture
//   2) DirectComposition (dcomp.dll) + WDA_EXCLUDEFROMCAPTURE click-through overlay (zero mirror feedback)
//   3) Two-pass D3D11 HLSL pipeline:
//        Pass 1: 16-tap Anti-Ringing Catmull-Rom Bicubic sub-pixel upscaler
//        Pass 2: AMD FidelityFX CAS (Contrast Adaptive Sharpening) in output screen space
//
// Dynamically loads d3d11.dll, dxgi.dll, d3dcompiler_47.dll, and dcomp.dll on demand.
// Releases DXGI duplication sessions & hides overlays completely when at 1.0x (0% idle CPU/GPU).
class DxgiGpuBackend final : public IZoomBackend {
public:
    DxgiGpuBackend();
    ~DxgiGpuBackend() override;

    DxgiGpuBackend(const DxgiGpuBackend&) = delete;
    DxgiGpuBackend& operator=(const DxgiGpuBackend&) = delete;

    bool initialize(bool bitmap_smoothing) override;
    void shutdown() override;
    bool apply_transform(const ZoomTransform& transform) override;
    bool set_bitmap_smoothing(bool enabled) override;
    std::string_view name() const noexcept override { return "DXGI + D3D11 GPU Sharpening"; }

    bool needs_continuous_present() const noexcept override { return true; }
    bool set_sharpen_strength(float strength) override;
    void pump_messages() noexcept override;
    void on_display_changed() noexcept override;
    bool tick_present(const ZoomTransform& transform, bool transform_changed) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace sz
