#pragma once

#include "editor/editor_theme.h"

namespace tajs::editor::icons {

inline void mesh(HDC dc, int x, int y, int radius, COLORREF color) {
    const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCPenColor(dc, color);
    const int half = radius / 2;
    const POINT perimeter[]{{x, y - radius}, {x + radius, y - half}, {x + radius, y + half},
                            {x, y + radius}, {x - radius, y + half}, {x - radius, y - half}, {x, y - radius}};
    const POINT sides[]{{x - radius, y - half}, {x, y}, {x + radius, y - half}};
    Polyline(dc, perimeter, 7);
    Polyline(dc, sides, 3);
    MoveToEx(dc, x, y, nullptr);
    LineTo(dc, x, y + radius);
    SelectObject(dc, pen);
}

} // namespace tajs::editor::icons
