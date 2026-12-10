#include "engine/ui/controls/controls.h"

#include <cmath>
#include <cwctype>
#include <format>
#include <utility>

namespace tajs::ui {
namespace {
constexpr Color transparent{.a = 0.0F};
// InputEvent key values follow the platform virtual-key codes.
constexpr std::uint32_t backspace = 0x08, enter = 0x0d, escape = 0x1b, end_key = 0x23, home = 0x24, left = 0x25, right = 0x27,
                        delete_key = 0x2e;
constexpr float         scroll_step = 42.0F;

std::wstring number(float value) { return std::format(L"{:.6g}", value); }

Rect text_area(Rect bounds) { return {.x = bounds.x + 6.0F, .y = bounds.y, .width = bounds.width - 12.0F, .height = bounds.height}; }

void caption(DrawList& out, Rect bounds, std::wstring_view value, Color color) {
    if (!bounds.empty() && !value.empty()) {
        out.push_clip(bounds);
        out.text(bounds, value, 13.0F, color, false, Font::Interface, TextOverflow::Ellipsis);
        out.pop_clip();
    }
}

void surface(DrawList& out, Rect bounds, Color color) {
    out.rectangle(bounds, color, std::min(9.0F, std::min(bounds.width, bounds.height) * .28F), transparent);
}
} // namespace

Widget control_widget(std::string id, Role role, Rect placement, std::wstring label) {
    Widget widget;
    widget.id = std::move(id);
    widget.role = role;
    widget.placement = placement;
    widget.label = std::move(label);
    return widget;
}

ButtonInsets style_button(Widget& widget, Theme const& theme, ButtonStyle style) {
    bool const         toggle = widget.role == Role::Toggle && (widget.value == L"On" || widget.value == L"Off");
    ButtonInsets const insets{style.icon ? 32.F : 10.F, style.disclosure ? 24.F : toggle ? 43.F : 6.F};
    widget.on_paint = [theme, style, toggle, insets](Widget const& self, DrawList& out) {
        auto const b = self.bounds;
        bool const pressed = self.captured && self.hovered;
        auto const foreground = !self.enabled ? rgb(0x777f9d) : style.active && !pressed ? theme.canvas : theme.text;
        if (style.active || self.hovered || self.focused || (!style.quiet && self.enabled)) {
            auto const fill = pressed ? theme.chrome : style.active ? theme.accent : self.hovered ? theme.selection : theme.field;
            auto const stroke = self.focused                   ? (style.active ? theme.text : theme.accent)
                                : style.quiet && !style.active ? transparent
                                                               : theme.border;
            out.rectangle(b, fill, 7.F, stroke);
        }
        if (style.icon) {
            Rect const area = style.icon_only ? b : Rect{b.x + 5.F, b.y, 25.F, b.height};
            out.text(area, std::wstring_view(&style.icon, 1), 16.F, foreground, false, Font::Symbol);
        }
        if (style.icon_only) {
            return;
        }
        if (style.disclosure) {
            out.text({b.right() - 22.F, b.y, 18.F, b.height}, std::wstring_view(&style.disclosure, 1), 10.F, foreground, false,
                     Font::Symbol);
        }
        if (toggle) {
            bool const checked = self.value == L"On";
            Rect const track{b.right() - 37.F, b.y + (b.height - 13.F) * .5F, 27.F, 13.F};
            out.rectangle(track, checked && self.enabled ? theme.selection : theme.canvas, 6.F,
                          checked && self.enabled ? theme.accent : theme.border);
            out.rectangle({track.x + (checked ? 14.F : 3.F), track.y + 2.F, 9.F, 9.F}, foreground, 5.F);
        }
        caption(out, {b.x + insets.left, b.y, b.width - insets.left - insets.right, b.height}, self.label, foreground);
    };
    return insets;
}

Controls::Controls(Tree& tree, Theme theme, Invalidate invalidate, Clipboard clipboard)
    : tree_(tree), theme_(theme), invalidate_(std::move(invalidate)), clipboard_(std::move(clipboard)) {}

Controls::Edit::Edit(std::string name, std::wstring value, SetText apply)
    : TextEdit(value), id(std::move(name)), original(std::move(value)), commit(std::move(apply)) {}

void Controls::finish_edit(bool const discard) {
    if (!edit_) {
        return;
    }
    auto previous = std::exchange(edit_, std::nullopt);
    if (!discard && previous->commit != nullptr && previous->text != previous->original) {
        previous->commit(std::move(previous->text));
    }
    invalidate_(true);
}

void Controls::flush_edit() {
    if (edit_) {
        finish_edit(false);
        tree_.focus({});
    }
}

void Controls::bind_text(Widget& item, std::wstring value, SetText commit, bool live_edit) {
    item.role = Role::TextField;
    item.value = edit_ && edit_->id == item.id ? edit_->text : value;
    item.focusable = true;
    item.actions = {ui::Action::Focus, ui::Action::SetValue};
    item.on_paint = [this](Widget const& self, DrawList& out) {
        out.rectangle(self.bounds, theme_.field, 7.0F, self.focused ? theme_.accent : theme_.border);
        auto const  b = text_area(self.bounds);
        auto const* current = edit_ && edit_->id == self.id ? &*edit_ : nullptr;
        if (current && !b.empty()) {
            current->paint(out, b, theme_.text, theme_.selection, theme_.accent);
        } else {
            caption(out, b, self.value.empty() ? self.label : self.value, self.value.empty() || !self.enabled ? theme_.muted : theme_.text);
        }
    };
    item.on_input = [this, value = std::move(value), commit, live_edit](Widget& self, InputEvent const& event) {
        auto const b = text_area(self.bounds);
        if (event.type == InputType::FocusGained || (event.type == InputType::PointerDown && event.button == PointerButton::Left)) {
            if (!edit_ || edit_->id != self.id) {
                finish_edit(false);
                edit_.emplace(self.id, value, live_edit ? SetText{} : commit);
            }
            if (event.type == InputType::PointerDown && edit_->composition.empty()) {
                ui::TextLine const line(edit_->text, b.height);
                edit_->caret = line.hit(event.position.x - b.x + edit_->scroll, event.position.y - b.y);
                if (!event.shift) {
                    edit_->anchor = edit_->caret;
                }
                if (event.clicks > 1U && !edit_->text.empty()) {
                    auto       first = std::min(edit_->caret, edit_->text.size() - 1ULL);
                    auto       last = first + 1ULL;
                    bool const word = std::iswalnum(edit_->text[first]) || edit_->text[first] == L'_';
                    auto const same_word_class = [word](wchar_t c) { return (std::iswalnum(c) || c == L'_') == word; };
                    while (first && same_word_class(edit_->text[first - 1ULL])) {
                        --first;
                    }
                    while (last < edit_->text.size() && same_word_class(edit_->text[last])) {
                        ++last;
                    }
                    edit_->anchor = first;
                    edit_->caret = last;
                }
                edit_->reveal(b);
                invalidate_(false);
                return event.clicks > 1U ? InputReply::Handled : InputReply::Capture;
            }
            edit_->reveal(b);
            invalidate_(false);
            return InputReply::Handled;
        }
        if (!edit_ || edit_->id != self.id) {
            return InputReply::Ignored;
        }
        if (event.type == InputType::FocusLost) {
            finish_edit(false);
            return InputReply::Handled;
        }
        auto& entry = *edit_;
        if (event.type == InputType::PointerUp && self.captured) {
            return InputReply::Release;
        }
        if (event.type == InputType::PointerMove && self.captured && entry.composition.empty()) {
            ui::TextLine const line(entry.text, b.height);
            entry.caret = line.hit(event.position.x - b.x + entry.scroll, event.position.y - b.y);
            entry.reveal(b);
            invalidate_(false);
            return InputReply::Handled;
        }
        bool changed = false;
        if (event.type == InputType::CompositionUpdate) {
            entry.composition = event.text;
            entry.composition_caret = event.composition_caret;
        } else if (event.type == InputType::CompositionEnd) {
            entry.composition.clear();
        } else if (event.type == InputType::CompositionCommit ||
                   (event.type == InputType::Text && (!event.text.empty() || event.character >= L' '))) {
            entry.composition.clear();
            entry.checkpoint();
            entry.replace(event.type == InputType::CompositionCommit || !event.text.empty() ? event.text
                                                                                            : std::wstring_view(&event.character, 1ULL));
            changed = true;
        } else if (event.type == InputType::KeyDown) {
            switch (event.key) {
                case enter:
                    finish_edit(false);
                    tree_.focus({});
                    return InputReply::Handled;
                case escape:
                    if (live_edit) {
                        commit(entry.original);
                    }
                    finish_edit(true);
                    tree_.focus({});
                    return InputReply::Handled;
                case left:
                    entry.caret = !event.shift && entry.caret != entry.anchor ? std::min(entry.caret, entry.anchor)
                                                                              : ui::TextLine(entry.text, b.height).previous(entry.caret);
                    if (!event.shift) {
                        entry.anchor = entry.caret;
                    }
                    break;
                case right:
                    entry.caret = !event.shift && entry.caret != entry.anchor ? std::max(entry.caret, entry.anchor)
                                                                              : ui::TextLine(entry.text, b.height).next(entry.caret);
                    if (!event.shift) {
                        entry.anchor = entry.caret;
                    }
                    break;
                case home:
                    entry.caret = 0ULL;
                    if (!event.shift) {
                        entry.anchor = entry.caret;
                    }
                    break;
                case end_key:
                    entry.caret = entry.text.size();
                    if (!event.shift) {
                        entry.anchor = entry.caret;
                    }
                    break;
                case 'A':
                    if (!event.control) {
                        return InputReply::Ignored;
                    }
                    entry.anchor = 0ULL;
                    entry.caret = entry.text.size();
                    break;
                case 'C':
                case 'X': {
                    if (!event.control) {
                        return InputReply::Ignored;
                    }
                    auto const first = std::min(entry.anchor, entry.caret);
                    auto const last = std::max(entry.anchor, entry.caret);
                    if (last > first && clipboard_.write && clipboard_.write(std::wstring_view(entry.text).substr(first, last - first)) &&
                        event.key == 'X') {
                        entry.checkpoint();
                        entry.replace({});
                        changed = true;
                    }
                    break;
                }
                case 'V': {
                    if (!event.control) {
                        return InputReply::Ignored;
                    }
                    auto pasted = clipboard_.read ? clipboard_.read() : std::wstring{};
                    std::erase_if(pasted, [](wchar_t c) { return c == L'\r' || c == L'\n' || c == L'\t'; });
                    if (!pasted.empty()) {
                        entry.checkpoint();
                        entry.replace(pasted);
                        changed = true;
                    }
                    break;
                }
                case 'Z':
                case 'Y': {
                    if (!event.control) {
                        return InputReply::Ignored;
                    }
                    changed = entry.restore(event.key == 'Y' || event.shift);
                    break;
                }
                case backspace:
                    if (entry.anchor == entry.caret && !entry.caret) {
                        return InputReply::Handled;
                    }
                    entry.checkpoint();
                    if (entry.anchor == entry.caret) {
                        entry.anchor = ui::TextLine(entry.text, b.height).previous(entry.caret);
                    }
                    entry.replace({});
                    changed = true;
                    break;
                case delete_key:
                    if (entry.anchor == entry.caret && entry.caret == entry.text.size()) {
                        return InputReply::Handled;
                    }
                    entry.checkpoint();
                    if (entry.anchor == entry.caret) {
                        entry.anchor = ui::TextLine(entry.text, b.height).next(entry.caret);
                    }
                    entry.replace({});
                    changed = true;
                    break;
                default:
                    return InputReply::Ignored;
            }
        } else {
            return InputReply::Ignored;
        }
        entry.reveal(b);
        self.value = entry.text;
        if (changed && live_edit) {
            commit(entry.text);
        }
        invalidate_(false);
        return InputReply::Handled;
    };
    item.on_action = [this, commit = std::move(commit)](Widget& self, ui::Action action, std::wstring_view const value) {
        if (action != ui::Action::SetValue) {
            return false;
        }
        if (edit_ && edit_->id == self.id) {
            finish_edit(true);
            tree_.focus({});
        }
        commit(std::wstring(value));
        return true;
    };
}

void Controls::bind_slider(Widget& item, float value, SetNumber commit) {
    item.role = Role::Slider;
    item.value = number(slide_ && slide_->id == item.id ? slide_->pending : value);
    item.focusable = true;
    item.actions = {ui::Action::Focus, ui::Action::SetValue, ui::Action::Increment, ui::Action::Decrement};
    item.on_paint = [this, value](Widget const& self, DrawList& out) {
        auto const b = self.bounds;
        auto const f = std::clamp(slide_ && slide_->id == self.id ? slide_->pending : value, 0.0F, 1.0F);
        auto const y = b.y + b.height * .5F;
        surface(out, {.x = b.x + 5.0F, .y = y - 2.0F, .width = b.width - 10.0F, .height = 4.0F}, theme_.border);
        surface(out, {.x = b.x + 5.0F, .y = y - 2.0F, .width = (b.width - 10.0F) * f, .height = 4.0F}, theme_.accent);
        out.rectangle({.x = b.x + (b.width - 10.0F) * f, .y = y - 5.0F, .width = 10.0F, .height = 10.0F},
                      self.enabled ? theme_.text : theme_.muted, 5.0F,
                      self.focused   ? theme_.text
                      : self.enabled ? theme_.accent
                                     : theme_.border);
    };
    item.on_input = [this, value, commit](Widget& self, InputEvent const& event) {
        auto const relative = [&] {
            auto const b = self.bounds;
            return std::round(std::clamp((event.position.x - b.x - 5.0F) / std::max(1.0F, b.width - 10.0F), 0.0F, 1.0F) * 100.0F) * .01F;
        };
        if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
            slide_ = SliderEdit{.id = self.id, .pending = relative()};
            invalidate_(true);
            return InputReply::Capture;
        }
        if (slide_ && slide_->id == self.id) {
            if (event.type == InputType::PointerMove) {
                slide_->pending = relative();
                invalidate_(true);
                return InputReply::Handled;
            }
            if (event.type == InputType::PointerUp && event.button == PointerButton::Left) {
                auto const pending = slide_->pending;
                slide_.reset();
                if (std::abs(pending - value) > .0001F) {
                    commit(pending);
                }
                invalidate_(true);
                return InputReply::Release;
            }
            if (event.type == InputType::PointerCancel || (event.type == InputType::KeyDown && event.key == escape)) {
                slide_.reset();
                invalidate_(true);
                return InputReply::Release;
            }
        }
        if (event.type == InputType::KeyDown && (event.key == left || event.key == right)) {
            commit(std::clamp(value + (event.key == left ? -.01F : .01F), 0.0F, 1.0F));
            return InputReply::Handled;
        }
        return InputReply::Ignored;
    };
    item.on_action = [value, commit = std::move(commit)](Widget&, ui::Action action, std::wstring_view const input) {
        if (action == ui::Action::Increment || action == ui::Action::Decrement) {
            commit(std::clamp(value + (action == ui::Action::Increment ? .01F : -.01F), 0.0F, 1.0F));
            return true;
        }
        if (action != ui::Action::SetValue) {
            return false;
        }
        auto const str = std::wstring(input);
        wchar_t*   end = nullptr;
        auto const amount = std::wcstof(str.c_str(), &end);
        if (end == str.c_str() || *end || !std::isfinite(amount) || amount < 0.0F || amount > 1.0F) {
            return false;
        }
        commit(amount);
        return true;
    };
}

