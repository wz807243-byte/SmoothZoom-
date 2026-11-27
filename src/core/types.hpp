#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

namespace sz {

// Unique dwExtraInfo tag so synthetic mouse events injected by SmoothZoom
// pass straight through WH_MOUSE_LL without recursion.
inline constexpr std::uintptr_t kSyntheticInputMagic = 0x535A4F4F4DULL; // "SZOOM"

inline constexpr int kVkXButton1 = 0x05;
inline constexpr int kVkXButton2 = 0x06;

struct Rect {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;

    constexpr int width() const noexcept { return right - left; }
    constexpr int height() const noexcept { return bottom - top; }
    constexpr bool is_valid() const noexcept { return width() > 0 && height() > 0; }
};

struct PointI {
    int x = 0;
    int y = 0;

    constexpr bool operator==(const PointI& other) const noexcept {
        return x == other.x && y == other.y;
    }
    constexpr bool operator!=(const PointI& other) const noexcept {
        return !(*this == other);
    }
};

struct PointD {
    double x = 0.0;
    double y = 0.0;
};

struct ZoomTransform {
    float zoom = 1.0f;
    int offset_x = 0;
    int offset_y = 0;
    float offset_xf = 0.0f;
    float offset_yf = 0.0f;
    // Cursor-stabilized parameters for integer-offset Windows Magnification API
    float mag_zoom = 1.0f;
    int mag_offset_x = 0;
    int mag_offset_y = 0;

    bool nearly_equals(const ZoomTransform& other, float zoom_eps = 1e-4f) const noexcept {
        return std::fabs(zoom - other.zoom) <= zoom_eps &&
               offset_x == other.offset_x &&
               offset_y == other.offset_y &&
               std::fabs(offset_xf - other.offset_xf) <= 0.05f &&
               std::fabs(offset_yf - other.offset_yf) <= 0.05f &&
               std::fabs(mag_zoom - other.mag_zoom) <= zoom_eps &&
               mag_offset_x == other.mag_offset_x &&
               mag_offset_y == other.mag_offset_y;
    }
};

// Flexible trigger binding supporting keyboard modifiers, arbitrary keys, and mouse side buttons.
struct TriggerBinding {
    bool ctrl = true;
    bool alt = true;
    bool shift = false;
    bool win = false;
    int extra_vk = 0; // 0 = modifiers only; 0x05 = XButton1 (Back); 0x06 = XButton2 (Forward); or any keyboard VK

    constexpr bool is_valid() const noexcept {
        return ctrl || alt || shift || win || extra_vk != 0;
    }

    constexpr bool uses_xbutton1() const noexcept { return extra_vk == kVkXButton1; }
    constexpr bool uses_xbutton2() const noexcept { return extra_vk == kVkXButton2; }
    constexpr bool uses_xbutton() const noexcept { return uses_xbutton1() || uses_xbutton2(); }
    // Only solo Alt or solo Win (without Ctrl/Shift/extra key) triggers Windows menu bar / Start Menu on key-up.
    // Combos like Ctrl+Alt or Ctrl+Win suppress menu activation natively without injecting synthetic keystrokes.
    constexpr bool needs_menu_mask() const noexcept {
        return (alt || win) && !ctrl && !shift && extra_vk == 0;
    }

    constexpr bool operator==(const TriggerBinding& other) const noexcept {
        return ctrl == other.ctrl &&
               alt == other.alt &&
               shift == other.shift &&
               win == other.win &&
               extra_vk == other.extra_vk;
    }
    constexpr bool operator!=(const TriggerBinding& other) const noexcept {
        return !(*this == other);
    }

    static constexpr TriggerBinding preset_ctrl_alt() noexcept { return {true, true, false, false, 0}; }
    static constexpr TriggerBinding preset_win() noexcept { return {false, false, false, true, 0}; }
    static constexpr TriggerBinding preset_alt() noexcept { return {false, true, false, false, 0}; }
    static constexpr TriggerBinding preset_ctrl_win() noexcept { return {true, false, false, true, 0}; }
    static constexpr TriggerBinding preset_ctrl_shift() noexcept { return {true, false, true, false, 0}; }
    static constexpr TriggerBinding preset_xbutton1() noexcept { return {false, false, false, false, kVkXButton1}; }
    static constexpr TriggerBinding preset_xbutton2() noexcept { return {false, false, false, false, kVkXButton2}; }
};

enum class ZoomMode {
    HybridAuto = 0,      // Lossless touch-pinch for pinch-capable apps + global zoom backend fallback
    LosslessPinch = 1,   // Always inject lossless two-finger touch pinch
    GlobalMagnifier = 2, // Always use global fullscreen zoom backend (DXGI GPU or Magnification API)
};

enum class GlobalZoomBackend {
    Magnification = 0, // Native Windows Magnification API (low VRAM, native OS cursor remapping)
    DxgiGpu = 1,       // DXGI Desktop Duplication + D3D11 Anti-Ringing Bicubic + FidelityFX CAS GPU Sharpening
};

enum class UiLanguage {
    English = 0, // Default UI language
    Chinese = 1, // Simplified Chinese (简体中文)
};

enum class FollowMode {
    Proportional = 0, // Cursor-anchored zoom + continuous proportional pan (macOS style)
    Centered = 1,     // Keep cursor centered on active monitor
    EdgePush = 2,     // Viewport only pans when cursor pushes outer margin
    Fixed = 3,        // Cursor-anchored zoom on wheel, viewport completely stationary on mouse move
};

enum class LogLevel : int {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4,
    Fatal = 5,
};

// Pure helpers for TriggerBinding config string parsing & human-readable display
bool parse_trigger_binding(std::string_view text, TriggerBinding& out) noexcept;
std::string format_trigger_config(const TriggerBinding& binding);
std::string format_trigger_display(const TriggerBinding& binding, UiLanguage lang = UiLanguage::English);

inline std::string_view to_string(ZoomMode mode) noexcept {
    switch (mode) {
        case ZoomMode::HybridAuto: return "auto";
        case ZoomMode::LosslessPinch: return "pinch";
        case ZoomMode::GlobalMagnifier: return "magnifier";
    }
    return "auto";
}

inline std::string_view to_string(GlobalZoomBackend backend) noexcept {
    switch (backend) {
        case GlobalZoomBackend::Magnification: return "magnification";
        case GlobalZoomBackend::DxgiGpu: return "dxgi_gpu";
    }
    return "dxgi_gpu";
}

inline std::string_view to_string(UiLanguage lang) noexcept {
    switch (lang) {
        case UiLanguage::English: return "en";
        case UiLanguage::Chinese: return "zh";
    }
    return "en";
}

inline std::string_view to_string(FollowMode mode) noexcept {
    switch (mode) {
        case FollowMode::Proportional: return "proportional";
        case FollowMode::Centered: return "centered";
        case FollowMode::EdgePush: return "edge_push";
        case FollowMode::Fixed: return "fixed";
    }
    return "proportional";
}

inline std::string_view to_string(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Trace: return "trace";
        case LogLevel::Debug: return "debug";
        case LogLevel::Info: return "info";
        case LogLevel::Warn: return "warn";
        case LogLevel::Error: return "error";
        case LogLevel::Fatal: return "fatal";
    }
    return "info";
}

} // namespace sz
