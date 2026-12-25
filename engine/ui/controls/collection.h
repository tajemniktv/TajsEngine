#pragma once

#include "engine/ui/tajs_ui.h"

#include <algorithm>

namespace tajs::ui {
enum class SelectionChange { Replace, Toggle, Extend, Add, Remove };

// Ordering belongs to the filtered view. Selection and range anchors use
// model identity and can survive filtering, reordering and virtualization.
template <class Key> class Selection {
public:
    void clear() { *this = {}; }
    [[nodiscard]] std::span<Key const> items() const { return selected_; }
    [[nodiscard]] std::optional<Key> const& current() const { return current_; }
    [[nodiscard]] bool contains(Key const& id) const { return std::ranges::contains(selected_, id); }

    void change(Key const& id, std::span<Key const> order, SelectionChange op) {
        if (op == SelectionChange::Extend && anchor_) {
            auto const first = std::ranges::find(order, *anchor_);
            auto const last = std::ranges::find(order, id);
            if (first != order.end() && last != order.end()) {
                auto const [begin, end] = std::minmax(first, last);
                selected_.assign(begin, end + 1);
                current_ = id;
                return;
            }
        }
        current_ = id;
        anchor_ = id;
        switch (op) {
            case SelectionChange::Replace:
            case SelectionChange::Extend:
                selected_ = {id};
                break;
            case SelectionChange::Toggle:
                if (std::erase(selected_, id) == 0) {
                    selected_.push_back(id);
                }
                break;
            case SelectionChange::Add:
                if (!contains(id)) {
                    selected_.push_back(id);
                }
                break;
            case SelectionChange::Remove:
                std::erase(selected_, id);
                break;
        }
    }

    template <class Map> void remap(Map map) {
        for (auto& id : selected_) {
            map(id);
        }
        if (current_) {
            map(*current_);
        }
        if (anchor_) {
            map(*anchor_);
        }
    }

    template <class Exists> void reconcile(Exists exists) {
        std::erase_if(selected_, [&](Key const& id) { return !exists(id); });
        if (current_ && !exists(*current_)) {
            current_.reset();
        }
        if (anchor_ && !exists(*anchor_)) {
            anchor_ = current_;
        }
    }

private:
    std::vector<Key>   selected_;
    std::optional<Key> anchor_;
    std::optional<Key> current_;
};

struct CollectionItem {
    std::string                id;
    std::wstring               label;
    std::optional<std::size_t> parent;
};

// The model describes every item. The delegate only constructs visible rows.
// Update returns true for structural or descriptive changes.
class CollectionView {
public:
    bool update(std::vector<CollectionItem> items, unsigned columns, float row_height, float viewport, float& offset);
    void layout(unsigned columns, float row_height, float viewport, float& offset);
    // Raises and retains a high-water row pitch for this content/style revision if realized fallback runs require more height.
    [[nodiscard]] IndexRange visible_fitting(float& offset, StyleRef const& text_style, float vertical_padding = 6.F);
    [[nodiscard]] float pitch() const noexcept { return row_height_; }
    [[nodiscard]] IndexRange visible(float offset) const;
    [[nodiscard]] std::optional<std::size_t> index(std::string_view id) const;
    [[nodiscard]] std::optional<std::size_t> navigate(std::string_view id, InputEvent const& event, bool hierarchy = false) const;
    [[nodiscard]] float reveal(std::size_t index, float offset) const;
    [[nodiscard]] float extent() const;
    [[nodiscard]] std::span<CollectionItem const> items() const { return items_; }

private:
    void arrange(std::span<CollectionItem const> items, bool changed, unsigned columns, float row_height, float viewport, float& offset);
    std::vector<CollectionItem> items_;
    unsigned                    columns_ = 1;
    float                       base_row_height_ = 1.F;
    float                       high_water_pitch_ = 1.F;
    float                       row_height_ = 1.F;
    float                       viewport_ = 0.F;
    StyleRef                    pitch_style_{};
};

void bind_collection_navigation(Widget& container, Tree& tree, CollectionView const& model,
                                std::function<void(std::size_t, InputEvent const&)> move, bool hierarchy = false);
void bind_virtual_items(Widget& container, CollectionView const& model, IndexRange realized,
                        std::function<SemanticNode(std::size_t)> inspect, std::function<bool(std::size_t, Action)> act);
void bind_tabs(Widget& tabs, Tree& tree, std::string_view selected);

struct TableColumn {
    std::string  id;
    std::wstring title;
    float        weight = 1.F;
};

struct TableLayout {
    std::vector<float> positions;
    [[nodiscard]] Rect cell(std::size_t index, float y, float height) const {
        if (positions.empty() || index >= positions.size() - 1) {
            return {};
        }
        return {positions[index], y, positions[index + 1] - positions[index], height};
    }
};

[[nodiscard]] TableLayout bind_table(Widget& table, Widget& header, std::span<TableColumn const> columns, int rows, float width,
                                     std::function<Widget(TableColumn const&, Rect)> build_header);
} // namespace tajs::ui
