#include "engine/ui/text_edit.h"

#include <algorithm>
#include <utility>

namespace tajs::ui {
namespace {
Rect place(Rect local, Rect interior, float const scroll) {
    local.x += interior.x - scroll;
    local.y += interior.y;
    return local;
}
} // namespace

TextEdit::TextEdit(std::wstring value) : text(std::move(value)), caret(text.size()), anchor(caret) {}

void TextEdit::checkpoint() {
    if (undo_.size() == 64ULL) {
        undo_.erase(undo_.begin());
    }
    undo_.push_back({.text = text, .caret = caret, .anchor = anchor});
    redo_.clear();
}

void TextEdit::replace(std::wstring_view const value) {
    auto const start = clamp_utf16_boundary(text, first());
    auto const end = clamp_utf16_boundary(text, last());
    text.replace(start, end - start, value);
    anchor = caret = start + value.size();
}

bool TextEdit::restore(bool const forward) {
    auto& from = forward ? redo_ : undo_;
    auto& to = forward ? undo_ : redo_;
    if (from.empty()) {
        return false;
    }
    to.push_back({.text = text, .caret = caret, .anchor = anchor});
    auto previous = std::move(from.back());
    from.pop_back();
    text = std::move(previous.text);
    caret = clamp_utf16_boundary(text, previous.caret);
    anchor = clamp_utf16_boundary(text, previous.anchor);
    return true;
}

std::wstring TextEdit::display() const {
    auto shown = text;
    if (!composition.empty()) {
        auto const start = clamp_utf16_boundary(shown, first());
        auto const end = clamp_utf16_boundary(shown, last());
        shown.replace(start, end - start, composition);
    }
    return shown;
}

std::size_t TextEdit::display_caret() const {
    if (composition.empty()) {
        return clamp_utf16_boundary(text, caret);
    }
    auto const start = clamp_utf16_boundary(text, first());
    return start + clamp_utf16_boundary(composition, std::min(composition_caret, composition.size()));
}

std::size_t TextEdit::display_to_logical(std::size_t display_offset) const noexcept {
    if (composition.empty()) {
        return clamp_utf16_boundary(text, display_offset);
    }
    auto const start = clamp_utf16_boundary(text, first());
    auto const end = clamp_utf16_boundary(text, last());
    if (display_offset <= start) {
        return clamp_utf16_boundary(text, display_offset);
    }
    if (display_offset < start + composition.size()) {
        return start;
    }
    auto const after = display_offset - (start + composition.size());
    return clamp_utf16_boundary(text, std::min(text.size(), end + after));
}

void TextEdit::reveal(Rect interior, StyleRef const& style) {
    if (interior.empty() || !style) {
        return;
    }
    TextLine const line(display(), interior.height, style);
    auto const     x = line.caret(display_caret()).x;
    if (x < scroll) {
        scroll = x;
    }
    if (x > scroll + interior.width - 2.0F) {
        scroll = x - interior.width + 2.0F;
    }
    scroll = std::clamp(scroll, 0.F, std::max(0.F, line.width() - interior.width + 2.0F));
}

Rect TextEdit::caret_bounds(Rect interior, StyleRef const& style) const {
    if (!style) {
        return {.x = interior.x, .y = interior.y, .width = 1.F, .height = interior.height};
    }
    return place(TextLine(display(), interior.height, style).caret(display_caret()), interior, scroll);
}

Rect TextEdit::paint(DrawList& out, Rect interior, StyleRef const& style, Color color, Color highlight, Color cursor) const {
    if (!style) {
        return {.x = interior.x, .y = interior.y, .width = 1.F, .height = interior.height};
    }
    auto const     shown = display();
    TextLine const line(shown, interior.height, style);
    out.push_clip(interior);
    if (composition.empty()) {
        for (auto const box : line.selection(first(), last())) {
            out.rectangle(place(box, interior, scroll), highlight, 2.0F);
        }
    }
    out.text({.x = interior.x - scroll, .y = interior.y, .width = 65536.0F, .height = interior.height}, shown, style, color);
    if (!composition.empty()) {
        auto const start = clamp_utf16_boundary(text, first());
        for (auto const box : line.selection(start, start + composition.size())) {
            auto underline = place(box, interior, scroll);
            underline.y += underline.height - 1.0F;
            underline.height = 1.0F;
            out.rectangle(underline, cursor);
        }
    }
    auto const result = place(line.caret(display_caret()), interior, scroll);
    if (caret == anchor || !composition.empty()) {
        out.rectangle(result, cursor);
    }
    out.pop_clip();
    return result;
}
} // namespace tajs::ui
