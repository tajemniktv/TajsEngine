#pragma once

#include "engine/core/input_event.h"
#include "engine/ui/typography.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tajs::ui {
enum class ToggleState { Off, On, Mixed };
enum class ExpansionState { Collapsed, Expanded, Leaf };

struct RangeSemantics {
    double value = 0;
    double minimum = 0;
    double maximum = 1;
    double small_change = .01;
    double large_change = .1;
    bool   read_only = false;
    bool operator==(RangeSemantics const&) const = default;
};

struct SelectionSemantics {
    std::vector<std::string> selected;
    bool                     multiple = false;
    bool                     required = false;
    bool operator==(SelectionSemantics const&) const = default;
};

struct ItemSemantics {
    std::string container;
    bool        selected = false;
    bool operator==(ItemSemantics const&) const = default;
};

struct ScrollAxis {
    float offset = 0;
    float extent = 0;
    float viewport = 0;
    bool operator==(ScrollAxis const&) const = default;
};

struct ScrollSemantics {
    ScrollAxis horizontal;
    ScrollAxis vertical;
    bool operator==(ScrollSemantics const&) const = default;
};

struct GridSemantics {
    int                      rows = 0;
    int                      columns = 0;
    std::vector<std::string> column_headers;
    std::vector<std::string> row_headers;
    bool operator==(GridSemantics const&) const = default;
};

struct CellSemantics {
    std::string grid;
    int         row = 0;
    int         column = 0;
    bool operator==(CellSemantics const&) const = default;
};

struct TextVisualFragment {
    std::size_t logical_first = 0;
    std::size_t logical_last = 0;
    std::size_t display_first = 0;
    std::size_t display_last = 0;
    core::Rect  local{};
    bool        rtl = false;
    bool operator==(TextVisualFragment const&) const = default;
};

// Immutable plain-data text layout snapshot built on the UI owner thread.
// Providers consume this directly without widget pointers or mutable COM layouts.
struct TextGeometrySnapshot {
    StyleRef                        style{};
    core::Rect                      interior{};
    core::Rect                      clipped{};
    float                           scroll = 0.F;
    float                           layout_width = 0.F;
    std::size_t                     logical_length = 0;
    std::size_t                     display_length = 0;
    std::size_t                     replace_first = 0;
    std::size_t                     replace_last = 0;
    std::size_t                     preedit_length = 0;
    bool                            ellipsized = false;
    std::vector<std::size_t>        cluster_boundaries{};
    std::vector<std::size_t>        word_boundaries{};
    std::vector<TextVisualFragment> fragments{};

    [[nodiscard]] std::size_t display_to_logical(std::size_t display_offset) const noexcept {
        if (preedit_length == 0ULL && replace_first == replace_last) {
            return display_offset <= logical_length ? display_offset : logical_length;
        }
        if (display_offset <= replace_first) {
            return display_offset;
        }
        if (display_offset < replace_first + preedit_length) {
            return replace_first;
        }
        auto const after = display_offset - (replace_first + preedit_length);
        auto const mapped = replace_last + after;
        return mapped <= logical_length ? mapped : logical_length;
    }

    bool operator==(TextGeometrySnapshot const& other) const noexcept {
        bool const same_style = (style == other.style) || (style && other.style && *style == *other.style);
        return same_style && interior == other.interior && clipped == other.clipped && scroll == other.scroll &&
               layout_width == other.layout_width && logical_length == other.logical_length && display_length == other.display_length &&
               replace_first == other.replace_first && replace_last == other.replace_last && preedit_length == other.preedit_length &&
               ellipsized == other.ellipsized && cluster_boundaries == other.cluster_boundaries &&
               word_boundaries == other.word_boundaries && fragments == other.fragments;
    }
};

struct TextSemantics {
    std::size_t                                 anchor = 0;
    std::size_t                                 caret = 0;
    core::Rect                                  interior{};
    core::Rect                                  clipped{};
    float                                       scroll = 0;
    StyleRef                                    style{};
    std::shared_ptr<TextGeometrySnapshot const> geometry{};
    bool                                        read_only = false;

    bool operator==(TextSemantics const& other) const noexcept {
        bool const same_style = (style == other.style) || (style && other.style && *style == *other.style);
        bool const same_geom = (geometry == other.geometry) || (geometry && other.geometry && *geometry == *other.geometry);
        return anchor == other.anchor && caret == other.caret && interior == other.interior && clipped == other.clipped &&
               scroll == other.scroll && read_only == other.read_only && same_style && same_geom;
    }
};

struct Semantics {
    std::optional<ToggleState>        toggle;
    std::optional<ExpansionState>     expansion;
    std::optional<RangeSemantics>     range;
    std::optional<SelectionSemantics> selection;
    std::optional<ItemSemantics>      item;
    std::optional<ScrollSemantics>    scroll;
    std::optional<GridSemantics>      grid;
    std::optional<CellSemantics>      cell;
    std::optional<TextSemantics>      text;
    std::wstring                      help;

    bool operator==(Semantics const&) const = default;
};
} // namespace tajs::ui
