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
Widget& add_modal_dialog(Widget& root, std::string id, Rect viewport, Rect dialog, std::wstring title, Theme const& theme);
Widget& add_modal_dialog(Widget& root, std::string id, Rect viewport, Rect dialog, std::wstring title, UiStyle const& style);

void bind_disclosure(Widget& widget, std::function<void(bool)> expand);
void bind_disclosure(Widget& widget, bool expanded, std::function<void(bool)> expand);
void bind_splitter_drag(Widget& widget, std::optional<Point>& origin, std::function<void()> begin, std::function<void(Point)> move,
                        std::function<void(bool cancel)> finish);

struct ResizeGesture {
    std::optional<Point> origin;
    float                baseline = 0.F;
};

struct ResizeOptions {
    Axis  axis = Axis::Horizontal;
    float minimum = 0.F;
    float maximum = 4096.F;
    float step = 8.F;
    bool  reverse = false;
};

void bind_resize(Widget& widget, ResizeGesture& gesture, ResizeOptions options, std::function<float()> read, std::function<void(float)> set,
                 std::function<void()> commit);

struct DockDropZone {
    Dock side;
    Rect tabs;
};

[[nodiscard]] Rect dock_drop_edge(Rect frame, Dock side, float thickness);
[[nodiscard]] std::optional<Dock> dock_drop_target(Rect frame, float thickness, std::span<DockDropZone const> zones, Point position);

// The host supplies eligible zones and applies the drop to its panel model.
class DockTabDrag {
public:
    using Target = std::function<std::optional<Dock>(Point)>;

    void bind(Widget& tab, Target target, std::function<void()> redraw, std::function<void(Dock, Point)> drop,
              std::function<void(Point)> undock, std::function<void(std::optional<Point>)> hover = {});
    [[nodiscard]] std::optional<Dock> preview() const { return preview_; }

private:
    PointerDrag         pointer_;
    std::optional<Dock> preview_;
};
} // namespace tajs::ui
