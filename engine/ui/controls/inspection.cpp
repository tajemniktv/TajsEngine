#include "engine/ui/controls/inspection.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace tajs::ui {
namespace {
void caption(DrawList& out, Rect bounds, std::wstring_view text, Color color, Theme const& theme) {
    if (bounds.width > 0 && bounds.height > 0) {
        out.text(bounds, text, theme.control_font_size, color, false, Font::Interface, TextOverflow::Ellipsis);
    }
}

float label_width(float width) { return std::min(160.F, width * .35F); }
} // namespace

Widget& property_inspector(Widget& parent, std::string id, Rect bounds, Theme const& theme, std::span<InspectionField const> fields) {
    auto& group = parent.add(control_widget(std::move(id), Role::Group, bounds, L"Properties"));
    group.clip_children = true;
    float y = 0;
    for (auto const& field : fields) {
        auto& row = group.add(control_widget(group.id + "." + field.id, Role::Label, {0, y, bounds.width, 26.F}, field.label));
        row.value = field.value;
        row.on_paint = [theme](Widget const& self, DrawList& out) {
            auto const  b = self.bounds;
            float const split = label_width(b.width);
            caption(out, {b.x, b.y, split - 6.F, b.height}, self.label, theme.muted, theme);
            caption(out, {b.x + split, b.y, b.width - split, b.height}, self.value, theme.text, theme);
        };
        y += 26.F;
    }
    return group;
}

Widget& comparison_row(Widget& parent, std::string id, Rect bounds, Theme const& theme, std::wstring label, std::wstring before,
                       std::wstring after) {
    auto& row = parent.add(control_widget(std::move(id), Role::Group, bounds, std::move(label)));
    row.clip_children = true;
    float const split = label_width(bounds.width);
    float const gap = std::min(24.F, bounds.width * .12F);
    float const width = (bounds.width - split - gap) * .5F;
    row.on_paint = [theme, split, width, gap](Widget const& self, DrawList& out) {
        auto const b = self.bounds;
        caption(out, {b.x, b.y, split - 6.F, b.height}, self.label, theme.muted, theme);
        caption(out, {b.x + split + width, b.y, gap, b.height}, L"→", theme.muted, theme);
    };
    auto cell = [&](std::string suffix, std::wstring title, float x, std::wstring value, Color color) {
        auto& item = row.add(control_widget(row.id + suffix, Role::Label, {x, 0, width, bounds.height}, std::move(title)));
        item.value = std::move(value);
        item.on_paint = [theme, color](Widget const& self, DrawList& out) { caption(out, self.bounds, self.value, color, theme); };
    };
    bool const changed = before != after;
    cell(".before", L"Before", split, std::move(before), theme.text);
    cell(".after", L"After", split + width + gap, std::move(after), changed ? theme.live : theme.text);
    return row;
}

Widget& task_progress(Widget& parent, std::string id, Rect bounds, Theme const& theme, std::wstring label, std::optional<float> fraction,
                      std::function<void()> cancel, bool cancelling) {
    auto& task = parent.add(control_widget(std::move(id), Role::Group, bounds, std::move(label)));
    task.clip_children = true;
    if (fraction && std::isfinite(*fraction)) {
        *fraction = std::clamp(*fraction, 0.F, 1.F);
        task.semantics.range = RangeSemantics{.value = *fraction, .read_only = true};
        task.value = std::to_wstring(std::lround(*fraction * 100.F)) + L"%";
    } else {
        fraction.reset();
    }
    float const button = cancel || cancelling ? std::min(bounds.width, cancelling ? 110.F : 82.F) : 0.F;
    task.on_paint = [theme, button, fraction](Widget const& self, DrawList& out) {
        auto const  b = self.bounds;
        float const width = std::max(0.F, b.width - button - (button > 0 ? 8.F : 0.F));
        float const percent = fraction ? std::min(48.F, width) : 0.F;
        float const height = std::max(0.F, b.height - 6.F);
        caption(out, {b.x, b.y, width - percent, height}, self.label, theme.text, theme);
        caption(out, {b.x + width - percent, b.y, percent, height}, self.value, theme.muted, theme);
        if (width > 0 && fraction) {
            Rect track{b.x, b.bottom() - 5.F, width, 3.F};
            out.rectangle(track, theme.field, 1.5F);
            track.width *= *fraction;
            if (track.width > 0) {
                out.rectangle(track, theme.live, 1.5F);
            }
        }
    };
    if (button > 0) {
        auto& action = task.add(control_widget(task.id + ".cancel", Role::Button,
                                               {bounds.width - button, 2.F, button, std::max(0.F, bounds.height - 4.F)},
                                               cancelling ? L"Cancelling…" : L"Cancel"));
        action.enabled = !cancelling;
        if (action.enabled) {
            bind_button(action, std::move(cancel));
        }
        style_button(action, theme);
    }
    return task;
}
} // namespace tajs::ui
