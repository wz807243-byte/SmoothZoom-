#pragma once

#include "core/types.hpp"

namespace sz {

struct DisplaySnapshot {
    PointD cursor{0.0, 0.0};
    bool cursor_valid = false;
    Rect virtual_screen{0, 0, 1920, 1080};
    Rect active_monitor{0, 0, 1920, 1080};
};

class DisplayInfo {
public:
    static DisplaySnapshot query() noexcept;
    static Rect query_virtual_screen() noexcept;
};

} // namespace sz
