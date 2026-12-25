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

std::optional<double> parse_number(std::wstring_view value) {
    std::wstring const text(value);
    wchar_t*           end = nullptr;
    auto const         parsed = std::wcstod(text.c_str(), &end);
    return end != text.c_str() && *end == L'\0' && std::isfinite(parsed) ? std::optional(parsed) : std::nullopt;
}

void caption(DrawList& out, Rect bounds, std::wstring_view value, Color color, StyleRef const& style) {
    if (!bounds.empty() && !value.empty() && style) {
        out.push_clip(bounds);
        out.text(bounds, value, style, color, TextOverflow::Ellipsis);
        out.pop_clip();
    }
}

void surface(DrawList& out, Rect bounds, Color color) {
    out.rectangle(bounds, color, std::min(9.0F, std::min(bounds.width, bounds.height) * .28F), transparent);
}

bool compatible_target(std::string_view saved_target, std::string_view item_target) noexcept {
    return (saved_target.empty() && item_target.empty()) || saved_target == item_target;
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

ButtonInsets style_button(Widget& widget, UiStyle const& style, ButtonStyle options) {
    bool const   toggle = widget.role == Role::Toggle && (widget.semantics.toggle || widget.value == L"On" || widget.value == L"Off");
    float const  inset_x = style.field_inset_x();
    ButtonInsets insets{options.icon ? 32.F : std::max(6.F, inset_x + 4.F), options.disclosure ? 24.F : toggle ? 43.F : inset_x};
    auto const   text_style = style.role(TextRole::Control);
    auto const   theme = style.theme;
    widget.text_style = text_style;
    if (!widget.on_measure && !options.icon_only) {
        float const min_h = style.control_height();
        widget.on_measure = [text_style, insets, min_h](Widget const& self, Size) -> Size {
            float const text_w = self.label.empty() ? 0.F : std::ceil(TextLine(self.label, min_h, text_style).width());
            return {.width = insets.left + text_w + insets.right, .height = min_h};
        };
    }
    widget.on_paint = [theme, options, toggle, insets, text_style](Widget const& self, DrawList& out) {
        auto const b = self.bounds;
        bool const pressed = self.captured && self.hovered;
        auto const foreground = !self.effectively_enabled ? theme.disabled_text : options.active && !pressed ? theme.canvas : theme.text;
        if (options.active || self.hovered || self.focused || (!options.quiet && self.effectively_enabled)) {
            auto const fill = pressed ? theme.chrome : options.active ? theme.accent : self.hovered ? theme.selection : theme.field;
            auto const stroke = self.focused                       ? (options.active ? theme.text : theme.focus)
                                : options.quiet && !options.active ? transparent
                                                                   : theme.border;
            out.rectangle(b, fill, theme.control_radius, stroke);
        }
        if (options.icon) {
            Rect const area = options.icon_only ? b : Rect{b.x + 5.F, b.y, 25.F, b.height};
            out.symbol(area, options.icon, 16.F, foreground, options.icon_only ? std::wstring_view(self.label) : std::wstring_view{});
        }
        if (options.icon_only) {
            return;
        }
        if (options.disclosure) {
            out.symbol({b.right() - 22.F, b.y, 18.F, b.height}, options.disclosure, 10.F, foreground);
        }
        if (toggle) {
            bool const checked = self.value == L"On" || self.semantics.toggle == ToggleState::On;
            bool const mixed = self.semantics.toggle == ToggleState::Mixed;
            Rect const track{b.right() - 37.F, b.y + (b.height - 13.F) * .5F, 27.F, 13.F};
            out.rectangle(track, (checked || mixed) && self.effectively_enabled ? theme.selection : theme.canvas, 6.F,
                          (checked || mixed) && self.effectively_enabled ? theme.accent : theme.border);
            out.rectangle({track.x + (checked ? 14.F : mixed ? 9.F : 3.F), track.y + 2.F, 9.F, 9.F}, foreground, 5.F);
        }
        caption(out, {b.x + insets.left, b.y, std::max(0.F, b.width - insets.left - insets.right), b.height}, self.label, foreground,
                text_style);
    };
    return insets;
}

Controls::Controls(Tree& tree, std::shared_ptr<UiStyle const> style, Invalidate invalidate, Clipboard clipboard)
    : tree_(tree), style_(style ? std::move(style) : default_ui_style()), invalidate_(std::move(invalidate)),
      clipboard_(std::move(clipboard)) {}

void Controls::set_style(std::shared_ptr<UiStyle const> style) {
    if (style) {
        style_ = std::move(style);
    }
}

Controls::Edit::Edit(std::string name, std::string target, std::wstring value, SetText apply, EditPolicy options)
    : TextEdit(value), id(std::move(name)), target_id(std::move(target)), original(std::move(value)), commit(std::move(apply)),
      policy(std::move(options)) {}

bool Controls::matches_edit(Widget const& item) const noexcept {
    return edit_ && edit_->id == item.id && compatible_target(edit_->target_id, item.target_id);
}

void Controls::finish_edit(bool const discard) {
    if (!edit_) {
        return;
    }
    auto       previous = std::exchange(edit_, std::nullopt);
    bool const valid = !previous->policy.validate || previous->policy.validate(previous->text);
    if (!discard && valid && !previous->policy.live && previous->commit && previous->text != previous->original) {
        previous->commit(std::move(previous->text));
    } else if (discard || !valid) {
        if (previous->policy.live && previous->commit && previous->text != previous->original) {
            previous->commit(previous->original);
        }
        if (previous->policy.cancel) {
            previous->policy.cancel();
        }
    }
    invalidate_(true);
}

void Controls::flush_edit() {
    if (edit_) {
        finish_edit(false);
        tree_.focus({});
    }
}

void Controls::bind_text(Widget& item, std::wstring value, SetText commit, bool live_edit, std::shared_ptr<UiStyle const> style_override) {
    EditPolicy policy{};
    policy.live = live_edit;
    bind_text(item, std::move(value), std::move(commit), std::move(policy), std::move(style_override));
}

void Controls::bind_text(Widget& item, std::wstring value, SetText commit, EditPolicy policy,
                         std::shared_ptr<UiStyle const> style_override) {
    if (edit_ && edit_->id == item.id && !compatible_target(edit_->target_id, item.target_id)) {
        finish_edit(true);
    }
    auto const bound_style = style_override ? std::move(style_override) : (item.style ? item.style : style_);
    auto const text_style = item.text_style ? item.text_style : bound_style->role(TextRole::Control);
    item.style = bound_style;
    item.text_style = text_style;
    item.role = Role::TextField;
    item.value = matches_edit(item) ? edit_->text : value;
    item.focusable = true;
    item.actions = {ui::Action::Focus, ui::Action::SelectText, ui::Action::RevealText};
    if (commit) {
        item.actions.push_back(ui::Action::SetValue);
    }
    item.cursor = Cursor::Text;
    if (!item.on_measure) {
        float const min_h = bound_style->inspector_row_height();
        float const inset_w = 2.F * bound_style->field_inset_x();
        item.on_measure = [min_h, inset_w](Widget const&, Size) -> Size { return {.width = inset_w + 48.F, .height = min_h}; };
    }
    item.on_arrange = [this, bound_style, text_style](Widget& self) {
        if (matches_edit(self)) {
            edit_->reveal(bound_style->field_interior(self.bounds), text_style);
        }
    };
    item.on_inspect = [this, bound_style, text_style, read_only = !commit](Widget const& self, Semantics& state, std::wstring& result) {
        auto const* current = matches_edit(self) ? &*edit_ : nullptr;
        auto const  interior = bound_style->field_interior(self.bounds);
        auto const  clipped = intersect(interior, self.visible_bounds);
        auto const  scroll = current ? current->scroll : 0.F;
        if (current) {
            // Expose committed value text; preedit maps through TextGeometrySnapshot without pretending to be committed.
            result = current->text;
        }
        std::wstring const& logical = current ? current->text : self.value;
        std::wstring const  shown = current ? current->display() : self.value;
        std::size_t const   rep_first = current ? current->first() : 0ULL;
        std::size_t const   rep_last = current ? current->last() : 0ULL;
        std::size_t const   preedit_len = current ? current->composition.size() : 0ULL;
        auto geometry = make_text_geometry_snapshot(logical, shown, rep_first, rep_last, preedit_len, interior, clipped, scroll, text_style,
                                                    current != nullptr);
        state.text = TextSemantics{.anchor = current ? current->anchor : 0ULL,
                                   .caret = current ? current->caret : 0ULL,
                                   .interior = interior,
                                   .clipped = clipped,
                                   .scroll = scroll,
                                   .style = text_style,
                                   .geometry = std::move(geometry),
                                   .read_only = read_only};
    };
    item.on_paint = [this, bound_style, text_style](Widget const& self, DrawList& out) {
        auto const& theme = bound_style->theme;
        auto const  b = bound_style->field_interior(self.bounds);
        auto const* current = matches_edit(self) ? &*edit_ : nullptr;
        bool const  invalid = current && current->policy.validate && !current->policy.validate(current->text);
        out.rectangle(self.bounds, theme.field, theme.control_radius, invalid ? theme.warning : self.focused ? theme.focus : theme.border);
        if (current && !b.empty()) {
            current->paint(out, b, text_style, theme.text, theme.selection, theme.focus);
        } else {
            caption(out, b, self.value.empty() ? self.label : self.value,
                    self.value.empty() || !self.effectively_enabled ? theme.muted : theme.text, text_style);
        }
    };
    item.on_input = [this, bound_style, text_style, value = std::move(value), commit, policy](Widget& self, InputEvent const& event) {
        auto const b = bound_style->field_interior(self.bounds);
        if (event.type == InputType::FocusGained || (event.type == InputType::PointerDown && event.button == PointerButton::Left)) {
            if (!matches_edit(self)) {
                finish_edit(false);
                edit_.emplace(self.id, self.target_id, value, commit, policy);
            }
            if (event.type == InputType::PointerDown) {
                if (edit_->composition.empty()) {
                    ui::TextLine const line(edit_->text, b.height, text_style);
                    edit_->caret = line.hit(event.position.x - b.x + edit_->scroll, event.position.y - b.y);
                    if (!event.shift) {
                        edit_->anchor = edit_->caret;
                    }
                    if (event.clicks > 1U && !edit_->text.empty()) {
                        auto       first = clamp_utf16_boundary(edit_->text, std::min(edit_->caret, edit_->text.size() - 1ULL));
                        bool const pair = first + 1ULL < edit_->text.size() && edit_->text[first] >= 0xD800 &&
                                          edit_->text[first] <= 0xDBFF && edit_->text[first + 1ULL] >= 0xDC00 &&
                                          edit_->text[first + 1ULL] <= 0xDFFF;
                        auto       last = first + (pair ? 2ULL : 1ULL);
                        bool const word = !pair && (std::iswalnum(edit_->text[first]) != 0 || edit_->text[first] == L'_');
                        auto const same_word_class = [word](wchar_t c) { return (std::iswalnum(c) != 0 || c == L'_') == word; };
                        while (first > 0ULL && edit_->text[first - 1ULL] < 0xD800 && same_word_class(edit_->text[first - 1ULL])) {
                            --first;
                        }
                        while (last < edit_->text.size() && edit_->text[last] < 0xD800 && same_word_class(edit_->text[last])) {
                            ++last;
                        }
                        edit_->anchor = clamp_utf16_boundary(edit_->text, first);
                        edit_->caret = clamp_utf16_boundary(edit_->text, last);
                    }
                } else {
                    ui::TextLine const line(edit_->display(), b.height, text_style);
                    auto const         disp_hit = line.hit(event.position.x - b.x + edit_->scroll, event.position.y - b.y);
                    auto const         start = edit_->first();
                    if (disp_hit >= start && disp_hit <= start + edit_->composition.size()) {
                        edit_->composition_caret = disp_hit - start;
                    }
                }
                edit_->reveal(b, text_style);
                invalidate_(false);
                return event.clicks > 1U ? InputReply::Handled : InputReply::Capture;
            }
            edit_->reveal(b, text_style);
            invalidate_(false);
            return InputReply::Handled;
        }
        if (!matches_edit(self)) {
            return InputReply::Ignored;
        }
        if (event.type == InputType::FocusLost) {
            finish_edit(event.canceled || !policy.commit_on_blur);
            return InputReply::Handled;
        }
        auto& entry = *edit_;
        if (event.type == InputType::PointerUp && self.captured) {
            return InputReply::Release;
        }
        if (event.type == InputType::PointerMove && self.captured && entry.composition.empty()) {
            ui::TextLine const line(entry.text, b.height, text_style);
            entry.caret = line.hit(event.position.x - b.x + entry.scroll, event.position.y - b.y);
            entry.reveal(b, text_style);
            invalidate_(false);
            return InputReply::Handled;
        }
        bool changed = false;
        if (!commit &&
            (event.type == InputType::Text || event.type == InputType::CompositionUpdate || event.type == InputType::CompositionCommit)) {
            return InputReply::Handled;
        }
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
                    if (policy.validate && !policy.validate(entry.text)) {
                        invalidate_(false);
                        return InputReply::Handled;
                    }
                    finish_edit(false);
                    tree_.focus({});
                    return InputReply::Handled;
                case escape:
                    finish_edit(true);
                    tree_.focus({});
                    return InputReply::Handled;
                case left:
                    entry.caret = !event.shift && entry.caret != entry.anchor
                                      ? std::min(entry.caret, entry.anchor)
                                      : ui::TextLine(entry.text, b.height, text_style).previous(entry.caret);
                    if (!event.shift) {
                        entry.anchor = entry.caret;
                    }
                    break;
                case right:
                    entry.caret = !event.shift && entry.caret != entry.anchor
                                      ? std::max(entry.caret, entry.anchor)
                                      : ui::TextLine(entry.text, b.height, text_style).next(entry.caret);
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
                    auto const first = clamp_utf16_boundary(entry.text, std::min(entry.anchor, entry.caret));
                    auto const last = clamp_utf16_boundary(entry.text, std::max(entry.anchor, entry.caret));
                    if (last > first && clipboard_.write && clipboard_.write(std::wstring_view(entry.text).substr(first, last - first)) &&
                        event.key == 'X' && commit) {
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
                    auto pasted = commit && clipboard_.read ? clipboard_.read() : std::wstring{};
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
                    changed = commit && entry.restore(event.key == 'Y' || event.shift);
                    break;
                }
                case backspace:
                    if (!commit || (entry.anchor == entry.caret && !entry.caret)) {
                        return InputReply::Handled;
                    }
                    entry.checkpoint();
                    if (entry.anchor == entry.caret) {
                        entry.anchor = ui::TextLine(entry.text, b.height, text_style).previous(entry.caret);
                    }
                    entry.replace({});
                    changed = true;
                    break;
                case delete_key:
                    if (!commit || (entry.anchor == entry.caret && entry.caret == entry.text.size())) {
                        return InputReply::Handled;
                    }
                    entry.checkpoint();
                    if (entry.anchor == entry.caret) {
                        entry.anchor = ui::TextLine(entry.text, b.height, text_style).next(entry.caret);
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
        entry.reveal(b, text_style);
        self.value = entry.text;
        if (changed && (!policy.validate || policy.validate(entry.text))) {
            if (policy.preview) {
                policy.preview(entry.text);
            }
            if (policy.live && commit) {
                commit(entry.text);
            }
        }
        invalidate_(false);
        return InputReply::Handled;
    };
    item.on_action = [this, bound_style, text_style, commit = std::move(commit), policy = std::move(policy)](Widget& self, Action action,
                                                                                                             std::wstring_view value) {
        if (action == Action::SelectText || action == Action::RevealText) {
            auto const positions = semantic_pair(value);
            if (!positions || positions->x < 0.F || positions->y < 0.F || !tree_.focus(self.id) || !matches_edit(self)) {
                return false;
            }
            auto const size = static_cast<float>(edit_->text.size());
            auto const old_anchor = edit_->anchor;
            auto const old_caret = edit_->caret;
            edit_->anchor = clamp_utf16_boundary(edit_->text, static_cast<std::size_t>(std::min(positions->x, size)));
            edit_->caret = clamp_utf16_boundary(edit_->text, static_cast<std::size_t>(std::min(positions->y, size)));
            edit_->reveal(bound_style->field_interior(self.bounds), text_style);
            if (action == Action::RevealText) {
                edit_->anchor = old_anchor;
                edit_->caret = old_caret;
            }
            invalidate_(false);
            return true;
        }
        if (action != Action::SetValue || !commit || (policy.validate && !policy.validate(value))) {
            return false;
        }
        if (matches_edit(self)) {
            edit_.reset();
            tree_.focus({});
        }
        commit(std::wstring(value));
        return true;
    };
}

void Controls::bind_numeric(Widget& item, std::wstring value, NumericOptions options, SetText commit,
                            std::function<void(std::optional<std::wstring>)> preview, std::shared_ptr<UiStyle const> style_override) {
    if (number_ && number_->id == item.id && !compatible_target(number_->target_id, item.target_id)) {
        if (number_->active && preview) {
            preview(std::nullopt);
        }
        number_.reset();
    }
    auto       parse = options.parse ? options.parse : parse_number;
    auto const original = options.initial ? *options.initial : parse(value).value_or(0.0);
    EditPolicy policy{};
    policy.validate = [parse, minimum = options.minimum, maximum = options.maximum](std::wstring_view text) {
        auto const parsed = parse(text);
        return parsed && *parsed >= minimum && *parsed <= maximum;
    };
    auto format =
        options.format ? options.format : std::function<std::wstring(double)>([](double next) { return std::format(L"{:.9g}", next); });
    if (number_ && number_->id == item.id && compatible_target(number_->target_id, item.target_id) && number_->active) {
        value = format(number_->pending);
    }
    bind_text(item, std::move(value), commit, std::move(policy), std::move(style_override));
    auto inspect = std::move(item.on_inspect);
    item.on_inspect = [this, inspect = std::move(inspect), options, original, parse](Widget const& self, Semantics& state,
                                                                                     std::wstring& text) {
        inspect(self, state, text);
        auto const value = parse(text);
        state.range = RangeSemantics{.value = value ? std::clamp(*value, options.minimum, options.maximum) : original,
                                     .minimum = options.minimum,
                                     .maximum = options.maximum,
                                     .small_change = options.step,
                                     .large_change = options.step * 10,
                                     .read_only = state.text->read_only};
        if (number_ && number_->id == self.id && compatible_target(number_->target_id, self.target_id) && number_->active) {
            state.range->value = number_->pending;
        }
    };
    if (!commit) {
        return;
    }
    item.semantics.help = L"Drag horizontally to adjust. Hold Shift for fine adjustment. Double-click to select text.";
    auto       input = std::move(item.on_input);
    auto const id = item.id;
    item.on_input = [this, input = std::move(input), options, original, commit = std::move(commit), preview = std::move(preview), format,
                     id](Widget& self, InputEvent const& event) {
        if (event.type == InputType::PointerDown && event.button == PointerButton::Left && event.clicks == 1) {
            number_ =
                NumericEdit{.id = id, .target_id = self.target_id, .last_x = event.position.x, .initial = original, .pending = original};
        } else if (number_ && number_->id == id && compatible_target(number_->target_id, self.target_id) && self.captured) {
            if (event.type == InputType::PointerMove) {
                auto const delta = event.position.x - number_->last_x;
                if (number_->active || std::abs(delta) >= options.threshold) {
                    if (!number_->active) {
                        finish_edit(true);
                        number_->active = true;
                    }
                    number_->last_x = event.position.x;
                    number_->pending =
                        std::clamp(number_->pending + delta * options.step * (event.shift ? .1 : 1.), options.minimum, options.maximum);
                    self.value = format(number_->pending);
                    self.cursor = Cursor::ResizeHorizontal;
                    if (preview) {
                        preview(self.value);
                    }
                    invalidate_(true);
                    return InputReply::Handled;
                }
            }
            bool const released = event.type == InputType::PointerUp && event.button == PointerButton::Left;
            if (released || event.type == InputType::PointerCancel) {
                auto const edit = std::exchange(number_, std::nullopt);
                if (edit->active) {
                    if (preview) {
                        preview(std::nullopt);
                    }
                    if (released && edit->pending != edit->initial) {
                        commit(format(edit->pending));
                    }
                    self.cursor = Cursor::Text;
                    tree_.focus({});
                    invalidate_(true);
                    return InputReply::Release;
                }
            }
        }
        return input(self, event);
    };
    if (number_ && number_->id == item.id && compatible_target(number_->target_id, item.target_id) && number_->active) {
        item.cursor = Cursor::ResizeHorizontal;
    }
}

void Controls::bind_slider(Widget& item, float value, SetNumber commit, std::shared_ptr<UiStyle const> style_override) {
    if (slide_ && slide_->id == item.id && !compatible_target(slide_->target_id, item.target_id)) {
        slide_.reset();
    }
    auto const bound_style = style_override ? std::move(style_override) : (item.style ? item.style : style_);
    item.style = bound_style;
    bool const active_slide = slide_ && slide_->id == item.id && compatible_target(slide_->target_id, item.target_id);
    item.role = Role::Slider;
    item.value = number(active_slide ? slide_->pending : value);
    item.focusable = true;
    item.actions = {ui::Action::Focus, ui::Action::SetValue, ui::Action::Increment, ui::Action::Decrement};
    item.on_inspect = [this, value](Widget const& self, Semantics& state, std::wstring&) {
        bool const current = slide_ && slide_->id == self.id && compatible_target(slide_->target_id, self.target_id);
        state.range = RangeSemantics{.value = current ? slide_->pending : value};
    };
    item.on_paint = [this, bound_style, value](Widget const& self, DrawList& out) {
        auto const& theme = bound_style->theme;
        auto const  b = self.bounds;
        bool const  current = slide_ && slide_->id == self.id && compatible_target(slide_->target_id, self.target_id);
        auto const  f = std::clamp(current ? slide_->pending : value, 0.0F, 1.0F);
        auto const  y = b.y + b.height * .5F;
        surface(out, {.x = b.x + 5.0F, .y = y - 2.0F, .width = b.width - 10.0F, .height = 4.0F}, theme.border);
        surface(out, {.x = b.x + 5.0F, .y = y - 2.0F, .width = (b.width - 10.0F) * f, .height = 4.0F}, theme.accent);
        out.rectangle({.x = b.x + (b.width - 10.0F) * f, .y = y - 5.0F, .width = 10.0F, .height = 10.0F},
                      self.enabled ? theme.text : theme.muted, 5.0F,
                      self.focused   ? theme.text
                      : self.enabled ? theme.accent
                                     : theme.border);
    };
    item.on_input = [this, value, commit](Widget& self, InputEvent const& event) {
        auto const relative = [&] {
            auto const b = self.bounds;
            return std::round(std::clamp((event.position.x - b.x - 5.0F) / std::max(1.0F, b.width - 10.0F), 0.0F, 1.0F) * 100.0F) * .01F;
        };
        if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
            slide_ = SliderEdit{.id = self.id, .target_id = self.target_id, .pending = relative()};
            invalidate_(true);
            return InputReply::Capture;
        }
        if (slide_ && slide_->id == self.id && compatible_target(slide_->target_id, self.target_id)) {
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
        if (event.type == InputType::KeyDown && (event.key == left || event.key == right || event.key == home || event.key == end_key)) {
            auto const next = event.key == home ? 0.F : event.key == end_key ? 1.F : value + (event.key == left ? -.01F : .01F);
            commit(std::clamp(next, 0.0F, 1.0F));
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
    item.focusable = true;
    item.on_inspect = [&offset, maximum, b](Widget const&, Semantics& state, std::wstring& value) {
        state.range = RangeSemantics{.value = offset, .maximum = maximum, .small_change = scroll_step, .large_change = b.height};
        value = number(offset);
    };
    item.on_paint = [bound_style = style_, thumb, maximum, &offset](Widget const& self, DrawList& out) {
        auto const& theme = bound_style->theme;
        auto const  bounds = self.bounds;
        surface(out, bounds, theme.canvas);
        surface(out,
                {.x = bounds.x + 2.0F,
                 .y = bounds.y + (bounds.height - thumb) * offset / maximum,
                 .width = bounds.width - 4.0F,
                 .height = thumb},
                self.hovered || self.captured ? theme.accent : theme.selection);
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
        if (event.type == InputType::KeyDown) {
            float const page = self.bounds.height;
            switch (event.key) {
                case 0x21:
                    offset -= page;
                    break;
                case 0x22:
                    offset += page;
                    break;
                case home:
                    offset = 0.F;
                    break;
                case end_key:
                    offset = maximum;
                    break;
                case 0x26:
                    offset -= scroll_step;
                    break;
                case 0x28:
                    offset += scroll_step;
                    break;
                default:
                    return InputReply::Ignored;
            }
            offset = std::clamp(offset, 0.F, maximum);
            invalidate_(true);
            return InputReply::Handled;
        }
        if (event.type == InputType::Wheel) {
            auto const next = std::clamp(offset - event.wheel * scroll_step, 0.0F, maximum);
            if (next != offset) {
                offset = next;
                invalidate_(true);
                return InputReply::Handled;
            }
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
    if (!focus || !matches_edit(*focus)) {
        return std::nullopt;
    }
    auto const active_style = focus->style ? focus->style : style_;
    auto const text_style = focus->text_style ? focus->text_style : active_style->role(TextRole::Control);
    return edit_->caret_bounds(active_style->field_interior(focus->bounds), text_style);
}

void Controls::bind_scroll_region(Widget& item, float& offset, float content_height) {
    bind_scroll_region(item, offset, content_height, Axis::Vertical);
}

void Controls::bind_scroll_region(Widget& item, float& offset, float content_extent, Axis axis) {
    float const viewport = axis == Axis::Horizontal ? item.placement.width : item.placement.height;
    auto const  maximum = std::max(0.F, content_extent - viewport);
    offset = std::clamp(offset, 0.0F, maximum);
    item.clip_children = true;
    auto apply = [this, &offset, maximum](float value) {
        auto const next = std::clamp(value, 0.F, maximum);
        auto const moved = next - offset;
        if (moved != 0.F) {
            offset = next;
            invalidate_(true);
        }
        return moved;
    };
    auto describe = [axis, &offset, content_extent, viewport] {
        ScrollSemantics scroll;
        auto&           current = axis == Axis::Horizontal ? scroll.horizontal : scroll.vertical;
        current = {offset, content_extent, viewport};
        return scroll;
    };
    item.actions.insert(item.actions.end(), {Action::Scroll, Action::SetScrollPercent});
    item.on_inspect = [describe](Widget const&, Semantics& state, std::wstring&) { state.scroll = describe(); };
    item.on_reveal = [axis, apply, &offset](Widget const& self, Rect target) {
        auto const placement = self.bounds;
        auto const leading = axis == Axis::Horizontal ? target.x - placement.x : target.y - placement.y;
        auto const trailing = axis == Axis::Horizontal ? target.right() - placement.right() : target.bottom() - placement.bottom();
        return apply(offset + (leading < 0.F ? leading : std::max(0.F, trailing))) != 0.F;
    };
    item.on_action = [describe, apply, axis](Widget&, Action action, std::wstring_view value) {
        auto const next = scroll_destination(describe(), action, value);
        if (!next) {
            return false;
        }
        apply(axis == Axis::Horizontal ? next->x : next->y);
        return true;
    };
    item.on_scroll = [apply, axis, &offset](Widget&, Axis direction, float delta) {
        return direction == axis ? apply(offset + delta) : 0.F;
    };
    item.on_input = [apply, axis, &offset, viewport, maximum](Widget& self, InputEvent const& event) {
        if (event.type != InputType::KeyDown || !self.focused || event.control || event.alt) {
            return InputReply::Ignored;
        }
        auto const backward = axis == Axis::Horizontal ? left : 0x26;
        auto const forward = axis == Axis::Horizontal ? right : 0x28;
        auto const key = event.key;
        if (key == backward || key == forward) {
            return apply(offset + (key == backward ? -scroll_step : scroll_step)) != 0.F ? InputReply::Handled : InputReply::Ignored;
        }
        switch (key) {
            case 0x21:
                apply(offset - viewport);
                break;
            case 0x22:
                apply(offset + viewport);
                break;
            case home:
                apply(0.F);
                break;
            case end_key:
                apply(maximum);
                break;
            default:
                return InputReply::Ignored;
        }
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
