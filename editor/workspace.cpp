#include "editor/workspace_internal.h"

#include "editor/scene_tools.h"
#include "engine/scene/components.h"
#include "editor/view_catalog.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <format>
#include <limits>
#include <memory>
#include <numeric>
#include <utility>

namespace tajs::editor
    {
    using namespace ui;

    namespace
        {
        constexpr std::array pane_names{L"Outliner", L"Details", L"Content"};
        constexpr auto       viewport_overlay    = ui::rgb(0x181829, .88F);
        constexpr float      full_toolbar_width  = 1160.0F;
        constexpr float      compact_title_width = 980.0F;
        constexpr float      title_tools_start(float const width) { return width - (width < compact_title_width ? 326.0F : 478.0F); }

        class ClipboardAccess
            {
            public:
                explicit ClipboardAccess(HWND owner) : opened(OpenClipboard(owner) != FALSE) {}
                ClipboardAccess(ClipboardAccess const &) = delete;
                ClipboardAccess & operator=(ClipboardAccess const &) = delete;
                ~ClipboardAccess()
                    {
                    if (opened)
                        {
                        CloseClipboard();
                        }
                    }
                explicit operator bool() const { return opened; }

            private:
                bool opened;
            };

        std::wstring percentage(int value)
            {
            return value < 0 ? L"\u2014" : std::format(L"{}%", value);
            }

        WorkspacePreferences & show_dock(WorkspacePreferences & layout, DockPanel panel, std::optional <DockSide> side = {})
            {
            auto * dock = [&]() -> DockSide *
                {
                switch (panel)
                    {
                    case DockPanel::Outliner:
                        layout . outliner_visible = true;
                        return &layout . outliner_dock;
                    case DockPanel::Details:
                        layout . details_visible = true;
                        return &layout . details_dock;
                    case DockPanel::Content:
                        layout . assets_visible = true;
                        return &layout . content_dock;
                    }
                return nullptr;
                }();
            if (dock == nullptr)
                {
                return layout;
                }
            *dock = side . value_or(*dock);
            switch (*dock)
                {
                case DockSide::Left:
                    layout . left_dock_tab = panel;
                    break;
                case DockSide::Right:
                    layout . right_dock_tab = panel;
                    break;
                case DockSide::Bottom:
                    layout . output_log_visible = false;
                    break;
                }
            return layout;
            }

        std::string action_id(Action action) { return std::format("command.{}", static_cast <unsigned>(action)); }
        } // namespace

    std::wstring Workspace::State::number(float value) { return std::format(L"{:.6g}", value); }

    bool Workspace::State::matches(std::wstring_view value, std::wstring_view query)
        {
        return query . empty() || !std::ranges::search(
                                                       value,
                                                       query,
                                                       [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); }
                                                      ) . empty();
        }

    std::string Workspace::State::key(std::string_view group, std::size_t id) { return std::format("{}.{}", group, id); }

    Workspace::State::Item Workspace::State::node(std::string id, Role role, Box b, std::wstring label)
        {
        Item result;
        result . id        = std::move(id);
        result . label     = std::move(label);
        result . role      = role;
        result . placement = b;
        return result;
        }

    void Workspace::State::surface(DrawList & out, Box b, Color color, bool const outline)
        {
        auto stroke = outline ? border : Color{.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F};
        stroke . a  *= color . a;
        out . rectangle(b, color, std::min(9.0F, std::min(b . width, b . height) * .28F), stroke);
        }

    void Workspace::State::caption(DrawList & out, Box b, std::wstring_view const value, Color color, bool const heading)
        {
        if (b . width > 0.0F && b . height > 0.0F && !value . empty())
            {
            out . push_clip(b);
            out . text(b, value, heading ? 15.0F : 13.0F, color, heading);
            out . pop_clip();
            }
        }

    void Workspace::State::draw_icon(DrawList & out, Box b, Icon icon, Color color, float const size)
        {
        if (icon == Icon::None)
            {
            return;
            }
        auto const glyph = static_cast <wchar_t>(icon);
        out . text(b, std::wstring_view(&glyph, 1ULL), size, color, false, Font::Symbol);
        }

    void Workspace::State::style_button(Item & item, Icon icon, bool active, bool icon_only, bool quiet, bool dropdown)
        {
        item . on_paint = [icon, active, icon_only, quiet, dropdown](Item const & self, DrawList & out)
            {
            auto const b          = self . bounds;
            auto const foreground = !self . enabled ? ui::rgb(0x777f9d) : active ? canvas : text;
            if (active || self . hovered || self . focused || (!quiet && self . enabled))
                {
                auto const fill   = active ? accent : self . hovered ? selected : field;
                auto const stroke = self . focused ? (active ? text : accent) : quiet && !active ? Color{.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F} : border;
                out . rectangle(b, fill, 7.0F, stroke);
                }
            if (icon_only)
                {
                draw_icon(out, b, icon, foreground);
                return;
                }
            draw_icon(out, {.x = b . x + 5.0F, .y = b . y, .width = 25.0F, .height = b . height}, icon, foreground);
            if (dropdown)
                {
                draw_icon(out, {.x = b . right() - 22.0F, .y = b . y, .width = 18.0F, .height = b . height}, Icon::ChevronDown, foreground, 10.0F);
                }
            auto const left   = icon != Icon::None ? 32.F : 10.F;
            bool const toggle = self . role == Role::Toggle && (self . value == L"On" || self . value == L"Off");
            if (toggle)
                {
                bool const checked = self . value == L"On";
                Box const  track{.x = b . right() - 37.0F, .y = b . y + (b . height - 13.0F) / 2.0F, .width = 27.0F, .height = 13.0F};
                out . rectangle(track, checked && self . enabled ? selected : canvas, 6.0F, checked && self . enabled ? accent : border);
                out . rectangle({.x = track . x + (checked ? 14.F : 3.F), .y = track . y + 2.0F, .width = 9.0F, .height = 9.0F}, foreground, 5.0F);
                }
            auto const trailing = dropdown ? 24.F : toggle ? 43.F : 6.F;
            caption(out, {.x = b . x + left, .y = b . y, .width = b . width - left - trailing, .height = b . height}, self . label, foreground);
            };
        if (!item . label . empty() && icon_only)
            {
            tooltips . try_emplace(item . id, item . label);
            }
        }

    Workspace::State::Item & Workspace::State::region(Item & parent, std::string id, Role role, Box b, std::wstring name, Color color)
        {
        auto item       = node(std::move(id), role, b, std::move(name));
        item . on_paint = [color](Item const & self, DrawList & out) { surface(out, self . bounds, color, true); };
        return parent . add(std::move(item));
        }

    Workspace::State::Item & Workspace::State::label(Item & parent, std::string id, Box b, std::wstring value, Color color, bool heading)
        {
        auto item       = node(std::move(id), Role::Label, b, std::move(value));
        item . on_paint = [color, heading](Item const & self, DrawList & out)
            {
            caption(out, self . bounds, self . label, color, heading);
            };
        return parent . add(std::move(item));
        }

    Workspace::State::Item & Workspace::State::button(
            Item &                 parent,
            std::string            id,
            Box                    b,
            std::wstring           title,
            std::function <void()> activate,
            bool const             enabled,
            bool const             active,
            Role                   role,
            std::wstring           value
            )
        {
        auto item      = node(std::move(id), role, b, std::move(title));
        item . enabled = enabled;
        item . value   = std::move(value);
        style_button(item, Icon::None, active, false, role == Role::MenuItem);
        ui::bind_button(item, std::move(activate));
        if (!item . label . empty() && !item . value . empty() && item . role != Role::Toggle)
            {
            tooltips[item . id] = item . value;
            }
        return parent . add(std::move(item));
        }

    Workspace::State::Item & Workspace::State::command(Item & parent, Box b, std::wstring title, Action action, bool const enabled, bool const active)
        {
        return button(parent, action_id(action), b, std::move(title), [this, action] { send({.action = action}); }, enabled, active);
        }

    void Workspace::State::commit_edit(bool const discard)
        {
        if (!edit)
            {
            return;
            }
        auto previous = std::exchange(edit, std::nullopt);
        if (!discard && previous -> commit != nullptr && previous -> text != previous -> original)
            {
            previous -> commit(std::move(previous -> text));
            }
        request();
        }

    bool Workspace::State::write_clipboard(std::wstring_view contents) const
        {
        if (contents . size() >= std::numeric_limits <SIZE_T>::max() / sizeof(wchar_t))
            {
            return false;
            }
        auto const bytes   = (contents . size() + 1ULL) * sizeof(wchar_t);
        auto const storage = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!storage)
            {
            return false;
            }
        if (auto * target = static_cast <wchar_t *>(GlobalLock(storage)))
            {
            if (!contents . empty())
                {
                std::ranges::copy(contents, target);
                }
            target[contents . size()] = L'\0';
            GlobalUnlock(storage);
            ClipboardAccess const clipboard(window . handle());
            if (clipboard && EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, storage))
                {
                return true;
                }
            }
        GlobalFree(storage);
        return false;
        }

    std::wstring Workspace::State::read_clipboard() const
        {
        ClipboardAccess const clipboard(window . handle());
        if (!clipboard)
            {
            return {};
            }
        std::wstring contents;
        if (auto const storage = GetClipboardData(CF_UNICODETEXT))
            {
            auto const unlock = [storage](wchar_t const *) { GlobalUnlock(storage); };
            std::unique_ptr <wchar_t const, decltype(unlock)> const source(static_cast <wchar_t const *>(GlobalLock(storage)), unlock);
            if (source)
                {
                auto const begin = source . get();
                auto const end   = begin + GlobalSize(storage) / sizeof(wchar_t);
                contents . assign(begin, std::find(begin, end, L'\0'));
                }
            }
        std::erase_if(contents, [](wchar_t c) { return c == L'\r' || c == L'\n' || c == L'\t'; });
        return contents;
        }

    Workspace::State::Item & Workspace::State::edit_field(
            Item &                             parent,
            std::string                        id,
            Box                                b,
            std::wstring                       title,
            std::wstring                       value,
            std::function <void(std::wstring)> commit,
            bool const                         enabled,
            bool                               live_edit
            )
        {
        auto item        = node(std::move(id), Role::TextField, b, std::move(title));
        item . value     = edit && edit -> id == item . id ? edit -> text : value;
        item . enabled   = enabled;
        item . focusable = true;
        item . actions   = {ui::Action::Focus, ui::Action::SetValue};
        item . on_paint  = [this](Item const & self, DrawList & out)
            {
            out . rectangle(self . bounds, field, 7.0F, self . focused ? accent : border);
            auto const   b       = Box{
                    .x = self . bounds . x + 6.0F,
                    .y = self . bounds . y,
                    .width = self . bounds . width - 12.0F,
                    .height = self . bounds . height
                    };
            auto const * current = edit && edit -> id == self . id ? &*edit : nullptr;
            if (current && !b . empty())
                {
                current -> paint(out, b, text, selected, accent);
                }
            else
                {
                caption(
                        out,
                        b,
                        self . value . empty() ? self . label : self . value,
                        self . value . empty() || !self . enabled ? muted : text
                       );
                }
            };
        item . on_input = [this, value = std::move(value), commit, live_edit](Item & self, InputEvent const & event)
            {
            auto const b = Box{.x = self . bounds . x + 6.0F, .y = self . bounds . y, .width = self . bounds . width - 12.0F, .height = self . bounds . height};
            if (event . type == InputType::FocusGained ||
                (event . type == InputType::PointerDown && event . button == PointerButton::Left))
                {
                if (!edit || edit -> id != self . id)
                    {
                    commit_edit(false);
                    edit . emplace(self . id, value, live_edit ? std::function <void(std::wstring)>{} : commit);
                    }
                if (event . type == InputType::PointerDown && edit -> composition . empty())
                    {
                    ui::TextLine const line(edit -> text, b . height);
                    edit -> caret = line . hit(event . position . x - b . x + edit -> scroll, event . position . y - b . y);
                    if (!event . shift)
                        {
                        edit -> anchor = edit -> caret;
                        }
                    if (event . clicks > 1U && !edit -> text . empty())
                        {
                        auto       first   = std::min(edit -> caret, edit -> text . size() - 1ULL);
                        auto       last    = first + 1ULL;
                        bool const word    = std::iswalnum(edit -> text[first]) || edit -> text[first] == L'_';
                        auto const matches = [word](wchar_t c) { return (std::iswalnum(c) || c == L'_') == word; };
                        while (first && matches(edit -> text[first - 1ULL]))
                            {
                            --first;
                            }
                        while (last < edit -> text . size() && matches(edit -> text[last]))
                            {
                            ++last;
                            }
                        edit -> anchor = first;
                        edit -> caret  = last;
                        }
                    edit -> reveal(b);
                    request(false);
                    return event . clicks > 1U ? InputReply::Handled : InputReply::Capture;
                    }
                edit -> reveal(b);
                request(false);
                return InputReply::Handled;
                }
            if (!edit || edit -> id != self . id)
                {
                return InputReply::Ignored;
                }
            if (event . type == InputType::FocusLost)
                {
                commit_edit(false);
                return InputReply::Handled;
                }
            auto & entry = *edit;
            if (event . type == InputType::PointerUp && self . captured)
                {
                return InputReply::Release;
                }
            if (event . type == InputType::PointerMove && self . captured && entry . composition . empty())
                {
                ui::TextLine const line(entry . text, b . height);
                entry . caret = line . hit(event . position . x - b . x + entry . scroll, event . position . y - b . y);
                entry . reveal(b);
                request(false);
                return InputReply::Handled;
                }
            bool changed = false;
            if (event . type == InputType::CompositionUpdate)
                {
                entry . composition       = event . text;
                entry . composition_caret = event . composition_caret;
                }
            else if (event . type == InputType::CompositionEnd)
                {
                entry . composition . clear();
                }
            else if (event . type == InputType::CompositionCommit ||
                     (event . type == InputType::Text && (!event . text . empty() || event . character >= L' ')))
                {
                entry . composition . clear();
                entry . checkpoint();
                entry . replace(
                                event . type == InputType::CompositionCommit || !event . text . empty() ?
                                    event . text :
                                    std::wstring_view(&event . character, 1ULL)
                               );
                changed = true;
                }
            else if (event . type == InputType::KeyDown)
                {
                switch (event . key)
                    {
                    case VK_RETURN:
                        commit_edit(false);
                        tree . focus({});
                        return InputReply::Handled;
                    case VK_ESCAPE:
                        if (live_edit)
                            {
                            commit(entry . original);
                            }
                        commit_edit(true);
                        tree . focus({});
                        return InputReply::Handled;
                    case VK_LEFT:
                        entry . caret = !event . shift && entry . caret != entry . anchor ?
                                            std::min(entry . caret, entry . anchor) :
                                            ui::TextLine(entry . text, b . height) . previous(entry . caret);
                        if (!event . shift)
                            {
                            entry . anchor = entry . caret;
                            }
                        break;
                    case VK_RIGHT:
                        entry . caret = !event . shift && entry . caret != entry . anchor ?
                                            std::max(entry . caret, entry . anchor) :
                                            ui::TextLine(entry . text, b . height) . next(entry . caret);
                        if (!event . shift)
                            {
                            entry . anchor = entry . caret;
                            }
                        break;
                    case VK_HOME:
                        entry . caret = 0ULL;
                        if (!event . shift)
                            {
                            entry . anchor = entry . caret;
                            }
                        break;
                    case VK_END:
                        entry . caret = entry . text . size();
                        if (!event . shift)
                            {
                            entry . anchor = entry . caret;
                            }
                        break;
                    case 'A':
                        if (!event . control)
                            {
                            return InputReply::Ignored;
                            }
                        entry . anchor = 0ULL;
                        entry . caret  = entry . text . size();
                        break;
                    case 'C':
                    case 'X':
                        {
                        if (!event . control)
                            {
                            return InputReply::Ignored;
                            }
                        auto const first = std::min(entry . anchor, entry . caret);
                        auto const last  = std::max(entry . anchor, entry . caret);
                        if (last > first && write_clipboard(std::wstring_view(entry . text) . substr(first, last - first)) && event . key ==
                            'X')
                            {
                            entry . checkpoint();
                            entry . replace({});
                            changed = true;
                            }
                        break;
                        }
                    case 'V':
                        {
                        if (!event . control)
                            {
                            return InputReply::Ignored;
                            }
                        auto const pasted = read_clipboard();
                        if (!pasted . empty())
                            {
                            entry . checkpoint();
                            entry . replace(pasted);
                            changed = true;
                            }
                        break;
                        }
                    case 'Z':
                    case 'Y':
                        {
                        if (!event . control)
                            {
                            return InputReply::Ignored;
                            }
                        changed = entry . restore(event . key == 'Y' || event . shift);
                        break;
                        }
                    case VK_BACK:
                        if (entry . anchor == entry . caret && !entry . caret)
                            {
                            return InputReply::Handled;
                            }
                        entry . checkpoint();
                        if (entry . anchor == entry . caret)
                            {
                            entry . anchor = ui::TextLine(entry . text, b . height) . previous(entry . caret);
                            }
                        entry . replace({});
                        changed = true;
                        break;
                    case VK_DELETE:
                        if (entry . anchor == entry . caret && entry . caret == entry . text . size())
                            {
                            return InputReply::Handled;
                            }
                        entry . checkpoint();
                        if (entry . anchor == entry . caret)
                            {
                            entry . anchor = ui::TextLine(entry . text, b . height) . next(entry . caret);
                            }
                        entry . replace({});
                        changed = true;
                        break;
                    default:
                        return InputReply::Ignored;
                    }
                }
            else
                {
                return InputReply::Ignored;
                }
            entry . reveal(b);
            self . value = entry . text;
            if (changed && live_edit)
                {
                commit(entry . text);
                }
            request(false);
            return InputReply::Handled;
            };
        item . on_action = [this, commit = std::move(commit)](Item & self, ui::Action action, std::wstring_view const value)
            {
            if (action != ui::Action::SetValue)
                {
                return false;
                }
            if (edit && edit->id == self . id)
            {
                commit_edit(true);
                tree . focus({});
            }
            commit(std::wstring(value));
            return true;
            };
        return parent . add(std::move(item));
        }

    void Workspace::State::slider(
            Item &                      parent,
            std::string                 id,
            Box                         b,
            std::wstring                title,
            float                       value,
            std::function <void(float)> commit,
            bool const                  enabled
            )
        {
        auto item        = node(std::move(id), Role::Slider, b, std::move(title));
        item . value     = number(slide && slide -> id == item . id ? slide -> pending : value);
        item . enabled   = enabled;
        item . focusable = true;
        item . actions   = {ui::Action::Focus, ui::Action::SetValue, ui::Action::Increment, ui::Action::Decrement};
        item . on_paint  = [this, value](Item const & self, DrawList & out)
            {
            auto const b = self . bounds;
            auto const f = std::clamp(slide && slide -> id == self . id ? slide -> pending : value, 0.0F, 1.0F);
            auto const y = b . y + b . height * .5F;
            surface(out, {.x = b . x + 5.0F, .y = y - 2.0F, .width = b . width - 10.0F, .height = 4.0F}, border);
            surface(out, {.x = b . x + 5.0F, .y = y - 2.0F, .width = (b . width - 10.0F) * f, .height = 4.0F}, accent);
            out . rectangle(
                            {.x = b . x + (b . width - 10.0F) * f, .y = y - 5.0F, .width = 10.0F, .height = 10.0F},
                            self . enabled ? text : muted,
                            5.0F,
                            self . focused ? text : self . enabled ? accent : border
                           );
            };
        item . on_input = [this, value, commit](Item & self, InputEvent const & event)
            {
            auto const relative = [&]
                {
                auto const b = self . bounds;
                return std::round(std::clamp((event . position . x - b . x - 5.0F) / std::max(1.0F, b . width - 10.0F), 0.0F, 1.0F) * 100.0F) * .01F;
                };
            if (event . type == InputType::PointerDown && event . button == PointerButton::Left)
                {
                slide = SliderEdit{.id = self . id, .pending = relative()};
                request();
                return InputReply::Capture;
                }
            if (slide && slide->id == self . id)
            {
                if (event . type == InputType::PointerMove)
                    {
                    slide -> pending = relative();
                    request();
                    return InputReply::Handled;
                    }
                if (event . type == InputType::PointerUp && event . button == PointerButton::Left)
                    {
                    auto const pending = slide -> pending;
                    slide . reset();
                    if (std::abs(pending - value) > .0001F)
                        {
                        commit(pending);
                        }
                    request();
                    return InputReply::Release;
                    }
                if (event . type == InputType::PointerCancel || (event . type == InputType::KeyDown && event . key == VK_ESCAPE))
                    {
                    slide . reset();
                    request();
                    return InputReply::Release;
                    }
            }
            if (event . type == InputType::KeyDown && (event . key == VK_LEFT || event . key == VK_RIGHT))
                {
                commit(std::clamp(value + (event . key == VK_LEFT ? -.01F : .01F), 0.0F, 1.0F));
                return InputReply::Handled;
                }
            return InputReply::Ignored;
            };
        item . on_action = [value, commit = std::move(commit)](Item &, ui::Action action, std::wstring_view const input)
            {
            if (action == ui::Action::Increment || action == ui::Action::Decrement)
                {
                commit(std::clamp(value + (action == ui::Action::Increment ? .01F : -.01F), 0.0F, 1.0F));
                return true;
                }
            if (action != ui::Action::SetValue)
                {
                return false;
                }
            auto const str    = std::wstring(input);
            wchar_t *  end    = nullptr;
            auto const amount = std::wcstof(str . c_str(), &end);
            if (end == str . c_str() || *end || !std::isfinite(amount) || amount < 0.0F || amount > 1.0F)
                {
                return false;
                }
            commit(amount);
            return true;
            };
        parent . add(std::move(item));
        }

    Workspace::State::Item & Workspace::State::scroll(
            Item &       parent,
            std::string  id,
            Box          b,
            std::wstring title,
            float &      offset,
            float const  content_height
            )
        {
        auto const maximum   = std::max(0.0F, content_height - b . height);
        offset               = std::clamp(offset, 0.0F, maximum);
        auto item            = node(std::move(id), Role::Panel, b, std::move(title));
        item . clip_children = true;
        item . on_input      = [this, &offset, maximum](Item &, InputEvent const & event)
            {
            if (event . type != InputType::Wheel)
                {
                return InputReply::Ignored;
                }
            offset = std::clamp(offset - event . wheel * 42.0F, 0.0F, maximum);
            request();
            return InputReply::Handled;
            };
        return parent . add(std::move(item));
        }

    void Workspace::State::scrollbar(Item & parent, std::string id, Box b, float & offset, float const content_height)
        {
        if (b . empty() || !std::isfinite(b . height) || !std::isfinite(content_height) || content_height <= b . height)
            {
            return;
            }
        auto const maximum = content_height - b . height;
        auto const thumb   = std::clamp(b . height * b . height / content_height, std::min(14.0F, b . height), b . height);
        auto       item    = node(std::move(id), Role::ScrollBar, b, L"Scroll");
        item . value       = number(offset);
        item . actions     = {ui::Action::Increment, ui::Action::Decrement, ui::Action::SetValue};
        item . on_paint    = [thumb, maximum, &offset](Item const & self, DrawList & out)
            {
            auto const bounds = self . bounds;
            surface(out, bounds, canvas);
            surface(
                    out,
                    {
                    .x = bounds . x + 2.0F,
                    .y = bounds . y + (bounds . height - thumb) * offset / maximum,
                    .width = bounds . width - 4.0F,
                    .height = thumb
                    },
                    self . hovered || self . captured ? accent : selected
                   );
            };
        item . on_input = [this, &offset, thumb, maximum](Item & self, InputEvent const & event)
            {
            auto const track = [&]
                {
                auto const bounds = self . bounds;
                offset = maximum * std::clamp(
                                              (event . position . y - bounds . y - thumb / 2.0F) / std::max(1.0F, bounds . height - thumb),
                                              0.0F,
                                              1.0F
                                             );
                request();
                };
            if (event . type == InputType::PointerDown && event . button == PointerButton::Left)
                {
                track();
                return InputReply::Capture;
                }
            if (self . captured && event . type == InputType::PointerMove)
                {
                track();
                return InputReply::Handled;
                }
            if (self . captured && event . type == InputType::PointerUp)
                {
                return InputReply::Release;
                }
            if (event . type == InputType::Wheel)
                {
                offset = std::clamp(offset - event . wheel * 42.0F, 0.0F, maximum);
                request();
                return InputReply::Handled;
                }
            return InputReply::Ignored;
            };
        item . on_action = [this, &offset, maximum](Item &, ui::Action action, std::wstring_view const value)
            {
            float next = offset;
            if (action == ui::Action::Increment)
                {
                next += 42.0F;
                }
            else if (action == ui::Action::Decrement)
                {
                next -= 42.0F;
                }
            else if (action == ui::Action::SetValue)
                {
                auto const input = std::wstring(value);
                wchar_t *  end   = nullptr;
                next             = std::wcstof(input . c_str(), &end);
                if (end == input . c_str() || *end || !std::isfinite(next))
                    {
                    return false;
                    }
                }
            else
                {
                return false;
                }
            offset = std::clamp(next, 0.0F, maximum);
            request();
            return true;
            };
        parent . add(std::move(item));
        }

    void Workspace::State::splitter(Item & parent, Box b, Splitter kind)
        {
        if (b . width <= 0.0F || b . height <= 0.0F)
            {
            return;
            }
        auto item       = node(key("dock.splitter", static_cast <unsigned>(kind)), Role::Splitter, b, L"Resize dock");
        item . on_paint = [](Item const & self, DrawList & out)
            {
            if (self . hovered || self . captured)
                {
                surface(out, self . bounds, selected);
                }
            };
        item . on_input = [this, kind](Item & self, InputEvent const & event)
            {
            if (event . type == InputType::PointerDown && event . button == PointerButton::Left)
                {
                splitter_start = event . position;
                before_split   = layout;
                return InputReply::Capture;
                }
            if (splitter_start && self.captured && event.type == InputType::PointerMove)
            {
                auto       target = before_split;
                auto const dx     = static_cast <int>(event . position . x - splitter_start -> x);
                auto const dy     = static_cast <int>(event . position . y - splitter_start -> y);
                if (kind == Splitter::LeftDock)
                    {
                    target . left_dock_width = std::clamp(target . left_dock_width + dx, 160, 4096);
                    }
                if (kind == Splitter::RightDock)
                    {
                    target . right_dock_width = std::clamp(target . right_dock_width - dx, 160, 4096);
                    }
                if (kind == Splitter::Drawer)
                    {
                    auto & h = target . output_log_visible || diagnostics_visible ? target . output_log_height : target . assets_height;
                    h        = std::clamp(h - dy, 124, 4096);
                    }
                apply_layout(target, false);
                return InputReply::Handled;
            }
            if (splitter_start && (event . type == InputType::PointerUp || event . type == InputType::PointerCancel))
                {
                splitter_start . reset();
                if (event . type == InputType::PointerCancel)
                    {
                    apply_layout(before_split, false);
                    }
                else
                    if (before_split != layout)
                        {
                        send({.action = Action::SaveWorkspaceLayout});
                        }
                return InputReply::Release;
                }
            return InputReply::Ignored;
            };
        parent . add(std::move(item));
        }

    void Workspace::State::send(Event event, bool const scoped)
        {
        if (scoped)
            {
            event . scene_session = session;
            }
        events . push_back(std::move(event));
        }

    void Workspace::State::update_title() const
        {
        window . title(scene_name + (dirty ? L" * - TajsEngine" : L" - TajsEngine"));
        }

    void Workspace::State::request(bool const needs_layout)
        {
        rebuild = rebuild || needs_layout;
        repaint = present_dirty = true;
        }

    void Workspace::State::apply_layout(WorkspacePreferences value, bool const persist)
        {
        if (layout != value)
            {
            bool const settings_changed = layout . scene_settings != value . scene_settings;
            layout                      = value;
            if (settings_changed)
                {
                page = layout . scene_settings ? Panel::SceneSettings : Panel::Inspector;
                }
            if (persist)
                {
                send({.action = Action::SaveWorkspaceLayout});
                }
            }
        request();
        }

    void Workspace::State::build_header(Item & root)
        {
        auto & title     = region(root, "workspace.title", Role::Group, {.x = 0.0F, .y = 0.0F, .width = width, .height = 44.0F}, L"Title bar", header);
        title . on_paint = [](Item const & self, DrawList & out)
            {
            out . rectangle(self . bounds, header);
            out . rectangle({.x = 0.0F, .y = self . bounds . bottom() - 1.0F, .width = self . bounds . width, .height = 1.0F}, border);
            };
        label(title, "title.brand", {.x = 18.0F, .y = 0.0F, .width = 149.0F, .height = 44.0F}, L"TajsEngine", text, true) . on_paint = [](Item const & self, DrawList & out)
            {
            auto const b = self . bounds;
            out . rectangle({.x = b . x, .y = b . y + 9.0F, .width = 26.0F, .height = 26.0F}, selected, 7.0F, ui::rgb(0x745491));
            out . text({.x = b . x + 8.0F, .y = b . y, .width = 15.0F, .height = b . height}, L"T", 17.0F, text, true);
            out . text({.x = b . x + 36.0F, .y = b . y, .width = b . width - 36.0F, .height = b . height}, self . label, 18.0F, text, true);
            };
        style_button(command(title, {.x = 171.0F, .y = 8.0F, .width = 72.0F, .height = 28.0F}, L"File", Action::Open), Icon::None, false, false, false, true);
        if (width >= full_toolbar_width)
            {
            style_button(command(title, {.x = 251.0F, .y = 8.0F, .width = 76.0F, .height = 28.0F}, L"Save", Action::Save), Icon::Save);
            auto & undo = command(title, {.x = 333.0F, .y = 8.0F, .width = 32.0F, .height = 28.0F}, L"Undo", Action::Undo, can_undo);
            style_button(undo, Icon::Undo, false, true, true);
            tooltips[undo . id] = L"Undo (Ctrl+Z)";
            auto & redo         = command(title, {.x = 368.0F, .y = 8.0F, .width = 32.0F, .height = 28.0F}, L"Redo", Action::Redo, can_redo);
            style_button(redo, Icon::Redo, false, true, true);
            tooltips[redo . id] = L"Redo (Ctrl+Y)";
            style_button(
                         button(title, "title.add", {.x = 410.0F, .y = 8.0F, .width = 88.0F, .height = 28.0F}, L"Add", [this] { send({.action = Action::AddMenu}); }),
                         Icon::Plus,
                         false,
                         false,
                         false,
                         true
                        );
            }
        float const controls   = title_tools_start(width);
        auto const  name_width = TextLine(project_name, 27.0F) . width() + 4.0F;
        float const label_x    = std::max(width >= full_toolbar_width ? 507.F : 254.F, (width - name_width) / 2.0F);
        if (controls > label_x + 70.0F)
            {
            label(title, "title.project", {.x = label_x, .y = 0.0F, .width = controls - label_x - 8.0F, .height = 44.0F}, project_name, muted);
            }
        bool const compact = width < compact_title_width;
        style_button(command(title, {.x = controls, .y = 8.0F, .width = 76.0F, .height = 28.0F}, L"Layout", Action::LayoutMenu), Icon::Layout);
        style_button(
                     command(
                             title,
                             {.x = controls + 80.0F, .y = 8.0F, .width = compact ? 46.F : 105.F, .height = 28.0F},
                             L"Focus view",
                             Action::ToggleViewportFocus,
                             true,
                             focus_viewport
                            ),
                     Icon::Focus,
                     focus_viewport,
                     compact
                    );
        if (width >= compact_title_width)
            {
            style_button(
                         command(
                                 title,
                                 {.x = controls + 190.0F, .y = 8.0F, .width = 128.0F, .height = 28.0F},
                                 L"Level settings",
                                 Action::Settings,
                                 true,
                                 page == Panel::SceneSettings
                                ),
                         Icon::Settings,
                         page == Panel::SceneSettings
                        );
            }
        style_button(
                     button(
                            title,
                            "title.preferences",
                            {.x = width - 154.0F, .y = 8.0F, .width = 30.0F, .height = 28.0F},
                            L"Preferences",
                            [this]
                                {
                                if (auto const * anchor = tree . find("title.preferences"))
                                    {
                                    open_menu(
                                              "menu.preferences",
                                              anchor -> bounds,
                                              {
                                              {.id = "preferences.editor", .label = L"Editor preferences", .choose = [this] { send({
                                                      .action = Action::EditorSettings
                                                      }); }},
                                              {.id = "preferences.engine", .label = L"Engine preferences", .choose = [this] { send({
                                                      .action = Action::EngineSettings
                                                      }); }},
                                              {
                                              .id = "preferences.project",
                                              .label = L"Project settings",
                                              .choose = [this] { send({.action = Action::ProjectSettings}); },
                                              .enabled = project_open
                                              }
                                              }
                                             );
                                    }
                                }
                           ),
                     Icon::Settings,
                     false,
                     true,
                     true
                    );
        style_button(
                     button(
                            title,
                            "title.minimize",
                            {.x = width - 118.0F, .y = 8.0F, .width = 32.0F, .height = 28.0F},
                            L"Minimize window",
                            [this]
                                {
                                if (!PostMessageW(window . handle(), WM_SYSCOMMAND, SC_MINIMIZE, 0))
                                    {
                                    status = L"Could not minimize the window.";
                                    request();
                                    }
                                }
                           ),
                     Icon::Minimize,
                     false,
                     true,
                     true
                    );
        bool const maximized = IsZoomed(window . handle());
        style_button(
                     button(
                            title,
                            "title.maximize",
                            {.x = width - 80.0F, .y = 8.0F, .width = 32.0F, .height = 28.0F},
                            maximized ? L"Restore window" : L"Maximize window",
                            [this]
                                {
                                bool const restore = IsZoomed(window . handle()) != FALSE;
                                if (!PostMessageW(window . handle(), WM_SYSCOMMAND, restore ? SC_RESTORE : SC_MAXIMIZE, 0))
                                    {
                                    status = restore ? L"Could not restore the window." : L"Could not maximize the window.";
                                    request();
                                    }
                                }
                           ),
                     maximized ? Icon::Restore : Icon::Maximize,
                     false,
                     true,
                     true
                    );
        style_button(command(title, {.x = width - 42.0F, .y = 8.0F, .width = 32.0F, .height = 28.0F}, L"Close window", Action::Close), Icon::Close, false, true, true);

        auto & tabs          = region(root, "workspace.scenes", Role::TabList, {.x = 7.0F, .y = 48.0F, .width = width - 14.0F, .height = 31.0F}, L"Level tabs", header);
        tabs . clip_children = true;
        float      x         = 4.0F;
        auto const shown     = [this](std::filesystem::path const & path)
            {
            return std::ranges::find(closed_scene_tabs, path) == closed_scene_tabs . end();
            };
        auto const next = std::ranges::find_if(project_scenes, [&](auto const & path) { return path != active_scene && shown(path); });
        int const  next_index = next == project_scenes . end() ? -1 : static_cast <int>(next - project_scenes . begin());
        auto const close_scene = [this, &tabs, next_index](float const left, std::wstring_view const name)
            {
            auto & close = button(
                                  tabs,
                                  "scene.close-active",
                                  {.x = left, .y = 4.0F, .width = 22.0F, .height = 23.0F},
                                  L"Close " + std::wstring(name) + L" tab",
                                  [this, next_index] { send({.action = Action::CloseProjectSceneTab, .index = next_index}, true); }
                                 );
            style_button(close, Icon::Close, false, true, true);
            close . on_paint = [](Item const & self, DrawList & out)
                {
                if (self . hovered || self . focused)
                    {
                    out . rectangle(self . bounds, ui::rgb(0xe7c6fa), 5.0F, self . focused ? canvas : accent);
                    }
                else
                    {
                    out . rectangle(self . bounds, accent);
                    }
                draw_icon(out, self . bounds, Icon::Close, canvas, 12.0F);
                };
            };
        bool active_found = false;
        for (std::size_t i = 0ULL; i < project_scenes . size(); ++i)
            {
            if (!shown(project_scenes[i]))
                {
                continue;
                }
            auto       name   = project_scenes[i] . stem() . wstring();
            auto const active = project_scenes[i] == active_scene;
            if (active ? dirty : std::ranges::contains(dirty_scenes, project_scenes[i]))
                {
                name += L" *";
                }
            float const text_width = std::clamp(22.F + TextLine(name, 27.0F) . width(), 72.F, 152.F);
            float const tab_width  = text_width + (active ? 24.F : 0.F);
            float const reserved   = active || active_found ? 0.F : 154.F;
            if (x + tab_width > width - 93.0F - reserved)
                {
                continue;
                }
            auto & tab = button(
                                tabs,
                                "scene.tab." + utf8(project_scenes[i] . generic_wstring()),
                                {.x = x, .y = 2.0F, .width = tab_width, .height = 27.0F},
                                name,
                                [this, i, active]
                                    {
                                    if (!active)
                                        {
                                        send({.action = Action::OpenProjectScene, .index = static_cast <int>(i)});
                                        }
                                    },
                                true,
                                active,
                                Role::Tab
                               );
            style_button(tab, Icon::None, active, false, true);
            if (active)
                {
                active_found = true;
                close_scene(x + text_width, project_scenes[i] . stem() . wstring());
                }
            x += tab_width + 4.0F;
            }
        if (!active_found && x + 148.0F < width - 85.0F && !scene_name . empty())
            {
            auto       name         = scene_name + (dirty ? L" *" : L"");
            bool const closable     = !active_scene . empty() || dirty;
            auto const active_width = closable ? 148.F : 124.F;
            button(tabs, "scene.current", {.x = x, .y = 2.0F, .width = active_width, .height = 27.0F}, std::move(name), [] {}, true, true, Role::Tab);
            if (closable)
                {
                close_scene(x + active_width - 24.0F, scene_name);
                }
            x += active_width + 4.0F;
            }
        if (!project_scenes . empty())
            {
            style_button(
                         button(
                                tabs,
                                "scene.browse",
                                {.x = x, .y = 2.0F, .width = 33.0F, .height = 27.0F},
                                L"Browse project levels",
                                [this] { send({.action = Action::ProjectScenes, .index = 1}); }
                               ),
                         Icon::More,
                         false,
                         true,
                         true
                        );
            x += 36.0F;
            }
        style_button(command(tabs, {.x = x, .y = 2.0F, .width = 30.0F, .height = 27.0F}, L"New level", Action::NewScene), Icon::Plus, false, true, true);
        }

    void Workspace::State::build_viewport(Item & root)
        {
        auto const v = box(regions_ . viewport);
        if (v . width <= 0.0F || v . height <= 0.0F)
            {
            return;
            }

        region(root, "viewport.frame", Role::Panel, box(regions_ . viewport_frame), L"Viewport");
        auto image       = node("viewport.image", Role::Image, v, L"Live scene viewport");
        image . on_paint = [](Item const & self, DrawList & out)
            {
            surface(out, self . bounds, canvas);
            out . image(self . bounds, Workspace::viewport_texture, {.x = 0.0F, .y = 0.0F, .width = 1.0F, .height = 1.0F}, {.r = 1.0F, .g = 1.0F, .b = 1.0F, .a = 1.0F}, 8.0F);
            };
        root . add(std::move(image));

        constexpr float inset             = 10.0F;
        constexpr float gap               = 8.0F;
        constexpr float band              = 35.0F;
        constexpr float performance_width = 152.0F;
        float const     left              = v . x + inset;
        float const     top_row           = v . y + inset;
        float const     right             = v . right() - inset;
        float const     available         = right - left;
        if (available < 148.0F || v . height < 2.0F * band + 2.0F * inset)
            {
            return;
            }
        float const middle             = v . x + v . width * .5F;
        bool const  transforming       = transform_tool != TransformTool::Select;
        bool const  stacked_tools      = transforming && available < 269.0F;
        float const tools_width        = transforming && !stacked_tools ? 269.0F : 138.0F;
        float const tools_height       = stacked_tools ? 2.0F * band : band;
        bool const  tools_on_top       = available >= 156.0F + gap + tools_width;
        float const output_width       = std::min(214.0F, tools_on_top ? available - gap - tools_width : available);
        bool const  performance_on_top = available >= output_width + tools_width + performance_width + 2.0F * gap;
        float const tools_left         = tools_on_top ?
                                             std::clamp(
                                                        middle - tools_width * .5F,
                                                        left + output_width + gap,
                                                        right - tools_width - (performance_on_top ? performance_width + gap : 0.0F)
                                                       ) :
                                             left;
        float const tools_top       = tools_on_top ? top_row : top_row + band + gap;
        float const performance_top = performance_on_top ? top_row : tools_top + tools_height + gap;
        auto const  group           = [&](std::string id, Box bounds, std::wstring title) -> Item &
            {
            auto & item          = region(root, std::move(id), Role::Group, bounds, std::move(title), viewport_overlay);
            item . block_input   = true;
            item . clip_children = true;
            return item;
            };
        auto const icon_button = [&](
                Item &       parent,
                Box          bounds,
                Action       action,
                Icon         icon,
                std::wstring name,
                std::wstring hint,
                bool const   enabled = true,
                bool const   active  = false
                )
            {
            auto & widget = command(parent, bounds, std::move(name), action, enabled, active);
            style_button(widget, icon, active, true, true);
            tooltips[widget . id] = std::move(hint);
            };

        auto &     output_group  = group("viewport.output", {.x = left, .y = top_row, .width = output_width, .height = band}, L"Viewport output");
        auto const output        = renderer::outputs[static_cast <unsigned>(frame . output)] . name;
        auto &     output_button = command(
                                           output_group,
                                           {.x = 3.0F, .y = 3.0F, .width = output_width - 6.0F, .height = band - 6.0F},
                                           std::wstring(L"Output: ") + output,
                                           Action::ViewModeMenu
                                          );
        output_button . value        = output;
        tooltips[output_button . id] = L"Choose viewport output (F7). " + std::wstring(view_catalog::hint(frame . output) . legend);
        output_button . on_paint     = [](Item const & self, DrawList & out)
            {
            auto const b = self . bounds;
            if (self . hovered || self . focused)
                {
                surface(out, b, selected, self . focused);
                }
            draw_icon(out, {.x = b . x + 4.0F, .y = b . y, .width = 22.0F, .height = b . height}, Icon::Image);
            draw_icon(out, {.x = b . right() - 24.0F, .y = b . y, .width = 21.0F, .height = b . height}, Icon::ChevronDown, muted, 13.0F);
            Box const    title{.x = b . x + 30.0F, .y = b . y, .width = b . width - 56.0F, .height = b . height};
            auto const & display = TextLine(self . label, b . height) . width() <= title . width ? self . label : self . value;
            caption(out, title, display);
            };

        auto & tools = group("viewport.toolbar", {.x = tools_left, .y = tools_top, .width = tools_width, .height = tools_height}, L"Transform tools");
        icon_button(
                    tools,
                    {.x = 3.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F},
                    Action::SelectTool,
                    Icon::Select,
                    L"Select",
                    L"Select tool (V)",
                    true,
                    transform_tool == TransformTool::Select
                   );
        icon_button(
                    tools,
                    {.x = 36.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F},
                    Action::MoveTool,
                    Icon::Move,
                    L"Move",
                    L"Move tool (G)",
                    true,
                    transform_tool == TransformTool::Move
                   );
        icon_button(
                    tools,
                    {.x = 69.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F},
                    Action::RotateTool,
                    Icon::Reset,
                    L"Rotate",
                    L"Rotate tool (R)",
                    true,
                    transform_tool == TransformTool::Rotate
                   );
        icon_button(
                    tools,
                    {.x = 102.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F},
                    Action::ScaleTool,
                    Icon::Frame,
                    L"Scale",
                    L"Scale tool (T)",
                    true,
                    transform_tool == TransformTool::Scale
                   );
        if (transforming)
            {
            float const x     = stacked_tools ? 3.0F : 138.0F;
            float const y     = stacked_tools ? band + 3.0F : 3.0F;
            auto &      space = command(tools, {.x = x, .y = y, .width = 74.0F, .height = 29.0F}, local ? L"Local" : L"World", Action::ToggleTransformSpace);
            style_button(space, Icon::Globe, false, false, true);
            tooltips[space . id] = L"Switch between local and world transform axes (L)";
            auto & snapping      = command(tools, {.x = x + 77.0F, .y = y, .width = 51.0F, .height = 29.0F}, L"Snap", Action::ToggleTransformSnap, true, snap);
            style_button(snapping, Icon::None, snap, false, true);
            snapping . value        = snap ? L"On" : L"Off";
            tooltips[snapping . id] = L"Snap in 0.25 m, 15°, and 10% steps (X)";
            }

        auto badge = node(
                          "viewport.metrics",
                          Role::Group,
                          {.x = right - performance_width, .y = performance_top, .width = performance_width, .height = 43.0F},
                          L"Viewport performance"
                         );
        badge . on_paint = [this](Item const & self, DrawList & out)
            {
            if (!timing . empty() || !gpu_timing . empty())
                {
                surface(out, self . bounds, viewport_overlay, true);
                }
            };
        auto & performance = root . add(std::move(badge));
        auto & cadence     = label(performance, "viewport.timing", {.x = 10.0F, .y = 0.0F, .width = performance_width - 18.0F, .height = 24.0F}, timing, live, true);
        cadence . on_paint = [this](Item const & self, DrawList & out)
            {
            if (!gpu_timing . empty())
                {
                caption(out, self . bounds, self . label, live, true);
                }
            else
                {
                caption(
                        out,
                        {.x = self . bounds . x, .y = self . bounds . y + 9.0F, .width = self . bounds . width, .height = self . bounds . height},
                        self . label,
                        live,
                        true
                       );
                }
            };
        auto & gpu     = label(performance, "viewport.gpu_timing", {.x = 10.0F, .y = 22.0F, .width = performance_width - 18.0F, .height = 18.0F}, gpu_timing, text);
        gpu . on_paint = [this](Item const & self, DrawList & out)
            {
            auto const b = self . bounds;
            caption(
                    out,
                    {.x = b . x, .y = timing . empty() ? b . y - 9.0F : b . y, .width = b . width, .height = b . height},
                    self . label,
                    timing . empty() ? live : text
                   );
            };

        bool const  stack_fallback = !performance_on_top && available < performance_width + gap + 154.0F;
        float const fallback_top   = stack_fallback ? performance_top + 43.0F + gap : tools_top + band + gap;
        float const fallback_space = available - (performance_on_top || stack_fallback ? 0.0F : performance_width + gap);
        float const fallback_width = std::min(375.0F, fallback_space);
        auto &      fallback_chip  = label(root, "viewport.fallback", {.x = left, .y = fallback_top, .width = fallback_width, .height = 29.0F}, fallback, warning);
        fallback_chip . on_paint   = [](Item const & self, DrawList & out)
            {
            if (self . label . empty())
                {
                return;
                }
            auto const b = self . bounds;
            surface(out, b, viewport_overlay, true);
            caption(out, {.x = b . x + 9.0F, .y = b . y, .width = b . width - 18.0F, .height = b . height}, self . label, warning);
            };

        constexpr float footer_width   = 72.0F;
        constexpr float sample_width   = 104.0F;
        bool const      path           = frame . output == renderer::Output::PathReference;
        bool const      compact_footer = path && available < footer_width + 2.0F * (sample_width + gap);
        float const     bottom_row     = v . bottom() - inset - band;
        auto &          bottom         = group(
                                               "viewport.footer",
                                               {
                                               .x = compact_footer ? left : middle - footer_width * .5F,
                                               .y = compact_footer ? bottom_row - band - gap : bottom_row,
                                               .width = footer_width,
                                               .height = band
                                               },
                                               L"Viewport actions"
                                              );
        icon_button(bottom, {.x = 3.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F}, Action::Capture, Icon::Camera, L"Save PNG", L"Save viewport image as PNG");
        icon_button(
                    bottom,
                    {.x = 36.0F, .y = 3.0F, .width = 33.0F, .height = 29.0F},
                    Action::FrameSelection,
                    Icon::Frame,
                    L"Frame selection",
                    L"Frame selection (F)",
                    selection >= 0
                   );
        if (path)
            {
            auto & samples     = label(root, "viewport.samples", {.x = right - sample_width, .y = bottom_row, .width = sample_width, .height = band}, sample_progress);
            samples . on_paint = [](Item const & self, DrawList & out)
                {
                if (self . label . empty())
                    {
                    return;
                    }
                auto const b = self . bounds;
                surface(out, b, viewport_overlay, true);
                caption(out, {.x = b . x + 12.0F, .y = b . y, .width = b . width - 24.0F, .height = b . height}, self . label, text, true);
                };
            }
        }

    void Workspace::State::build_chrome(Item & root)
        {
        for (auto const [dock, side] : {
             std::pair{&regions_ . left_dock, DockSide::Left},
             std::pair{&regions_ . right_dock, DockSide::Right}
             })
            {
            auto const b = box(dock -> tabs);
            if (b . width <= 0.0F || dock -> count < 2U)
                {
                continue;
                }
            auto &     tabs = region(root, key("dock.tabs", static_cast <unsigned>(side)), Role::TabList, b, L"Dock tabs");
            auto const cell = (b . width - 8.0F) / static_cast <float>(dock -> count);
            for (unsigned i = 0U; i < dock -> count; ++i)
                {
                auto const pane = dock -> panels[i];
                auto &     tab  = button(
                                         tabs,
                                         key("dock.pane", static_cast <unsigned>(pane)),
                                         {.x = 4.0F + static_cast <float>(i) * cell, .y = 3.0F, .width = cell - 3.0F, .height = 25.0F},
                                         pane_names[static_cast <unsigned>(pane)],
                                         [this, side, pane]
                                             {
                                             auto next                                                               = layout;
                                             (side == DockSide::Left ? next . left_dock_tab : next . right_dock_tab) = pane;
                                             apply_layout(next);
                                             },
                                         true,
                                         dock -> active == pane,
                                         Role::Tab
                                        );
                style_button(tab, Icon::None, dock -> active == pane, false, true);
                }
            }
        splitter(root, box(regions_ . left_dock . splitter), Splitter::LeftDock);
        splitter(root, box(regions_ . right_dock . splitter), Splitter::RightDock);
        splitter(root, box(regions_ . drawer_splitter), Splitter::Drawer);
        auto const tabs = box(regions_ . drawer_tabs);
        if (tabs . width > 0.0F)
            {
            auto & drawer = region(root, "drawer.tabs", Role::TabList, tabs, L"Drawer", header);
            style_button(
                         command(drawer, {.x = 8.0F, .y = 4.0F, .width = 103.0F, .height = 27.0F}, L"Content", Action::ShowAssets, true, layout . assets_visible),
                         Icon::Folder,
                         layout . assets_visible,
                         false,
                         true
                        );
            style_button(
                         command(drawer, {.x = 118.0F, .y = 4.0F, .width = 112.0F, .height = 27.0F}, L"Output Log", Action::ToggleOutputLog, true, layout . output_log_visible),
                         Icon::Log,
                         layout . output_log_visible,
                         false,
                         true
                        );
            style_button(
                         command(drawer, {.x = 237.0F, .y = 4.0F, .width = 117.0F, .height = 27.0F}, L"Diagnostics", Action::ToggleDiagnostics, true, diagnostics_visible),
                         Icon::Diagnostics,
                         diagnostics_visible,
                         false,
                         true
                        );
            }
        auto & footer     = region(root, "workspace.status", Role::Group, {.x = 0.0F, .y = height - 27.0F, .width = width, .height = 27.0F}, L"Status", header);
        footer . on_paint = [](Item const & self, DrawList & out)
            {
            out . rectangle(self . bounds, header);
            out . rectangle({.x = 0.0F, .y = self . bounds . y, .width = self . bounds . width, .height = 1.0F}, border);
            };
        label(footer, "status.message", {.x = 14.0F, .y = 0.0F, .width = std::max(0.0F, width - 230.0F), .height = 27.0F}, status, muted);
        label(
              footer,
              "status.utilization",
              {.x = width - 183.0F, .y = 0.0F, .width = 176.0F, .height = 27.0F},
              std::format(L"GPU {}  \u00b7  CPU {}", percentage(system_load . gpu), percentage(system_load . cpu)),
              muted
             );
        }

    void Workspace::State::open_menu(std::string id, Box anchor, std::vector <MenuItem> entries, bool const searchable)
        {
        menu_id     = std::move(id);
        menu_anchor = anchor;
        menu        = std::move(entries);
        menu_y      = 0.0F;
        menu_search . clear();
        search_menu = searchable;
        if (searchable)
            {
            pending_focus = "menu.search";
            }
        else
            if (auto const entry = std::ranges::find(menu, true, &MenuItem::enabled); entry != menu . end())
                {
                pending_focus = entry -> id;
                }
        request();
        }

    void Workspace::State::close_menu()
        {
        if (edit && edit->id == "menu.search")
            {
            commit_edit(true);
            }
        menu . clear();
        menu_id . clear();
        pending_focus . clear();
        request();
        }

    bool Workspace::State::menu_matches(MenuItem const & item) const
        {
        std::wstring_view search = menu_search;
        while (!search . empty())
            {
            auto const start = search . find_first_not_of(L" \t");
            if (start == std::wstring_view::npos)
                {
                break;
                }
            search . remove_prefix(start);
            auto const end  = search . find_first_of(L" \t");
            auto const word = search . substr(0ULL, end);
            if (!matches(item . label, word) && !matches(item . keywords, word) && !matches(item . tooltip, word))
                {
                return false;
                }
            if (end == std::wstring_view::npos)
                {
                break;
                }
            search . remove_prefix(end);
            }
        return true;
        }

    void Workspace::State::build_menu(Item & root)
        {
        if (menu_id . empty())
            {
            return;
            }
        auto backdrop          = node("menu.backdrop", Role::None, {.x = 0.0F, .y = 0.0F, .width = width, .height = height});
        backdrop . block_input = true;
        backdrop . on_input    = [this](Item &, InputEvent const & event)
            {
            if (event . type == InputType::PointerDown)
                {
                close_menu();
                }
            return InputReply::Handled;
            };
        root . add(std::move(backdrop));
        std::vector <std::size_t> visible;
        for (std::size_t i = 0ULL; i < menu . size(); ++i)
            {
            if (menu_matches(menu[i]))
                {
                visible . push_back(i);
                }
            }
        auto const menu_width    = std::min(330.0F, width - 14.0F);
        auto const filter_height = search_menu ? 31.0F : 0.0F;
        constexpr auto row_height = 28.0F;
        auto const content       = std::max(row_height, static_cast <float>(visible . size()) * row_height);
        auto const shown         = std::min(360.0F, content);
        auto const full_height   = shown + filter_height + 10.0F;
        auto const x             = std::clamp(menu_anchor . x, 7.0F, std::max(7.0F, width - menu_width - 7.0F));
        auto const y             = std::clamp(menu_anchor . y + menu_anchor . height, 7.0F, std::max(7.0F, height - full_height - 7.0F));
        auto &     popup         = region(root, menu_id, Role::Menu, {.x = x, .y = y, .width = menu_width, .height = full_height}, L"Commands");
        popup . block_input      = true;
        if (search_menu)
            {
            edit_field(
                       popup,
                       "menu.search",
                       {.x = 6.0F, .y = 5.0F, .width = menu_width - 12.0F, .height = 26.0F},
                       L"Search commands",
                       menu_search,
                       [this](std::wstring value)
                           {
                           menu_search = std::move(value);
                           menu_y      = 0.0F;
                           request();
                           },
                       true,
                       true
                      );
            }
        Box const list_box{.x = 6.0F, .y = 5.0F + filter_height, .width = menu_width - 12.0F, .height = shown};
        auto &    viewport = scroll(popup, "menu.items", list_box, L"Commands", menu_y, content);
        if (visible . empty())
            {
            label(viewport, "menu.empty", {.x = 5.0F, .y = 0.0F, .width = list_box . width - 10.0F, .height = row_height}, L"No matches", muted);
            }
        auto const first = std::min(visible . size(), static_cast <std::size_t>(menu_y / row_height));
        auto const last  = std::min(visible . size(), first + static_cast <std::size_t>(shown / row_height) + 2ULL);
        for (std::size_t i = first; i < last; ++i)
            {
            auto const & entry = menu[visible[i]];
            auto         title = entry . label;
            if (entry . shortcut != 0U)
                {
                title += std::format(L"  [{}]", entry . shortcut);
                }
            button(
                   viewport,
                   entry . id,
                   {.x = 0.0F, .y = static_cast <float>(i) * row_height - menu_y, .width = list_box . width - 13.0F, .height = 26.0F},
                   std::move(title),
                   [this, choose = entry . choose]
                       {
                       close_menu();
                       if (choose)
                           {
                           choose();
                           }
                       },
                   entry . enabled,
                   false,
                   Role::MenuItem
                  );
            if (!entry . tooltip . empty())
                {
                tooltips[entry . id] = entry . tooltip;
                }
            }
        scrollbar(popup, "menu.scroll", {.x = menu_width - 17.0F, .y = list_box . y, .width = 11.0F, .height = shown}, menu_y, content);
        }

    void Workspace::State::arrange_workspace()
        {
        if (!rebuild)
            {
            return;
            }
        auto const begin = std::chrono::steady_clock::now();
        rebuild          = false;
        tooltips . clear();
        RECT const client{.left = 0, .top = 0, .right = static_cast <LONG>(width), .bottom = static_cast <LONG>(height)};
        regions_        = workspace_layout(client, layout, focus_viewport, diagnostics_visible);
        auto root       = node("workspace", Role::Window, {.x = 0.0F, .y = 0.0F, .width = width, .height = height}, L"TajsEngine");
        root . on_paint = [](Item const & self, DrawList & out) { out . rectangle(self . bounds, canvas); };
        build_header(root);
        build_viewport(root);
        if (auto const b = box(regions_ . outliner); b . width > 0.0F)
            {
            build_outliner(root, b);
            }
        if (auto const b = box(regions_ . details); b . width > 0.0F && page == Panel::Inspector)
            {
            build_details(root, b);
            }
        if (auto const b = box(regions_ . details); b . width > 0.0F && page == Panel::AssetInspector)
            {
            build_asset_inspector(root, b);
            }
        if (auto const b = box(regions_ . details); b . width > 0.0F && page == Panel::SceneSettings)
            {
            build_settings(root, b);
            }
        if (auto const b = box(regions_ . assets); b . width > 0.0F)
            {
            build_content(root, b);
            }
        if (auto const b = box(regions_ . output_log); b . width > 0.0F)
            {
            build_log(root, b);
            }
        if (auto const b = box(regions_ . diagnostics); b . width > 0.0F)
            {
            build_diagnostics(root, b);
            }
        build_chrome(root);
        build_modal(root);
        build_menu(root);
        tree . replace(std::move(root));
        tree . arrange({.x = 0.0F, .y = 0.0F, .width = width, .height = height});
        ++profile . rebuilds;
        profile . rebuild_ms += std::chrono::duration <double, std::milli>(std::chrono::steady_clock::now() - begin) . count();
        if (!pending_focus . empty())
            {
            auto const id = std::exchange(pending_focus, {});
            tree . focus(id);
            }
        }

    Workspace::Workspace(platform::Window & window) : state_(std::make_unique <State>(window)) {}
    Workspace::~Workspace() = default;

    void Workspace::resize(float const w, float const h)
        {
        auto & s = *state_;
        if (w == s . width && h == s . height)
            {
            return;
            }
        s . width  = w;
        s . height = h;
        s . request();
        }

    Rect Workspace::viewport_rect()
        {
        state_ -> arrange_workspace();
        return State::box(state_ -> regions_ . viewport);
        }

    bool Workspace::viewport_interactive(Point point)
        {
        auto const & s = *state_;
        auto const v = viewport_rect();
        return !s . modal && s . menu_id . empty() && State::inside(v, point);
        }

    bool Workspace::caption_interactive(Point p) const
        {
        return !state_ -> modal && state_ -> menu_id . empty() && p . y >= 0.0F && p . y < 44.0F &&
               !(p . y >= 7.0F && p . y < 37.0F &&
                 ((p . x >= 170.0F && p . x < (state_ -> width >= full_toolbar_width ? 487.F : 244.F)) ||
                  p . x >= title_tools_start(state_ -> width)));
        }

    bool Workspace::caption_maximize(Point p) const
        {
        return !state_ -> modal && state_ -> menu_id . empty() &&
               State::inside({.x = state_ -> width - 80.0F, .y = 8.0F, .width = 32.0F, .height = 28.0F}, p);
        }

    std::optional <ui::Rect> Workspace::text_caret() const
        {
        auto const & s     = *state_;
        auto const * focus = s . tree . focused();
        if (!s . edit || !focus || focus -> id != s . edit -> id)
            {
            return std::nullopt;
            }
        auto const b = focus -> bounds;
        return s . edit -> caret_bounds({.x = b . x + 6.0F, .y = b . y, .width = b . width - 12.0F, .height = b . height});
        }

    DrawList const & Workspace::draw_list()
        {
        auto & s = *state_;
        s . arrange_workspace();
        if (s . repaint || (s . tree . dirty() & Dirty::Paint) != Dirty::None)
            {
            auto const begin = std::chrono::steady_clock::now();
            s . draws . clear();
            s . tree . draw(s . draws);
            if (auto const * hover = s . tree . hovered(); hover && s . tooltip_visible && hover -> id == s . hovered_tooltip)
                {
                if (auto const tip = s . tooltips . find(hover -> id); tip != s . tooltips . end())
                    {
                    float const      width = std::min(s . width - 8.0F, std::clamp(TextLine(tip -> second, 27.0F) . width() + 14.0F, 80.0F, 450.0F));
                    State::Box const b{
                            .x = std::clamp(hover -> bounds . x, 4.0F, std::max(4.0F, s . width - width - 4.0F)),
                            .y = std::min(hover -> bounds . bottom() + 4.0F, s . height - 35.0F),
                            .width = width,
                            .height = 28.0F
                            };
                    State::surface(s . draws, b, State::header, true);
                    State::caption(s . draws, {.x = b . x + 7.0F, .y = b . y, .width = b . width - 14.0F, .height = b . height}, tip -> second);
                    }
                }
            s . tree . clear_dirty(Dirty::Paint);
            s . repaint = false;
            ++s . profile . draws;
            s . profile . draw_ms += std::chrono::duration <double, std::milli>(std::chrono::steady_clock::now() - begin) . count();
            }
        return s . draws;
        }

    Workspace::Profile Workspace::profile() const { return state_ -> profile; }

    bool Workspace::consume_present_dirty()
        {
        auto &     s       = *state_;
        bool const pending = std::exchange(s . present_dirty, false) || (s . tree . dirty() & Dirty::Present) != Dirty::None;
        s . tree . clear_dirty(Dirty::Present);
        return pending;
        }

    bool Workspace::input(InputEvent const & event)
        {
        auto & s = *state_;
        s . arrange_workspace();
        if (event . type == InputType::KeyDown && event . key == VK_ESCAPE && !s . menu_id . empty())
            {
            s . close_menu();
            return true;
            }
        if (event . type == InputType::KeyDown && event . key == VK_ESCAPE && s . modal)
            {
            s . finish_modal(2U);
            return true;
            }
        if (event . type == InputType::KeyDown && !s . menu_id . empty() &&
            (event . key == VK_DOWN || event . key == VK_UP || event . key == VK_HOME || event . key == VK_END))
            {
            std::vector <std::size_t> items;
            for (std::size_t i = 0ULL; i < s . menu . size(); ++i)
                {
                if (s . menu[i] . enabled && s . menu_matches(s . menu[i]))
                    {
                    items . push_back(i);
                    }
                }
            if (items . empty())
                {
                return true;
                }
            auto const * focus   = s . tree . focused();
            auto const   current = std::ranges::find_if(items, [&](auto i) { return focus && s . menu[i] . id == focus -> id; });
            auto         row     = current == items . end() ? std::size_t{0ULL} : static_cast <std::size_t>(current - items . begin());
            if (event . key == VK_HOME)
                {
                row = 0ULL;
                }
            else if (event . key == VK_END)
                {
                row = items . size() - 1ULL;
                }
            else if (current != items . end() && event . key == VK_DOWN)
                {
                row = (row + 1ULL) % items . size();
                }
            else
                if (event . key == VK_UP)
                    {
                    row = (row + items . size() - 1ULL) % items . size();
                    }
            auto const selected  = items[row];
            unsigned   preceding = 0U;
            for (std::size_t i = 0ULL; i < selected; ++i)
                {
                if (s . menu_matches(s . menu[i]))
                    {
                    ++preceding;
                    }
                }
            auto const menu_top = static_cast <float>(preceding) * 28.0F;
            auto const menu_end = static_cast <float>(preceding + 1U) * 28.0F;
            s . menu_y        = std::clamp(s . menu_y, std::max(0.0F, menu_end - 360.0F), menu_top);
            s . pending_focus = s . menu[selected] . id;
            s . request();
            return true;
            }
        if (event . type == InputType::KeyDown && event . key == VK_RETURN && !s . menu_id . empty() &&
            s . search_menu && s . tree . focused() && s . tree . focused() -> id == "menu.search")
            {
            auto const entry = std::ranges::find_if(
                                                    s . menu,
                                                    [&](State::MenuItem const & item)
                                                        {
                                                        return item . enabled && s . menu_matches(item);
                                                        }
                                                   );
            if (entry != s . menu . end())
                {
                auto const choose = entry -> choose;
                s . close_menu();
                if (choose)
                    {
                    choose();
                    }
                }
            return true;
            }
        if (event . type == InputType::KeyDown && event . key >= '1' && event . key <= '9' && s . menu_id == "menu.viewport" &&
            !event . control && !event . alt && !event . shift && s . menu_search . empty())
            {
            if (auto const entry = std::ranges::find(s . menu, event . key - '0', &State::MenuItem::shortcut); entry != s . menu . end())
                {
                auto const choose = entry -> choose;
                s . close_menu();
                choose();
                }
            return true;
            }
        auto const handled = s . tree . dispatch(event);
        return handled || s . modal . has_value();
        }

    bool Workspace::input_captured() const { return state_ -> tree . captured() != nullptr; }

    void Workspace::cancel_input()
        {
        state_ -> tree . cancel();
        state_ -> request();
        }

    Tree & Workspace::semantic_tree()
        {
        state_ -> arrange_workspace();
        return state_ -> tree;
        }

    void Workspace::poll()
        {
        if (state_ -> layout . output_log_visible)
            {
            state_ -> refresh_log();
            }
        auto & s = *state_;
        auto const * hover = s . tree . hovered();
        if (hover == nullptr || !s . tooltips . contains(hover -> id))
            {
            if (!s . hovered_tooltip . empty())
                {
                s . hovered_tooltip . clear();
                s . tooltip_visible = false;
                s . request(false);
                }
            return;
            }
        auto const now = std::chrono::steady_clock::now();
        if (hover -> id != s . hovered_tooltip)
            {
            s . hovered_tooltip = hover -> id;
            s . hover_time      = now;
            s . tooltip_visible = false;
            s . request(false);
            }
        else if (!s . tooltip_visible && now - s . hover_time >= std::chrono::milliseconds(480))
            {
            s . tooltip_visible = true;
            s . request(false);
            }
        }

    std::vector <Event> Workspace::take_events()
        {
        poll();
        return std::exchange(state_ -> events, {});
        }

    void Workspace::set_scene_session(std::uint64_t const session)
        {
        if (state_ -> session == session)
            {
            return;
            }
        state_ -> commit_edit(true);
        state_ -> tree . cancel();
        state_ -> tree . focus({});
        state_ -> session = session;
        state_ -> close_menu();
        }

    void Workspace::set_view(
            std::wstring                 scene_name,
            std::wstring                 project_name,
            bool const                   dirty,
            TransformTool                tool,
            bool const                   can_undo,
            bool const                   can_redo,
            renderer::FrameOptions       frame,
            EditorPreferences const &    preferences,
            scene::LevelDocument const & document
            )
        {
        auto &     s            = *state_;
        bool const update_title = s . scene_name != scene_name || s . dirty != dirty;
        if (frame . output != s . frame . output)
            {
            s . timing . clear();
            s . gpu_timing . clear();
            s . sample_progress . clear();
            s . fallback . clear();
            }
        s . scene_name           = std::move(scene_name);
        s . project_name         = std::move(project_name);
        s . dirty                = dirty;
        s . transform_tool       = tool;
        s . can_undo             = can_undo;
        s . can_redo             = can_redo;
        s . frame                = frame;
        s . gpu_timings          = preferences . gpu_timings;
        s . meters               = preferences . always_meters;
        auto const * environment = scene::authored_environment(document);
        s . environment          = environment ? *environment : scene::Environment{};
        auto const * camera      = scene::authored_camera(document);
        s . authored_camera      = camera ? *camera : scene::Camera{};
        if (!s . gpu_timings)
            {
            s . timing . clear();
            s . gpu_timing . clear();
            }
        if (update_title)
            {
            s . update_title();
            }
        s . request();
        }

    void Workspace::set_transform_options(bool const local, bool const snap)
        {
        state_ -> local = local;
        state_ -> snap  = snap;
        state_ -> request();
        }

    void Workspace::set_status(std::wstring value)
        {
        auto & s = *state_;
        if (s . status == value)
            {
            return;
            }
        s . status = std::move(value);
        if (auto * readout = s . tree . find("status.message"))
            {
            readout -> label = s . status;
            }
        s . request(false);
        }

    void Workspace::set_render_settings(
            scene::LevelDocument const &         document,
            scene::ProjectRenderSettings const & project,
            bool const                           project_open
            )
        {
        auto & s            = *state_;
        s . authored_render = scene::resolve_render_settings(project, {.values = document . render_settings, .fields = document . render_overrides});
        s . project_open    = project_open;
        s . request();
        }

    void Workspace::set_system_load(platform::SystemLoad value)
        {
        auto & s = *state_;
        if (s . system_load == value)
            {
            return;
            }
        s . system_load = value;
        if (auto * readout = s . tree . find("status.utilization"))
            {
            readout -> label = std::format(L"GPU {}  \u00b7  CPU {}", percentage(value . gpu), percentage(value . cpu));
            }
        s . request(false);
        }

    void Workspace::set_timings(renderer::PassTimings const & timings, renderer::FramePlan const & plan, unsigned samples, float fps)
        {
        auto &     s                   = *state_;
        auto const provider            = renderer::provider_label(plan . output_producer . effective);
        bool const diagnostics_layout  = s . diagnostics_visible && s . timings . available != timings . available;
        bool const diagnostics_changed = s . diagnostics_visible &&
                                         (diagnostics_layout || s . timings . milliseconds != timings . milliseconds || s . provider !=
                                          provider);
        s . timings  = timings;
        s . provider = provider;
        std::wstring timing;
        std::wstring gpu_timing;
        std::wstring sample_progress;
        if (plan . available() && plan . requested . output == renderer::Output::PathReference)
            {
            sample_progress = std::format(L"{}/{} spp", samples, plan . requested . reference_samples);
            }
        if (plan . available() && s . gpu_timings)
            {
            if (auto const ms = std::accumulate(timings . milliseconds . begin(), timings . milliseconds . end(), 0.0); ms > 0.0)
                {
                gpu_timing = std::format(L"GPU {:.2f} ms", ms);
                }
            if (fps > 0.0F && plan . requested . output != renderer::Output::PathReference)
                {
                timing = std::format(L"{:.0f} FPS  \u00b7  {:.2f} ms", fps, 1000.0F / fps);
                }
            }
        std::wstring fallback;
        for (auto const & choice : {plan . output_producer, plan . visibility, plan . occlusion, plan . reflections, plan . diffuse})
            {
            if (choice . fallback != renderer::FrameFallback::None)
                {
                fallback = renderer::fallback_label(choice . fallback);
                break;
                }
            }
        if (timing != s . timing || gpu_timing != s . gpu_timing || sample_progress != s . sample_progress ||
            fallback != s . fallback || diagnostics_changed)
            {
            s . timing          = std::move(timing);
            s . gpu_timing      = std::move(gpu_timing);
            s . sample_progress = std::move(sample_progress);
            s . fallback        = std::move(fallback);
            if (auto * readout = s . tree . find("viewport.timing"))
                {
                readout -> label = s . timing;
                }
            if (auto * readout = s . tree . find("viewport.gpu_timing"))
                {
                readout -> label = s . gpu_timing;
                }
            if (auto * readout = s . tree . find("viewport.samples"))
                {
                readout -> label = s . sample_progress;
                }
            if (auto * readout = s . tree . find("viewport.fallback"))
                {
                readout -> label = s . fallback;
                }
            if (diagnostics_changed && !diagnostics_layout)
                {
                if (auto * readout = s . tree . find("diagnostics.provider"))
                    {
                    readout -> label = L"Provider: " + s . provider;
                    }
                for (unsigned stage = 0U; stage < timings . available . size(); ++stage)
                    {
                    if (auto * readout = s . tree . find(State::key("diagnostics.time", stage)))
                        {
                        readout -> label = std::format(L"{:.2f} ms", timings . milliseconds[stage]);
                        }
                    }
                }
            s . request(diagnostics_layout);
            }
        }

    void Workspace::show_panel(Panel page)
        {
        auto & s              = *state_;
        auto   next           = s . layout;
        next . scene_settings = page == Panel::SceneSettings;
        show_dock(next, DockPanel::Details);
        s . focus_viewport = false;
        s . details_y      = 0.0F;
        s . apply_layout(next);
        s . page = page;
        }

    void Workspace::show_asset_browser(bool const visible)
        {
        auto & s    = *state_;
        auto   next = s . layout;
        if (visible)
            {
            show_dock(next, DockPanel::Content);
            if (next . content_dock == DockSide::Bottom)
                {
                s . diagnostics_visible = false;
                }
            }
        else
            {
            next . assets_visible = false;
            }
        s . focus_viewport = false;
        s . apply_layout(next);
        }

    void Workspace::toggle_asset_browser()
        {
        show_asset_browser(state_ -> focus_viewport || !state_ -> layout . assets_visible);
        }

    void Workspace::toggle_output_log()
        {
        auto & s                  = *state_;
        auto   next               = s . layout;
        next . output_log_visible = s . focus_viewport || !next . output_log_visible;
        if (next . output_log_visible && next . content_dock == DockSide::Bottom)
            {
            next . assets_visible = false;
            }
        s . diagnostics_visible = false;
        s . focus_viewport      = false;
        s . apply_layout(next);
        }

    void Workspace::toggle_diagnostics()
        {
        auto & s                = *state_;
        auto   next             = s . layout;
        s . diagnostics_visible = s . focus_viewport || !s . diagnostics_visible;
        if (s . diagnostics_visible)
            {
            next . output_log_visible = false;
            if (next . content_dock == DockSide::Bottom)
                {
                next . assets_visible = false;
                }
            }
        s . focus_viewport = false;
        s . apply_layout(next);
        }

    void Workspace::toggle_viewport_focus()
        {
        state_ -> focus_viewport = !state_ -> focus_viewport;
        state_ -> request();
        }

    void Workspace::search_outliner()
        {
        auto & s    = *state_;
        auto   next = s . layout;
        show_dock(next, DockPanel::Outliner);
        s . focus_viewport = false;
        s . apply_layout(next);
        s . arrange_workspace();
        s . tree . focus("outliner.search");
        }

    void                         Workspace::restore_layout(WorkspacePreferences preferences) { state_ -> apply_layout(preferences, false); }
    WorkspacePreferences const & Workspace::layout_preferences() const { return state_ -> layout; }

    void Workspace::show_open_menu()
        {
        auto &     s     = *state_;
        auto const entry = [&s](Action action, std::wstring name = {}, bool const enabled = true)
            {
            if (name . empty())
                {
                name = command_menu_label(action);
                }
            return State::MenuItem{
                    .id = action_id(action) + ".menu",
                    .label = std::move(name),
                    .choose = [&s, action] { s . send({.action = action}); },
                    .enabled = enabled
                    };
            };
        s . open_menu(
                      "menu.file",
                      {.x = 171.0F, .y = 8.0F, .width = 72.0F, .height = 28.0F},
                      {
                      entry(Action::OpenFile),
                      entry(Action::NewScene),
                      entry(Action::Save),
                      entry(Action::SaveAs),
                      entry(Action::SaveProject),
                      entry(Action::Undo, {}, s . can_undo),
                      entry(Action::Redo, {}, s . can_redo),
                      entry(Action::AddMenu, L"Add entity\u2026"),
                      entry(Action::ProjectScenes, L"Project levels\u2026"),
                      entry(Action::Settings, L"Level settings"),
                      entry(Action::ProjectSettings, {}, s . project_open),
                      entry(Action::UseCamera, L"Set level camera from viewport")
                      }
                     );
        }

    void Workspace::show_add_menu()
        {
        auto &     s     = *state_;
        auto const entry = [&s](Action action, std::wstring name, bool const enabled = true)
            {
            return State::MenuItem{
                    .id = action_id(action) + ".menu",
                    .label = std::move(name),
                    .choose = [&s, action] { s . send({.action = action}); },
                    .enabled = enabled
                    };
            };
        auto anchor = Rect{.x = 171.0F, .y = 8.0F, .width = 72.0F, .height = 28.0F};
        if (auto const * add = s . tree . find("title.add"))
            {
            anchor = add -> bounds;
            }
        s . open_menu(
                      "menu.add",
                      anchor,
                      {
                      entry(Action::AddBox, L"Box"),
                      entry(Action::AddColumn, L"Column"),
                      entry(Action::AddGroup, L"Group"),
                      entry(Action::AddPointLight, L"Point light"),
                      entry(Action::AddSpotLight, L"Spotlight"),
                      {
                      .id = "add.import_mesh",
                      .label = L"Import glTF / GLB\u2026",
                      .choose = [&s] { s . send_asset({.action = AssetAction::Import, .kind = assets::AssetKind::StaticMesh}); },
                      .enabled = !s . assets_busy
                      }
                      }
                     );
        }

    void Workspace::show_layout_menu()
        {
        auto &                        s = *state_;
        std::vector <State::MenuItem> menu;
        auto const                    preset = [&s](bool const rendering)
            {
            auto next                 = s . layout;
            next . outliner_visible   = !rendering;
            next . assets_visible     = false;
            next . output_log_visible = false;
            next . scene_settings     = rendering;
            show_dock(next, DockPanel::Details);
            s . focus_viewport      = false;
            s . diagnostics_visible = false;
            s . apply_layout(next);
            };
        menu . push_back({.id = "menu.layout.edit", .label = L"Scene editing layout", .choose = [preset] { preset(false); }});
        menu . push_back({.id = "menu.layout.render", .label = L"Rendering layout", .choose = [preset] { preset(true); }});
        menu . push_back({.id = "menu.layout.log", .label = L"Toggle Output Log", .choose = [this] { toggle_output_log(); }});
        menu . push_back(
                         {
                         .id = "menu.layout.reset",
                         .label = L"Reset layout",
                         .choose = [&s]
                             {
                             s . focus_viewport      = false;
                             s . diagnostics_visible = false;
                             s . apply_layout({});
                             }
                         }
                        );
        for (auto const panel : {DockPanel::Outliner, DockPanel::Details, DockPanel::Content})
            {
            auto const name    = std::wstring(pane_names[static_cast <unsigned>(panel)]);
            bool const visible = panel == DockPanel::Outliner ?
                                     s . layout . outliner_visible :
                                     panel == DockPanel::Details ?
                                         s . layout . details_visible :
                                         s . layout . assets_visible;
            menu . push_back(
                             {
                             .id = State::key("menu.layout.toggle", static_cast <unsigned>(panel)),
                             .label = (visible ? L"Hide " : L"Show ") + name,
                             .choose = [&s, panel, visible]
                                 {
                                 auto next = s . layout;
                                 if (!visible)
                                     {
                                     show_dock(next, panel);
                                     if (panel == DockPanel::Content && next . content_dock == DockSide::Bottom)
                                         {
                                         s . diagnostics_visible = false;
                                         }
                                     }
                                 else
                                     {
                                     switch (panel)
                                         {
                                         case DockPanel::Outliner:
                                             next . outliner_visible = false;
                                             break;
                                         case DockPanel::Details:
                                             next . details_visible = false;
                                             break;
                                         case DockPanel::Content:
                                             next . assets_visible = false;
                                             break;
                                         }
                                     }
                                 s . focus_viewport = false;
                                 s . apply_layout(next);
                                 }
                             }
                            );
            for (auto const side : {DockSide::Left, DockSide::Right, DockSide::Bottom})
                {
                if (side == DockSide::Bottom && panel != DockPanel::Content)
                    {
                    continue;
                    }
                auto const suffix = side == DockSide::Left ? L" left" : side == DockSide::Right ? L" right" : L" bottom";
                menu . push_back(
                                 {
                                 .id = State::key("menu.layout.dock", 3U * static_cast <unsigned>(panel) + static_cast <unsigned>(side)),
                                 .label = L"Dock " + name + suffix,
                                 .choose = [&s, panel, side]
                                     {
                                     auto next = s . layout;
                                     show_dock(next, panel, side);
                                     s . focus_viewport = false;
                                     if (side == DockSide::Bottom)
                                         {
                                         s . diagnostics_visible = false;
                                         }
                                     s . apply_layout(next);
                                     }
                                 }
                                );
                }
            }
        s . open_menu("menu.layout", {.x = s . width - 327.0F, .y = 8.0F, .width = 63.0F, .height = 28.0F}, std::move(menu));
        }

    void Workspace::show_view_picker()
        {
        auto &                        s = *state_;
        std::vector <State::MenuItem> items;
        unsigned                      shortcut = 1U;
        for (auto value : renderer::viewport_outputs)
            {
            auto const   index = static_cast <int>(value);
            auto const & info  = view_catalog::hint(value);
            items . push_back(
                              {
                              .id = State::key("output", index),
                              .label = renderer::outputs[index] . name,
                              .choose = [&s, index] { s . send({.action = Action::SetOutput, .index = index}); },
                              .enabled = true,
                              .keywords = info . keywords,
                              .tooltip = info . legend,
                              .shortcut = shortcut <= 9U ? shortcut : 0U
                              }
                             );
            ++shortcut;
            }
        auto const   viewport = viewport_rect();
        auto const * picker   = s . tree . find(action_id(Action::ViewModeMenu));
        s . open_menu("menu.viewport", picker ? picker -> bounds : viewport, std::move(items), true);
        s . arrange_workspace();
        s . tree . focus("menu.search");
        }

    void Workspace::set_project_scene_tabs(ProjectLevels const & project, std::filesystem::path const & path)
        {
        auto & s = *state_;
        if (s . project_scenes == project . scenes && s . active_scene == path && s . dirty_scenes == project . dirty_scenes)
            {
            return;
            }
        s . project_scenes = project . scenes;
        s . dirty_scenes   = project . dirty_scenes;
        s . active_scene   = path;
        std::erase_if(
                      s . closed_scene_tabs,
                      [&](auto const & closed)
                          {
                          return closed == path || std::ranges::find(project . scenes, closed) == project . scenes . end();
                          }
                     );
        s . request();
        }

    void Workspace::hide_project_scene_tab(std::filesystem::path const & scene)
        {
        auto & s = *state_;
        if (std::ranges::find(s . project_scenes, scene) != s . project_scenes . end())
            {
            s . closed_scene_tabs . push_back(scene);
            s . request();
            }
        }

    void Workspace::show_project_scenes(ProjectLevels const & project, std::filesystem::path const & active, bool const from_tabs)
        {
        auto &                        s = *state_;
        std::vector <State::MenuItem> items;
        for (std::size_t i = 0ULL; i < project . scenes . size(); ++i)
            {
            auto const & path  = project . scenes[i];
            auto         title = path . filename() . wstring();
            if (std::ranges::contains(project . dirty_scenes, path))
                {
                title += L" *";
                }
            if (path == project . startup_scene)
                {
                title += L" (startup)";
                }
            if (path == active)
                {
                title += L" \u2713";
                }
            items . push_back(
                              {
                              .id = State::key("menu.scene", i),
                              .label = std::move(title),
                              .choose = [&s, i] { s . send({.action = Action::OpenProjectScene, .index = static_cast <int>(i)}); }
                              }
                             );
            }
        if (items . empty())
            {
            items . push_back({.id = "menu.scenes.empty", .label = L"No levels in this project", .choose = {}, .enabled = false});
            }
        auto const * browse = from_tabs ? s . tree . find("scene.browse") : nullptr;
        s . open_menu("menu.scenes", browse ? browse -> bounds : State::Box{.x = 171.0F, .y = 8.0F, .width = 72.0F, .height = 28.0F}, std::move(items));
        }

    void Workspace::show_parent_menu(scene::LevelDocument const & document, int const selection)
        {
        auto & s = *state_;
        if (selection < 0 || static_cast <std::size_t>(selection) >= document . objects . size())
            {
            return;
            }
        auto const hierarchy = scene_outliner(document);
        auto const row       = std::ranges::find(hierarchy, static_cast <std::size_t>(selection), &OutlinerEntry::object);
        if (row == hierarchy . end())
            {
            return;
            }
        auto const subtree_end = std::find_if(
                                              row + 1,
                                              hierarchy . end(),
                                              [&](auto const & entry) { return entry . depth <= row -> depth; }
                                             );
        std::vector <State::MenuItem> menu{{.id = "parent.root", .label = L"Level root", .choose = [&s] { s . send({
                .action = Action::SetParent,
                .index = no_selection
                }); }}};
        for (auto it = hierarchy . begin(); it != hierarchy . end(); ++it)
            {
            if (it >= row && it < subtree_end)
                {
                continue;
                }
            auto const   i      = static_cast <int>(it -> object);
            auto const & object = document . objects[i];
            auto         label  = std::wstring(std::min(it -> depth, 8U) * 2U, L' ') + wide(object . name);
            menu . push_back({
                    .id = State::key("parent.entity", object . id),
                    .label = std::move(label),
                    .choose = [&s, i] { s . send({.action = Action::SetParent, .index = i}); }
                    });
            }
        auto const b = State::box(s . regions_ . outliner);
        s . open_menu("menu.parent", {.x = b . x + 12.0F, .y = b . y + b . height - 34.0F, .width = 92.0F, .height = 29.0F}, std::move(menu));
        }
    } // namespace tajs::editor
