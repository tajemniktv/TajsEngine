#pragma once

#include "engine/core/input_event.h"

#include <cstddef>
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

struct TextSemantics {
    std::size_t anchor = 0;
    std::size_t caret = 0;
    core::Rect  interior;
    float       scroll = 0;
    float       font_size = 13.F;
    bool        read_only = false;
    bool operator==(TextSemantics const&) const = default;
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