void Controls::add_scrollbar(Widget& parent, std::string id, Rect b, float& offset, float content_height) {
    if (b.empty() || !std::isfinite(b.height) || !std::isfinite(content_height) || content_height <= b.height) {
        return;
    }
    auto const maximum = content_height - b.height;
    auto const thumb = std::clamp(b.height * b.height / content_height, std::min(14.0F, b.height), b.height);
    auto       item = control_widget(std::move(id), Role::ScrollBar, b, L"Scroll");
    item.value = number(offset);
    item.actions = {ui::Action::Increment, ui::Action::Decrement, ui::Action::SetValue};
    item.on_paint = [this, thumb, maximum, &offset](Widget const& self, DrawList& out) {
        auto const bounds = self.bounds;
        surface(out, bounds, theme_.canvas);
        surface(out,
                {.x = bounds.x + 2.0F,
                 .y = bounds.y + (bounds.height - thumb) * offset / maximum,
                 .width = bounds.width - 4.0F,
                 .height = thumb},
                self.hovered || self.captured ? theme_.accent : theme_.selection);
    };
    item.on_input = [this, &offset, thumb, maximum](Widget& self, InputEvent const& event) {
        auto const track = [&] {
            auto const bounds = self.bounds;
            offset = maximum * std::clamp((event.position.y - bounds.y - thumb / 2.0F) / std::max(1.0F, bounds.height - thumb), 0.0F, 1.0F);
            invalidate_(true);
        };
        if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
            track();
            return InputReply::Capture;
        }
        if (self.captured && event.type == InputType::PointerMove) {
            track();
            return InputReply::Handled;
        }
        if (self.captured && event.type == InputType::PointerUp) {
            return InputReply::Release;
        }
        if (event.type == InputType::Wheel) {
            offset = std::clamp(offset - event.wheel * scroll_step, 0.0F, maximum);
            invalidate_(true);
            return InputReply::Handled;
        }
        return InputReply::Ignored;
    };
    item.on_action = [this, &offset, maximum](Widget&, ui::Action action, std::wstring_view const value) {
        float next = offset;
        if (action == ui::Action::Increment) {
            next += scroll_step;
        } else if (action == ui::Action::Decrement) {
            next -= scroll_step;
        } else if (action == ui::Action::SetValue) {
            auto const input = std::wstring(value);
            wchar_t*   end = nullptr;
            next = std::wcstof(input.c_str(), &end);
            if (end == input.c_str() || *end || !std::isfinite(next)) {
                return false;
            }
        } else {
            return false;
        }
        offset = std::clamp(next, 0.0F, maximum);
        invalidate_(true);
        return true;
    };
    parent.add(std::move(item));
}

bool Controls::editing(std::string_view id) const { return edit_ && edit_->id == id; }

std::optional<Rect> Controls::text_caret() const {
    auto const* focus = tree_.focused();
    if (!focus || !editing(focus->id)) {
        return std::nullopt;
    }
    return edit_->caret_bounds(text_area(focus->bounds));
}

void Controls::bind_scroll_region(Widget& item, float& offset, float content_height) {
    auto const maximum = std::max(0.0F, content_height - item.placement.height);
    offset = std::clamp(offset, 0.0F, maximum);
    item.clip_children = true;
    item.on_input = [this, &offset, maximum](Widget&, InputEvent const& event) {
        if (event.type != InputType::Wheel) {
            return InputReply::Ignored;
        }
        offset = std::clamp(offset - event.wheel * scroll_step, 0.0F, maximum);
        invalidate_(true);
        return InputReply::Handled;
    };
}

void Controls::layout_scroll_content(Widget& item, float& offset, float content_height) {
    bind_scroll_region(item, offset, content_height);
    for (auto& child : item.children) {
        child->placement.y -= offset;
    }
}
} // namespace tajs::ui
