#include "engine/ui/controls/inspection.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace tajs::ui {
namespace {
void caption(DrawList& out, Rect bounds, std::wstring_view text, Color color, StyleRef const& text_style) {
    if (bounds.width > 0.F && bounds.height > 0.F && !text.empty() && text_style) {
        out.text(bounds, text, text_style, color, TextOverflow::Ellipsis);
    }
}

float label_width(float width) { return std::min(160.F, width * .35F); }
} // namespace

float property_inspector_height(UiStyle const& style, std::size_t field_count) noexcept {
    return style.inspector_row_height() * static_cast<float>(field_count);
}

Widget& property_inspector(Widget& parent, std::string id, Rect bounds, UiStyle const& style, std::span<InspectionField const> fields) {
    auto const row_h = style.inspector_row_height();
    auto const text_style = style.role(TextRole::Control);
    auto const theme = style.theme;
    if (bounds.height <= 0.F) {
        bounds.height = property_inspector_height(style, fields.size());
    }
    auto& group = parent.add(control_widget(std::move(id), Role::Group, bounds, L"Properties"));
    group.clip_children = true;
    float y = 0.F;
    for (auto const& field : fields) {
        auto& row = group.add(control_widget(group.id + "." + field.id, Role::Label, {0.F, y, bounds.width, row_h}, field.label));
        row.value = field.value;
        row.text_style = text_style;
        row.on_paint = [theme, text_style](Widget const& self, DrawList& out) {
            auto const  b = self.bounds;
            float const split = label_width(b.width);
            caption(out, {b.x, b.y, std::max(0.F, split - 6.F), b.height}, self.label, theme.muted, text_style);
            caption(out, {b.x + split, b.y, std::max(0.F, b.width - split), b.height}, self.value, theme.text, text_style);
        };
        y += row_h;
    }
    return group;
}

Widget& comparison_row(Widget& parent, std::string id, Rect bounds, UiStyle const& style, std::wstring label, std::wstring before,
                       std::wstring after) {
    auto const text_style = style.role(TextRole::Control);
    auto const theme = style.theme;
    if (bounds.height <= 0.F) {
        bounds.height = std::max(30.F, style.control_height() + 2.F);
    }
    auto& row = parent.add(control_widget(std::move(id), Role::Group, bounds, std::move(label)));
    row.clip_children = true;
    float const split = label_width(bounds.width);
    float const gap = std::min(24.F, bounds.width * .12F);
    float const width = std::max(0.F, (bounds.width - split - gap) * .5F);
    row.on_paint = [theme, text_style, split, width, gap](Widget const& self, DrawList& out) {
        auto const b = self.bounds;
        caption(out, {b.x, b.y, std::max(0.F, split - 6.F), b.height}, self.label, theme.muted, text_style);
        caption(out, {b.x + split + width, b.y, gap, b.height}, L"→", theme.muted, text_style);
    };
    auto cell = [&](std::string suffix, std::wstring title, float x, std::wstring value, Color color) {
        auto& item = row.add(control_widget(row.id + suffix, Role::Label, {x, 0.F, width, bounds.height}, std::move(title)));
        item.value = std::move(value);
        item.text_style = text_style;
        item.on_paint = [text_style, color](Widget const& self, DrawList& out) {
            caption(out, self.bounds, self.value, color, text_style);
        };
    };
    bool const changed = before != after;
    cell(".before", L"Before", split, std::move(before), theme.text);
    cell(".after", L"After", split + width + gap, std::move(after), changed ? theme.live : theme.text);
    return row;
}

Widget& task_progress(Widget& parent, std::string id, Rect bounds, UiStyle const& style, std::wstring label, std::optional<float> fraction,
                      std::function<void()> cancel, bool cancelling) {
    auto const text_style = style.role(TextRole::Control);
    auto const theme = style.theme;
    auto&      task = parent.add(control_widget(std::move(id), Role::Group, bounds, std::move(label)));
    task.clip_children = true;
    if (fraction && std::isfinite(*fraction)) {
        *fraction = std::clamp(*fraction, 0.F, 1.F);
        task.semantics.range = RangeSemantics{.value = *fraction, .read_only = true};
        task.value = std::to_wstring(std::lround(*fraction * 100.F)) + L"%";
    } else {
        fraction.reset();
    }
    float const cancel_label_w =
        cancel || cancelling ? std::ceil(TextLine(cancelling ? L"Cancelling…" : L"Cancel", 28.F, text_style).width()) + 24.F : 0.F;
    float const button = cancel || cancelling ? std::min(bounds.width, std::max(cancelling ? 110.F : 82.F, cancel_label_w)) : 0.F;
    task.on_paint = [theme, text_style, button, fraction](Widget const& self, DrawList& out) {
        auto const  b = self.bounds;
        float const width = std::max(0.F, b.width - button - (button > 0 ? 8.F : 0.F));
        float const percent = fraction ? std::min(56.F, width) : 0.F;
        float const height = std::max(0.F, b.height - 6.F);
        caption(out, {b.x, b.y, std::max(0.F, width - percent), height}, self.label, theme.text, text_style);
        caption(out, {b.x + width - percent, b.y, percent, height}, self.value, theme.muted, text_style);
        if (width > 0.F && fraction) {
            Rect track{b.x, b.bottom() - 5.F, width, 3.F};
            out.rectangle(track, theme.field, 1.5F);
            track.width *= *fraction;
            if (track.width > 0.F) {
                out.rectangle(track, theme.live, 1.5F);
            }
        }
    };
    if (button > 0.F) {
        auto& action = task.add(control_widget(task.id + ".cancel", Role::Button,
                                               {bounds.width - button, 2.F, button, std::max(0.F, bounds.height - 4.F)},
                                               cancelling ? L"Cancelling…" : L"Cancel"));
        action.enabled = !cancelling;
        if (action.enabled) {
            bind_button(action, std::move(cancel));
        }
        style_button(action, style);
    }
    return task;
}
} // namespace tajs::ui
