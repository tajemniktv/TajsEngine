#pragma once

#include "engine/ui/controls/controls.h"

#include <span>

namespace tajs::ui {
struct InspectionField {
    std::string  id;
    std::wstring label, value;
};

// Fields are copied into the tree. Each row uses 26 DIPs, with scrolling owned by the containing view.
Widget& property_inspector(Widget& parent, std::string id, Rect bounds, Theme const& theme, std::span<InspectionField const> fields);
Widget& comparison_row(Widget& parent, std::string id, Rect bounds, Theme const& theme, std::wstring label, std::wstring before,
                       std::wstring after);
// An absent fraction indicates indeterminate work. An empty action hides cancellation.
Widget& task_progress(Widget& parent, std::string id, Rect bounds, Theme const& theme, std::wstring label, std::optional<float> fraction,
                      std::function<void()> cancel, bool cancelling = false);
} // namespace tajs::ui
