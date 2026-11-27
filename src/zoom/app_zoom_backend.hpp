#pragma once

#include "core/types.hpp"

#include <string_view>

namespace sz {

enum class AppZoomAction {
    ZoomIn,
    ZoomOut,
    Reset,
};

// Modifier-safe Win32 native application vector-zoom dispatcher (Ctrl + = / - / 0 / Numpad0).
// Atomically isolates physically held Alt/Win/Shift modifiers so Electron/IDE/Terminal apps
// receive clean Ctrl+<key> without triggering menu bars or Start Menu.
class AppZoomBackend {
public:
    // Ensure the window under cursor has keyboard focus (never accidentally zoom a background window),
    // then dispatch `repeat_count` steps of `action`.
    static bool dispatch(AppZoomAction action,
                         int repeat_count,
                         PointD cursor,
                         std::string_view process_name) noexcept;

    // Modifier-safe Ctrl + Mouse Wheel dispatch for apps that zoom via Ctrl+Scroll
    // (JetBrains IDEs, Visual Studio, Notepad++, Sublime Text, WeChat, etc.).
    // Tags injected wheel input with kSyntheticInputMagic to avoid WH_MOUSE_LL recursion.
    static bool dispatch_ctrl_wheel(int raw_wheel_delta,
                                    PointD cursor,
                                    std::string_view process_name) noexcept;

    // Pure helper: VS Code-family IDEs bind Ctrl+0 to Focus Sidebar and Ctrl+Numpad0 to Zoom Reset.
    static bool uses_numpad_zero_reset(std::string_view process_name) noexcept;
};

} // namespace sz
