#include "engine/ui/text_edit.h"

#include <algorithm>
#include <utility>

namespace tajs::ui
    {
    namespace
        {
        Rect place(Rect local, Rect interior, float const scroll)
            {
            local . x += interior . x - scroll;
            local . y += interior . y;
            return local;
            }
        }

    TextEdit::TextEdit(std::wstring value) : text(std::move(value)),
                                             caret(text . size()) {}

    void TextEdit::checkpoint()
        {
        if (undo_ . size() == 64ULL)
            {
            undo_ . erase(undo_ . begin());
            }
        undo_ . push_back({.text = text, .caret = caret, .anchor = anchor});
        redo_ . clear();
        }

    void TextEdit::replace(std::wstring_view const value)
        {
        auto const start = first();
        text . replace(start, last() - start, value);
        anchor = caret = start + value . size();
        }

    bool TextEdit::restore(bool const forward)
        {
        auto & from = forward ? redo_ : undo_;
        auto & to   = forward ? undo_ : redo_;
        if (from . empty())
            {
            return false;
            }
        to . push_back({.text = text, .caret = caret, .anchor = anchor});
        auto previous = std::move(from . back());
        from . pop_back();
        text   = std::move(previous . text);
        caret  = previous . caret;
        anchor = previous . anchor;
        return true;
        }

    std::wstring TextEdit::display() const
        {
        auto shown = text;
        if (!composition . empty())
            {
            shown . replace(first(), last() - first(), composition);
            }
        return shown;
        }

    std::size_t TextEdit::display_caret() const
        {
        return composition . empty() ? caret : first() + std::min(composition_caret, composition . size());
        }

    void TextEdit::reveal(Rect interior)
        {
        if (interior . empty())
            {
            return;
            }
        TextLine const line(display(), interior . height);
        auto const x = line . caret(display_caret()) . x;
        if (x < scroll)
            {
            scroll = x;
            }
        if (x > scroll + interior . width - 2.0F)
            {
            scroll = x - interior . width + 2.0F;
            }
        scroll = std::clamp(scroll, 0.F, std::max(0.F, line . width() - interior . width + 2.0F));
        }

    Rect TextEdit::caret_bounds(Rect interior) const
        {
        return place(TextLine(display(), interior . height) . caret(display_caret()), interior, scroll);
        }

    Rect TextEdit::paint(DrawList & out, Rect interior, Color color, Color highlight, Color cursor) const
        {
        auto const     shown = display();
        TextLine const line(shown, interior . height);
        out . push_clip(interior);
        if (composition . empty())
            {
            for (auto const box : line . selection(first(), last()))
                {
                out . rectangle(place(box, interior, scroll), highlight, 2.0F);
                }
            }
        out . text({.x = interior . x - scroll, .y = interior . y, .width = 65536.0F, .height = interior . height}, shown, 13.0F, color);
        if (!composition . empty())
            {
            for (auto const box : line . selection(first(), first() + composition . size()))
                {
                auto underline     = place(box, interior, scroll);
                underline . y      += underline . height - 1.0F;
                underline . height = 1.0F;
                out . rectangle(underline, cursor);
                }
            }
        auto const result = place(line . caret(display_caret()), interior, scroll);
        if (caret == anchor || !composition . empty())
            {
            out . rectangle(result, cursor);
            }
        out . pop_clip();
        return result;
        }
    } // namespace tajs::ui
