#include "engine/ui/controls/collection.h"
#include "engine/ui/controls/interactions.h"
#include "engine/ui/text_layout.h"

#include <cmath>
#include <utility>

namespace tajs::ui {
bool CollectionView::update(std::vector<CollectionItem> items, unsigned columns, float row_height, float viewport, float& offset) {
    bool const changed = !std::ranges::equal(items_, items, [](CollectionItem const& first, CollectionItem const& next) {
        return first.id == next.id && first.label == next.label && first.parent == next.parent;
    });
    if (changed || std::abs(base_row_height_ - row_height) > 0.01F) {
        base_row_height_ = std::max(1.F, row_height);
        high_water_pitch_ = base_row_height_;
    }
    arrange(items, changed, columns, std::max(row_height, high_water_pitch_), viewport, offset);
    items_ = std::move(items);
    return changed;
}

void CollectionView::layout(unsigned columns, float row_height, float viewport, float& offset) {
    if (std::abs(base_row_height_ - row_height) > 0.01F) {
        base_row_height_ = std::max(1.F, row_height);
        high_water_pitch_ = base_row_height_;
    }
    arrange(items_, false, columns, std::max(row_height, high_water_pitch_), viewport, offset);
}

IndexRange CollectionView::visible_fitting(float& offset, StyleRef const& text_style, float vertical_padding) {
    if (text_style && (!pitch_style_ || *pitch_style_ != *text_style)) {
        pitch_style_ = text_style;
        high_water_pitch_ = base_row_height_;
        arrange(items_, false, columns_, high_water_pitch_, viewport_, offset);
    }
    for (unsigned pass = 0U; pass < 4U; ++pass) {
        auto const range = visible(offset);
        if (!text_style || range.begin >= range.end) {
            return range;
        }
        float required = row_height_;
        for (std::size_t i = range.begin; i < range.end; ++i) {
            auto const& text = items_[i].label;
            bool const  non_ascii = std::ranges::any_of(text, [](wchar_t ch) { return ch > 0x007F; });
            if (non_ascii) {
                float const h = std::ceil(measure_text(text, 65536.F, text_style, TextOverflow::Clip).height + vertical_padding);
                required = std::max(required, h);
            }
        }
        if (required <= row_height_ + 0.01F) {
            return range;
        }
        high_water_pitch_ = required;
        arrange(items_, false, columns_, high_water_pitch_, viewport_, offset);
    }
    return visible(offset);
}

void CollectionView::arrange(std::span<CollectionItem const> items, bool changed, unsigned columns, float row_height, float viewport,
                             float& offset) {
    columns = std::max(1U, columns);
    auto const old_index = static_cast<std::size_t>(std::max(0.F, std::floor(offset / row_height_))) * columns_;
    auto const old_inset = std::fmod(std::max(0.F, offset), row_height_);
    if ((changed || columns_ != columns || row_height_ != row_height) && old_index < items_.size()) {
        auto const anchor = std::ranges::find(items, items_[old_index].id, &CollectionItem::id);
        if (anchor != items.end()) {
            offset = static_cast<float>(static_cast<std::size_t>(anchor - items.begin()) / columns) * row_height +
                     std::min(old_inset, row_height);
        }
    }
    columns_ = columns;
    row_height_ = std::max(1.F, row_height);
    viewport_ = std::max(0.F, viewport);
    offset = std::clamp(offset, 0.F, std::max(0.F, static_cast<float>((items.size() + columns_ - 1) / columns_) * row_height_ - viewport_));
}

float CollectionView::extent() const { return static_cast<float>((items_.size() + columns_ - 1) / columns_) * row_height_; }

IndexRange CollectionView::visible(float offset) const {
    auto const range = visible_items((items_.size() + columns_ - 1) / columns_, row_height_, offset, viewport_);
    return {range.begin * columns_, std::min(range.end * columns_, items_.size())};
}

std::optional<std::size_t> CollectionView::index(std::string_view id) const {
    auto const found = std::ranges::find(items_, id, &CollectionItem::id);
    return found == items_.end() ? std::nullopt : std::optional(static_cast<std::size_t>(found - items_.begin()));
}

float CollectionView::reveal(std::size_t item, float offset) const {
    auto const top = static_cast<float>(item / columns_) * row_height_;
    return std::clamp(std::min(top, std::max(offset, top + row_height_ - viewport_)), 0.F, std::max(0.F, extent() - viewport_));
}

std::optional<std::size_t> CollectionView::navigate(std::string_view id, InputEvent const& event, bool hierarchy) const {
    if (items_.empty() || event.type != InputType::KeyDown || event.alt) {
        return std::nullopt;
    }
    auto const focused = index(id);
    auto const current = focused.value_or(0);
    auto const last = items_.size() - 1;
    auto const page = std::max(std::size_t{1}, static_cast<std::size_t>(viewport_ / row_height_)) * columns_;
    switch (event.key) {
        case 0x21:
            return current - std::min(current, page);
        case 0x22:
            return std::min(last, current + page);
        case 0x23:
            return last;
        case 0x24:
            return 0;
        case 0x25:
            return hierarchy ? items_[current].parent : std::optional(current - (current > 0));
        case 0x26:
            return current - std::min(current, static_cast<std::size_t>(columns_));
        case 0x27:
            if (hierarchy) {
                if (current == last || items_[current + 1].parent != current) {
                    return std::nullopt;
                }
            }
            return std::min(last, current + 1);
        case 0x28:
            return focused ? std::min(last, current + columns_) : 0;
        default:
            return std::nullopt;
    }
}

void bind_collection_navigation(Widget& container, Tree& tree, CollectionView const& model,
                                std::function<void(std::size_t, InputEvent const&)> move, bool hierarchy) {
    container.focusable = true;
    container.on_input = [&tree, &model, move = std::move(move), hierarchy, next = std::move(container.on_input)](Widget&           self,
                                                                                                                  InputEvent const& event) {
        auto const* focused = tree.focused();
        if (auto const item = model.navigate(focused ? focused->id : std::string_view{}, event, hierarchy)) {
            move(*item, event);
            return InputReply::Handled;
        }
        return next ? next(self, event) : InputReply::Ignored;
    };
}

void bind_virtual_items(Widget& container, CollectionView const& model, IndexRange realized,
                        std::function<SemanticNode(std::size_t)> inspect, std::function<bool(std::size_t, Action)> act) {
    container.append_virtual_semantics = [&model, realized, bound_count = model.items().size(),
                                          inspect = std::move(inspect)](VirtualItems position, std::vector<SemanticNode>& out) {
        auto const after = position == VirtualItems::AfterRealized;
        auto const count = std::min(bound_count, model.items().size());
        auto const range = after ? IndexRange{realized.end, count} : IndexRange{0, std::min(realized.begin, count)};
        for (auto i = range.begin; i < range.end; ++i) {
            out.push_back(inspect(i));
        }
    };
    container.on_virtual_action = [&model, act = std::move(act)](std::string_view id, Action action, std::wstring_view) {
        auto const index = model.index(id);
        return index && act(*index, action);
    };
}

void bind_tabs(Widget& tabs, Tree& tree, std::string_view selected) {
    std::vector<std::string> ids;
    tabs.semantics.selection.emplace();
    for (auto& child : tabs.children) {
        if (child->role != Role::Tab || !child->enabled) {
            continue;
        }
        ids.push_back(child->id);
        bool const active = selected == child->id;
        if (active) {
            tabs.semantics.selection->selected = {child->id};
        }
        child->tab_stop = active || (selected.empty() && ids.size() == 1);
        auto activate = child->on_action;
        bind_selection_item(
            *child, tabs.id, active,
            [&tree, id = child->id, activate](Action) {
                auto* widget = tree.find(id);
                return widget && activate && activate(*widget, Action::Activate, {});
            },
            false);
    }
    tabs.semantics.selection->required = !tabs.semantics.selection->selected.empty();
    tabs.on_input = [&tree, ids = std::move(ids), next = std::move(tabs.on_input)](Widget& self, InputEvent const& event) {
        auto const* focused = tree.focused();
        if (!ids.empty() && focused && focused->role == Role::Tab && event.type == InputType::KeyDown && !event.alt && !event.control) {
            auto const current = std::ranges::find(ids, focused->id);
            if (current != ids.end()) {
                auto to = static_cast<std::size_t>(current - ids.begin());
                if (event.key == 0x24) {
                    to = 0;
                } else if (event.key == 0x23) {
                    to = ids.size() - 1;
                } else if (event.key == 0x25 || event.key == 0x27) {
                    to = (to + (event.key == 0x25 ? ids.size() - 1 : 1)) % ids.size();
                } else {
                    return next ? next(self, event) : InputReply::Ignored;
                }
                tree.focus(ids[to]);
                tree.perform(ids[to], Action::Select);
                return InputReply::Handled;
            }
        }
        return next ? next(self, event) : InputReply::Ignored;
    };
}

TableLayout bind_table(Widget& table, Widget& header, std::span<TableColumn const> columns, int rows, float width,
                       std::function<Widget(TableColumn const&, Rect)> build_header) {
    table.role = Role::Table;
    auto& grid = table.semantics.grid.emplace();
    grid.rows = rows;
    grid.columns = static_cast<int>(columns.size());
    float total = 0.F;
    for (auto const& column : columns) {
        total += std::max(0.F, column.weight);
    }
    TableLayout layout{.positions = {0.F}};
    if (total <= 0.F) {
        return layout;
    }
    for (auto const& column : columns) {
        float const x = layout.positions.back();
        float const span = width * std::max(0.F, column.weight) / total;
        auto        item = build_header(column, {x, 0.F, span, header.placement.height});
        item.role = Role::Header;
        grid.column_headers.push_back(item.id);
        header.add(std::move(item));
        layout.positions.push_back(x + span);
    }
    return layout;
}
} // namespace tajs::ui
