#pragma once

#include "engine/ui/text_layout.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::ui {
struct TextEdit {
    explicit TextEdit(std::wstring value);

    std::wstring text;
    std::size_t  caret = 0;
    std::size_t  anchor = 0;
    std::wstring composition;
    std::size_t  composition_caret = 0;
    float        scroll = 0;

    [[nodiscard]] std::size_t first() const { return std::min(caret, anchor); }
    [[nodiscard]] std::size_t last() const { return std::max(caret, anchor); }
    void checkpoint();
    void replace(std::wstring_view value);
    bool restore(bool forward);
    [[nodiscard]] std::wstring display() const;
    [[nodiscard]] std::size_t display_caret() const;
    [[nodiscard]] std::size_t display_to_logical(std::size_t display_offset) const noexcept;
    void reveal(Rect interior, StyleRef const& style);
    Rect paint(DrawList& out, Rect interior, StyleRef const& style, Color color, Color highlight, Color cursor) const;
    [[nodiscard]] Rect caret_bounds(Rect interior, StyleRef const& style) const;

private:
    struct Revision {
        std::wstring text;
        std::size_t  caret, anchor;
    };

    std::vector<Revision> undo_, redo_;
};
} // namespace tajs::ui
