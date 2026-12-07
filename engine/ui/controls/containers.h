#pragma once

#include "engine/ui/tajs_ui.h"

namespace tajs::ui {
struct TabStripLayout {
    IndexRange visible;
    float      width;
    bool       overflow;
};

// Keep the selected item visible and reserve space for an overflow button.
[[nodiscard]] TabStripLayout layout_tab_strip(std::size_t count, std::optional<std::size_t> selected, float available, float minimum_tab,
                                              float maximum_tab, float overflow_width);

// Add an input barrier and disable the widgets behind a modal dialog.
void add_modal_backdrop(Widget& root, std::string id, Rect viewport, Color tint);

void bind_disclosure(Widget& widget, std::function<void(bool)> expand);
void bind_splitter_drag(Widget& widget, std::optional<Point>& origin, std::function<void()> begin, std::function<void(Point)> move,
                        std::function<void(bool cancel)> finish);
} // namespace tajs::ui
