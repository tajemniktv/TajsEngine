#include "editor/workspace_internal.h"

#include "editor/scene_tools.h"
#include "editor/view_catalog.h"
#include "engine/scene/material_properties.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <format>
#include <numeric>
#include <utility>

namespace tajs::editor {
using namespace ui;

namespace {
constexpr std::array pane_names{L"Outliner", L"Details", L"Content"};
constexpr ui::Rect viewport_tools{7, 7, 344, 33};
constexpr float full_toolbar_width = 1160;
constexpr float compact_title_width = 980;
constexpr float title_tools_start(float width) { return width - (width < compact_title_width ? 326 : 464); }

ui::Rect viewport_toolbar(ui::Rect viewport) {
    return {viewport.x + viewport_tools.x, viewport.y + viewport_tools.y,
            std::max(0.f, std::min(viewport_tools.width, viewport.width - 14)), viewport_tools.height};
}

std::wstring percentage(int value) {
    return value < 0 ? L"\u2014" : std::format(L"{}%", value);
}

WorkspacePreferences &show_dock(WorkspacePreferences &layout, DockPanel panel, std::optional<DockSide> side = {}) {
    bool *visible = nullptr;
    DockSide *dock = nullptr;
    switch (panel) {
        case DockPanel::Outliner: visible = &layout.outliner_visible; dock = &layout.outliner_dock; break;
        case DockPanel::Details: visible = &layout.details_visible; dock = &layout.details_dock; break;
        case DockPanel::Content: visible = &layout.assets_visible; dock = &layout.content_dock; break;
    }
    *visible = true;
    *dock = side.value_or(*dock);
    switch (*dock) {
        case DockSide::Left: layout.left_dock_tab = panel; break;
        case DockSide::Right: layout.right_dock_tab = panel; break;
        case DockSide::Bottom: layout.output_log_visible = false; break;
    }
    return layout;
}

std::string action_id(Action action) { return std::format("command.{}", static_cast<unsigned>(action)); }

} // namespace

std::wstring Workspace::State::number(float value) { return std::format(L"{:.6g}", value); }

bool Workspace::State::matches(std::wstring_view value, std::wstring_view query) {
    return query.empty() || std::search(value.begin(), value.end(), query.begin(), query.end(),
        [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); }) != value.end();
}

std::string Workspace::State::key(std::string_view group, std::size_t id) { return std::format("{}.{}", group, id); }

Workspace::State::Item Workspace::State::node(std::string id, Role role, Box b, std::wstring label) {
    Item result;
    result.id = std::move(id);
    result.label = std::move(label);
    result.role = role;
    result.placement = b;
    return result;
}

void Workspace::State::surface(DrawList &out, Box b, Color color, bool outline) {
    const float radius = std::min(6.0f, std::min(b.width, b.height) * .25f);
    if (outline) {
        out.rectangle(b, border, radius);
        b = {b.x + 1, b.y + 1, b.width - 2, b.height - 2};
    }
    if (b.width > 0 && b.height > 0) {
        out.rectangle(b, color, std::max(0.0f, radius - (outline ? 1.0f : 0.0f)));
    }
}

void Workspace::State::caption(DrawList &out, Box b, std::wstring_view value, Color color, bool heading) {
    if (b.width > 0 && b.height > 0 && !value.empty()) {
        out.push_clip(b);
        out.text(b, value, heading ? 15.0f : 13.0f, color, heading);
        out.pop_clip();
    }
}

Workspace::State::Item &Workspace::State::region(Item &parent, std::string id, Role role, Box b, std::wstring name, Color color) {
    auto item = node(std::move(id), role, b, std::move(name));
    item.on_paint = [color](const Item &self, DrawList &out) { surface(out, self.bounds, color, true); };
    return parent.add(std::move(item));
}

Workspace::State::Item &Workspace::State::label(Item &parent, std::string id, Box b, std::wstring value, Color color, bool heading) {
    auto item = node(std::move(id), Role::Label, b, std::move(value));
    item.on_paint = [color, heading](const Item &self, DrawList &out) { caption(out, self.bounds, self.label, color, heading); };
    return parent.add(std::move(item));
}

Workspace::State::Item &Workspace::State::button(Item &parent, std::string id, Box b, std::wstring title,
                                                std::function<void()> activate, bool enabled, bool active,
                                                Role role, std::wstring value) {
    auto item = node(std::move(id), role, b, std::move(title));
    item.enabled = enabled;
    item.value = std::move(value);
    item.on_paint = [active](const Item &self, DrawList &out) {
        const auto fill = active ? accent : (self.hovered ? selected : field);
        surface(out, self.bounds, fill, self.focused);
        auto b = self.bounds;
        b.x += 8;
        b.width -= 15;
        std::wstring title = self.label;
        if (!self.value.empty() && self.role == Role::Toggle) title += L"  " + self.value;
        caption(out, b, title, !self.enabled ? muted : active ? canvas : text);
    };
    ui::bind_button(item, std::move(activate));
    if (!item.label.empty() && !item.value.empty() && item.role != Role::Toggle) tooltips[item.id] = item.value;
    return parent.add(std::move(item));
}

Workspace::State::Item &Workspace::State::command(Item &parent, Box b, std::wstring title, Action action, bool enabled, bool active) {
    return button(parent, action_id(action), b, std::move(title), [this, action] { send({action}); }, enabled, active);
}

void Workspace::State::commit_edit(bool discard) {
    if (!edit) return;
    auto previous = std::exchange(edit, std::nullopt);
    if (!discard && previous->text != previous->original) previous->commit(previous->text);
    request();
}

bool Workspace::State::write_clipboard(std::wstring_view contents) const {
    const auto bytes = (contents.size() + 1) * sizeof(wchar_t);
    const auto storage = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!storage) return false;
    if (auto *target = static_cast<wchar_t *>(GlobalLock(storage))) {
        std::memcpy(target, contents.data(), contents.size() * sizeof(wchar_t));
        target[contents.size()] = L'\0';
        GlobalUnlock(storage);
        if (OpenClipboard(window.handle())) {
            const bool assigned = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, storage);
            CloseClipboard();
            if (assigned) return true;
        }
    }
    GlobalFree(storage);
    return false;
}

std::wstring Workspace::State::read_clipboard() const {
    if (!OpenClipboard(window.handle())) return {};
    std::wstring contents;
    if (const auto storage = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto source = static_cast<const wchar_t *>(GlobalLock(storage))) {
            const auto end = source + GlobalSize(storage) / sizeof(wchar_t);
            contents.assign(source, std::find(source, end, L'\0'));
            GlobalUnlock(storage);
        }
    }
    CloseClipboard();
    std::erase_if(contents, [](wchar_t c) { return c == L'\r' || c == L'\n' || c == L'\t'; });
    return contents;
}

Workspace::State::Item &Workspace::State::edit_field(Item &parent, std::string id, Box b, std::wstring title,
                                                      std::wstring value, std::function<void(std::wstring)> commit,
                                                      bool enabled, bool live_edit) {
    auto item = node(std::move(id), Role::TextField, b, std::move(title));
    item.value = edit && edit->id == item.id ? edit->text : value;
    item.enabled = enabled;
    item.focusable = true;
    item.actions = {ui::Action::Focus, ui::Action::SetValue};
    item.on_paint = [this](const Item &self, DrawList &out) {
        surface(out, self.bounds, field, self.focused);
        const auto b = Box{self.bounds.x + 6, self.bounds.y, self.bounds.width - 12, self.bounds.height};
        const auto *current = edit && edit->id == self.id ? &*edit : nullptr;
        if (current && !b.empty()) {
            current->paint(out, b, text, selected, accent);
        } else {
            caption(out, b, self.value.empty() ? self.label : self.value, self.value.empty() || !self.enabled ? muted : text);
        }
    };
    item.on_input = [this, value, commit, live_edit](Item &self, const InputEvent &event) {
        const auto b = Box{self.bounds.x + 6, self.bounds.y, self.bounds.width - 12, self.bounds.height};
        if (event.type == InputType::FocusGained ||
            (event.type == InputType::PointerDown && event.button == PointerButton::Left)) {
            if (!edit || edit->id != self.id) {
                commit_edit(false);
                edit.emplace(self.id, value, live_edit ? std::function<void(std::wstring)>{[](auto) {}} : commit);
            }
            if (event.type == InputType::PointerDown && edit->composition.empty()) {
                const ui::TextLine line(edit->text, b.height);
                edit->caret = line.hit(event.position.x - b.x + edit->scroll, event.position.y - b.y);
                if (!event.shift) edit->anchor = edit->caret;
                if (event.clicks > 1 && !edit->text.empty()) {
                    auto first = std::min(edit->caret, edit->text.size() - 1);
                    auto last = first + 1;
                    const bool word = std::iswalnum(edit->text[first]) || edit->text[first] == L'_';
                    const auto matches = [word](wchar_t c) { return (std::iswalnum(c) || c == L'_') == word; };
                    while (first && matches(edit->text[first - 1])) --first;
                    while (last < edit->text.size() && matches(edit->text[last])) ++last;
                    edit->anchor = first;
                    edit->caret = last;
                }
                edit->reveal(b);
                request(false);
                return event.clicks > 1 ? InputReply::Handled : InputReply::Capture;
            }
            edit->reveal(b);
            request(false);
            return InputReply::Handled;
        }
        if (!edit || edit->id != self.id) return InputReply::Ignored;
        if (event.type == InputType::FocusLost) {
            commit_edit(false);
            return InputReply::Handled;
        }
        auto &entry = *edit;
        if (event.type == InputType::PointerUp && self.captured) return InputReply::Release;
        if (event.type == InputType::PointerMove && self.captured && entry.composition.empty()) {
            const ui::TextLine line(entry.text, b.height);
            entry.caret = line.hit(event.position.x - b.x + entry.scroll, event.position.y - b.y);
            entry.reveal(b);
            request(false);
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
            entry.replace(event.type == InputType::CompositionCommit || !event.text.empty()
                              ? event.text : std::wstring_view(&event.character, 1));
            changed = true;
        } else if (event.type == InputType::KeyDown) {
            switch (event.key) {
                case VK_RETURN: commit_edit(false); tree.focus({}); return InputReply::Handled;
                case VK_ESCAPE:
                    if (live_edit) commit(entry.original);
                    commit_edit(true);
                    tree.focus({});
                    return InputReply::Handled;
                case VK_LEFT:
                    entry.caret = !event.shift && entry.caret != entry.anchor ? std::min(entry.caret, entry.anchor) :
                                  ui::TextLine(entry.text, b.height).previous(entry.caret);
                    if (!event.shift) entry.anchor = entry.caret;
                    break;
                case VK_RIGHT:
                    entry.caret = !event.shift && entry.caret != entry.anchor ? std::max(entry.caret, entry.anchor) :
                                  ui::TextLine(entry.text, b.height).next(entry.caret);
                    if (!event.shift) entry.anchor = entry.caret;
                    break;
                case VK_HOME:
                    entry.caret = 0;
                    if (!event.shift) entry.anchor = entry.caret;
                    break;
                case VK_END:
                    entry.caret = entry.text.size();
                    if (!event.shift) entry.anchor = entry.caret;
                    break;
                case 'A':
                    if (!event.control) return InputReply::Ignored;
                    entry.anchor = 0; entry.caret = entry.text.size();
                    break;
                case 'C': case 'X': {
                    if (!event.control) return InputReply::Ignored;
                    const auto first = std::min(entry.anchor, entry.caret);
                    const auto last = std::max(entry.anchor, entry.caret);
                    if (last > first && write_clipboard(std::wstring_view(entry.text).substr(first, last - first)) && event.key == 'X') {
                        entry.checkpoint();
                        entry.replace({});
                        changed = true;
                    }
                    break;
                }
                case 'V': {
                    if (!event.control) return InputReply::Ignored;
                    const auto pasted = read_clipboard();
                    if (!pasted.empty()) {
                        entry.checkpoint();
                        entry.replace(pasted);
                        changed = true;
                    }
                    break;
                }
                case 'Z': case 'Y': {
                    if (!event.control) return InputReply::Ignored;
                    changed = entry.restore(event.key == 'Y' || event.shift);
                    break;
                }
                case VK_BACK:
                    if (entry.anchor == entry.caret && !entry.caret) return InputReply::Handled;
                    entry.checkpoint();
                    if (entry.anchor == entry.caret) entry.anchor = ui::TextLine(entry.text, b.height).previous(entry.caret);
                    entry.replace({});
                    changed = true;
                    break;
                case VK_DELETE:
                    if (entry.anchor == entry.caret && entry.caret == entry.text.size()) return InputReply::Handled;
                    entry.checkpoint();
                    if (entry.anchor == entry.caret) entry.anchor = ui::TextLine(entry.text, b.height).next(entry.caret);
                    entry.replace({});
                    changed = true;
                    break;
                default: return InputReply::Ignored;
            }
        } else {
            return InputReply::Ignored;
        }
        entry.reveal(b);
        self.value = entry.text;
        if (changed && live_edit) commit(entry.text);
        request(false);
        return InputReply::Handled;
    };
    item.on_action = [this, commit](Item &self, ui::Action action, std::wstring_view value) {
        if (action != ui::Action::SetValue) return false;
        if (edit && edit->id == self.id) {
            commit_edit(true);
            tree.focus({});
        }
        commit(std::wstring(value));
        return true;
    };
    return parent.add(std::move(item));
}

void Workspace::State::slider(Item &parent, std::string id, Box b, std::wstring title, float value,
                              std::function<void(float)> commit, bool enabled) {
    auto item = node(std::move(id), Role::Slider, b, std::move(title));
    item.value = number(slide && slide->id == item.id ? slide->pending : value);
    item.enabled = enabled;
    item.focusable = true;
    item.actions = {ui::Action::Focus, ui::Action::SetValue, ui::Action::Increment, ui::Action::Decrement};
    item.on_paint = [this, value](const Item &self, DrawList &out) {
        const auto b = self.bounds;
        const auto f = std::clamp(slide && slide->id == self.id ? slide->pending : value, 0.0f, 1.0f);
        const auto y = b.y + b.height * .5f;
        surface(out, {b.x + 5, y - 2, b.width - 10, 4}, border);
        surface(out, {b.x + 5, y - 2, (b.width - 10) * f, 4}, accent);
        surface(out, {b.x + 1 + (b.width - 10) * f, y - 5, 9, 10}, self.enabled ? accent : muted, self.focused);
    };
    item.on_input = [this, value, commit](Item &self, const InputEvent &event) {
        const auto relative = [&] {
            const auto b = self.bounds;
            return std::round(std::clamp((event.position.x - b.x - 5) / std::max(1.0f, b.width - 10), 0.0f, 1.0f) * 100) * .01f;
        };
        if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
            slide = SliderEdit{self.id, relative()};
            request();
            return InputReply::Capture;
        }
        if (slide && slide->id == self.id) {
            if (event.type == InputType::PointerMove) {
                slide->pending = relative();
                request();
                return InputReply::Handled;
            }
            if (event.type == InputType::PointerUp && event.button == PointerButton::Left) {
                const auto pending = slide->pending;
                slide.reset();
                if (std::abs(pending - value) > .0001f) commit(pending);
                request();
                return InputReply::Release;
            }
            if (event.type == InputType::PointerCancel || (event.type == InputType::KeyDown && event.key == VK_ESCAPE)) {
                slide.reset();
                request();
                return InputReply::Release;
            }
        }
        if (event.type == InputType::KeyDown && (event.key == VK_LEFT || event.key == VK_RIGHT)) {
            commit(std::clamp(value + (event.key == VK_LEFT ? -.01f : .01f), 0.0f, 1.0f));
            return InputReply::Handled;
        }
        return InputReply::Ignored;
    };
    item.on_action = [value, commit](Item &, ui::Action action, std::wstring_view input) {
        if (action == ui::Action::Increment || action == ui::Action::Decrement) {
            commit(std::clamp(value + (action == ui::Action::Increment ? .01f : -.01f), 0.0f, 1.0f));
            return true;
        }
        if (action != ui::Action::SetValue) return false;
        auto str = std::wstring(input);
        wchar_t *end = nullptr;
        const auto amount = std::wcstof(str.c_str(), &end);
        if (end == str.c_str() || *end || !std::isfinite(amount) || amount < 0 || amount > 1) return false;
        commit(amount);
        return true;
    };
    parent.add(std::move(item));
}

Workspace::State::Item &Workspace::State::scroll(Item &parent, std::string id, Box b, std::wstring title, float &offset,
                                                  float content_height) {
    const auto maximum = std::max(0.0f, content_height - b.height);
    offset = std::clamp(offset, 0.0f, maximum);
    auto item = node(std::move(id), Role::Panel, b, std::move(title));
    item.clip_children = true;
    item.on_input = [this, &offset, maximum](Item &, const InputEvent &event) {
        if (event.type != InputType::Wheel) return InputReply::Ignored;
        offset = std::clamp(offset - event.wheel * 42, 0.0f, maximum);
        request();
        return InputReply::Handled;
    };
    return parent.add(std::move(item));
}

void Workspace::State::scrollbar(Item &parent, std::string id, Box b, float &offset, float content_height) {
    if (content_height <= b.height) return;
    const auto maximum = content_height - b.height;
    const auto thumb = std::clamp(b.height * b.height / content_height, 14.0f, b.height);
    auto item = node(std::move(id), Role::ScrollBar, b, L"Scroll");
    item.value = number(offset);
    item.actions = {ui::Action::Increment, ui::Action::Decrement, ui::Action::SetValue};
    item.on_paint = [thumb, maximum, &offset](const Item &self, DrawList &out) {
        const auto b = self.bounds;
        surface(out, b, canvas);
        surface(out, {b.x + 2, b.y + (b.height - thumb) * offset / maximum, b.width - 4, thumb},
                self.hovered || self.captured ? accent : selected);
    };
    item.on_input = [this, &offset, thumb, maximum](Item &self, const InputEvent &event) {
        const auto track = [&] {
            const auto b = self.bounds;
            offset = maximum * std::clamp((event.position.y - b.y - thumb / 2) / std::max(1.0f, b.height - thumb), 0.0f, 1.0f);
            request();
        };
        if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
            track();
            return InputReply::Capture;
        }
        if (self.captured && event.type == InputType::PointerMove) {
            track();
            return InputReply::Handled;
        }
        if (self.captured && event.type == InputType::PointerUp) return InputReply::Release;
        if (event.type == InputType::Wheel) {
            offset = std::clamp(offset - event.wheel * 42, 0.0f, maximum);
            request();
            return InputReply::Handled;
        }
        return InputReply::Ignored;
    };
    item.on_action = [this, &offset, maximum](Item &, ui::Action action, std::wstring_view value) {
        float next = offset;
        if (action == ui::Action::Increment) next += 42;
        else if (action == ui::Action::Decrement) next -= 42;
        else if (action == ui::Action::SetValue) {
            const auto input = std::wstring(value);
            wchar_t *end = nullptr;
            next = std::wcstof(input.c_str(), &end);
            if (end == input.c_str() || *end || !std::isfinite(next)) return false;
        } else return false;
        offset = std::clamp(next, 0.0f, maximum);
        request();
        return true;
    };
    parent.add(std::move(item));
}

void Workspace::State::splitter(Item &parent, Box b, Splitter kind) {
    if (b.width <= 0 || b.height <= 0) return;
    auto item = node(key("dock.splitter", static_cast<unsigned>(kind)), Role::Splitter, b, L"Resize dock");
    item.on_paint = [](const Item &self, DrawList &out) {
        if (self.hovered || self.captured) surface(out, self.bounds, selected);
    };
    item.on_input = [this, kind](Item &self, const InputEvent &event) {
        if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
            splitter_start = event.position;
            before_split = layout;
            return InputReply::Capture;
        }
        if (splitter_start && self.captured && event.type == InputType::PointerMove) {
            auto target = before_split;
            const auto dx = static_cast<int>(event.position.x - splitter_start->x);
            const auto dy = static_cast<int>(event.position.y - splitter_start->y);
            if (kind == Splitter::LeftDock) target.left_dock_width = std::clamp(target.left_dock_width + dx, 160, 4096);
            if (kind == Splitter::RightDock) target.right_dock_width = std::clamp(target.right_dock_width - dx, 160, 4096);
            if (kind == Splitter::Drawer) {
                auto &h = target.output_log_visible || diagnostics_visible ? target.output_log_height : target.assets_height;
                h = std::clamp(h - dy, 124, 4096);
            }
            apply_layout(target, false);
            return InputReply::Handled;
        }
        if (splitter_start && (event.type == InputType::PointerUp || event.type == InputType::PointerCancel)) {
            splitter_start.reset();
            if (event.type == InputType::PointerCancel) apply_layout(before_split, false);
            else if (before_split != layout) send({Action::SaveWorkspaceLayout});
            return InputReply::Release;
        }
        return InputReply::Ignored;
    };
    parent.add(std::move(item));
}

void Workspace::State::send(Event event, bool scoped) {
    if (scoped) event.scene_session = session;
    events.push_back(std::move(event));
}

void Workspace::State::update_title() {
    window.title(scene_name + (dirty ? L" * - TajsEngine" : L" - TajsEngine"));
}

void Workspace::State::request(bool needs_layout) {
    rebuild |= needs_layout;
    repaint = present_dirty = true;
}

void Workspace::State::apply_layout(WorkspacePreferences value, bool persist) {
    if (layout != value) {
        layout = value;
        page = layout.scene_settings ? Panel::SceneSettings : Panel::Inspector;
        if (persist) send({Action::SaveWorkspaceLayout});
    }
    request();
}

void Workspace::State::build_header(Item &root) {
    auto &title = region(root, "workspace.title", Role::Group, {0, 0, width, 44}, L"Title bar", header);
    label(title, "title.brand", {16, 0, 140, 44}, L"T  TajsEngine", text, true);
    command(title, {171, 8, 72, 28}, L"File  \u2304", Action::Open);
    if (width >= full_toolbar_width) {
        command(title, {252, 8, 67, 28}, L"Save", Action::Save);
        auto &undo = command(title, {326, 8, 36, 28}, L"\u21b6", Action::Undo, can_undo);
        tooltips[undo.id] = L"Undo (Ctrl+Z)";
        auto &redo = command(title, {368, 8, 36, 28}, L"\u21b7", Action::Redo, can_redo);
        tooltips[redo.id] = L"Redo (Ctrl+Y)";
        button(title, "title.add", {412, 8, 74, 28}, L"+ Add  \u2304", [this] { send({Action::AddMenu}); });
    }
    const float controls = title_tools_start(width);
    const float label_x = std::max(width >= full_toolbar_width ? 506.f : 254.f, width * .5f - 110);
    if (controls > label_x + 90) {
        label(title, "title.project", {label_x, 0, std::min(200.f, controls - label_x - 10), 44}, project_name);
    }
    command(title, {controls, 8, 57, 28}, L"Focus", Action::ToggleViewportFocus, true, focus_viewport);
    command(title, {controls + 63, 8, 68, 28}, L"Editor", Action::EditorSettings);
    command(title, {controls + 137, 8, 63, 28}, L"Layout", Action::LayoutMenu);
    if (width >= compact_title_width) {
        command(title, {controls + 206, 8, 127, 28}, L"Scene settings", Action::Settings, true, page == Panel::SceneSettings);
    }
    button(title, "title.minimize", {width - 118, 8, 32, 28}, L"\u2212", [this] {
        PostMessageW(window.handle(), WM_SYSCOMMAND, SC_MINIMIZE, 0);
    }).value = L"Minimize window";
    button(title, "title.maximize", {width - 80, 8, 32, 28}, IsZoomed(window.handle()) ? L"\u2750" : L"\u25a1", [this] {
        PostMessageW(window.handle(), WM_SYSCOMMAND, IsZoomed(window.handle()) ? SC_RESTORE : SC_MAXIMIZE, 0);
    }).value = IsZoomed(window.handle()) ? L"Restore window" : L"Maximize window";
    command(title, {width - 42, 8, 32, 28}, L"\u00d7", Action::Close).value = L"Close window";

    auto &tabs = region(root, "workspace.scenes", Role::TabList, {7, 48, width - 14, 31}, L"Scene tabs", header);
    tabs.clip_children = true;
    float x = 4;
    bool active_found = false;
    for (std::size_t i = 0; i < project.scenes.size(); ++i) {
        auto name = project.scenes[i].stem().wstring();
        const auto active = project.scenes[i] == active_scene;
        active_found |= active;
        if (active && dirty) name += L" *";
        const float tab_width = std::clamp(23.0f + TextLine(name, 27).width(), 68.0f, 150.0f);
        if (x + tab_width > width - 100) break;
        button(tabs, "scene.tab." + utf8(project.scenes[i].generic_wstring()), {x, 2, tab_width, 27}, std::move(name),
               [this, i] { send({Action::OpenProjectScene, static_cast<int>(i)}); }, true, active, Role::Tab);
        x += tab_width + 4;
    }
    if (!active_found && x + 120 < width - 100 && !scene_name.empty()) {
        auto name = scene_name + (dirty ? L" *" : L"");
        button(tabs, "scene.current", {x, 2, 116, 27}, std::move(name), [] {}, true, true, Role::Tab);
        x += 120;
    }
    if (project.scenes.size() > 0) {
        button(tabs, "scene.browse", {x, 2, 72, 27}, L"Scenes", [this] { send({Action::ProjectScenes, 1}); });
        x += 77;
    }
    command(tabs, {x, 2, 30, 27}, L"+", Action::NewScene).value = L"New scene";
}

void Workspace::State::build_viewport(Item &root) {
    const auto v = box(regions_.viewport);
    const auto top = box(regions_.view_header);
    const auto foot = box(regions_.view_footer);
    if (v.width <= 0 || v.height <= 0) return;

    region(root, "viewport.frame", Role::Panel,
           {top.x, top.y, top.width, foot.y + foot.height - top.y}, L"Viewport");
    auto image = node("viewport.image", Role::Image, v, L"Live scene viewport");
    image.on_paint = [](const Item &self, DrawList &out) {
        surface(out, self.bounds, canvas);
        out.image(self.bounds, Workspace::viewport_texture);
    };
    root.add(std::move(image));
    const auto toolbar_bounds = viewport_toolbar(v);
    auto &bar = region(root, "viewport.toolbar", Role::Group, toolbar_bounds, L"Viewport controls", header);
    bar.clip_children = true;
    const auto output = renderer::outputs[static_cast<unsigned>(frame.output)].name;
    const float output_width = std::clamp(toolbar_bounds.width - (move_tool ? 174 : 113), 64.f, 167.f);
    auto &output_button = command(bar, {3, 3, output_width, 27}, std::wstring(L"Output  ") + output, Action::ViewModeMenu);
    output_button.value = output;
    tooltips[output_button.id] = L"Choose viewport output (F7). " + std::wstring(view_catalog::hint(frame.output).legend);
    const auto icon = [&](Box b, Action action, std::wstring glyph, std::wstring name, std::wstring hint, bool enabled, bool active) {
        auto &widget = command(bar, b, std::move(name), action, enabled, active);
        tooltips[widget.id] = std::move(hint);
        widget.on_paint = [glyph = std::move(glyph), active](const Item &self, DrawList &out) {
            const auto b = self.bounds;
            surface(out, b, active ? accent : self.hovered ? selected : field, self.focused);
            caption(out, {b.x + 9, b.y, b.width - 12, b.height}, glyph, self.enabled ? active ? canvas : text : muted);
        };
    };
    icon({output_width + 8, 3, 30, 27}, Action::SelectTool, L"\u2196", L"Select", L"Select tool (V)", true, !move_tool);
    icon({output_width + 43, 3, 30, 27}, Action::MoveTool, L"\u2725", L"Move", L"Move tool (G)", true, move_tool);
    icon({output_width + 78, 3, 32, 27}, Action::FrameSelection, L"\u25a3", L"Frame selection", L"Frame selection (F)", selection >= 0, false);
    if (move_tool) {
        command(bar, {output_width + 115, 3, 58, 27}, local ? L"Local" : L"World", Action::ToggleTransformSpace);
        tooltips[action_id(Action::ToggleTransformSpace)] = L"Toggle local or world transform axes (L)";
    }
    const float badge_y = top.y + 5;
    label(root, "viewport.timing", {v.x + v.width - 210, badge_y, 204, 28}, timing, live);
    label(root, "viewport.fallback", {top.x + 9, badge_y, std::max(0.0f, v.width - 224), 28}, fallback, warning);
    auto &bottom = region(root, "viewport.footer", Role::Group, {foot.x, foot.y, foot.width, foot.height}, L"Viewport actions", header);
    command(bottom, {foot.width * .5f - 52, 4, 104, 24}, L"Save PNG", Action::Capture);
}

void Workspace::State::build_chrome(Item &root) {
    for (const auto [dock, side] : {std::pair{&regions_.left_dock, DockSide::Left}, std::pair{&regions_.right_dock, DockSide::Right}}) {
        const auto b = box(dock->tabs);
        if (b.width <= 0 || dock->count < 2) continue;
        auto &tabs = region(root, key("dock.tabs", static_cast<unsigned>(side)), Role::TabList, b, L"Dock tabs");
        const auto cell = (b.width - 8) / static_cast<float>(dock->count);
        for (unsigned i = 0; i < dock->count; ++i) {
            const auto pane = dock->panels[i];
            button(tabs, key("dock.pane", static_cast<unsigned>(pane)), {4 + i * cell, 3, cell - 3, 25},
                   pane_names[static_cast<unsigned>(pane)], [this, side, pane] {
                    auto next = layout;
                    (side == DockSide::Left ? next.left_dock_tab : next.right_dock_tab) = pane;
                    apply_layout(next);
                }, true, dock->active == pane, Role::Tab);
        }
    }
    splitter(root, box(regions_.left_dock.splitter), Splitter::LeftDock);
    splitter(root, box(regions_.right_dock.splitter), Splitter::RightDock);
    splitter(root, box(regions_.drawer_splitter), Splitter::Drawer);
    const auto tabs = box(regions_.drawer_tabs);
    if (tabs.width > 0) {
        auto &drawer = region(root, "drawer.tabs", Role::TabList, tabs, L"Drawer", header);
        command(drawer, {8, 4, 103, 27}, L"Content", Action::ShowAssets, true, layout.assets_visible);
        command(drawer, {118, 4, 106, 27}, L"Output Log", Action::ToggleOutputLog, true, layout.output_log_visible);
        command(drawer, {231, 4, 112, 27}, L"Diagnostics", Action::ToggleDiagnostics, true, diagnostics_visible);
    }
    auto &footer = region(root, "workspace.status", Role::Group, {0, height - 27, width, 27}, L"Status", header);
    label(footer, "status.message", {14, 0, std::max(0.0f, width - 230), 27}, status, warning);
    label(footer, "status.utilization", {width - 183, 0, 176, 27},
          std::format(L"GPU {}  \u00b7  CPU {}", percentage(system_load.gpu), percentage(system_load.cpu)), muted);
}

void Workspace::State::open_menu(std::string id, Box anchor, std::vector<MenuItem> entries, bool searchable) {
    menu_id = std::move(id);
    menu_anchor = anchor;
    menu = std::move(entries);
    menu_y = 0;
    menu_search.clear();
    search_menu = searchable;
    if (searchable) pending_focus = "menu.search";
    else if (const auto entry = std::ranges::find(menu, true, &MenuItem::enabled); entry != menu.end()) pending_focus = entry->id;
    request();
}

void Workspace::State::close_menu() {
    if (edit && edit->id == "menu.search") commit_edit(true);
    menu.clear();
    menu_id.clear();
    pending_focus.clear();
    request();
}

bool Workspace::State::menu_matches(const MenuItem &item) const {
    std::wstring_view search = menu_search;
    while (!search.empty()) {
        const auto start = search.find_first_not_of(L" \t");
        if (start == std::wstring_view::npos) break;
        search.remove_prefix(start);
        const auto end = search.find_first_of(L" \t");
        const auto word = search.substr(0, end);
        if (!matches(item.label, word) && !matches(item.keywords, word) && !matches(item.tooltip, word)) return false;
        if (end == std::wstring_view::npos) break;
        search.remove_prefix(end);
    }
    return true;
}

void Workspace::State::build_menu(Item &root) {
    if (menu_id.empty()) return;
    auto backdrop = node("menu.backdrop", Role::None, {0, 0, width, height});
    backdrop.block_input = true;
    backdrop.on_input = [this](Item &, const InputEvent &event) {
        if (event.type == InputType::PointerDown) close_menu();
        return InputReply::Handled;
    };
    root.add(std::move(backdrop));
    std::vector<std::size_t> visible;
    for (std::size_t i = 0; i < menu.size(); ++i) {
        if (menu_matches(menu[i])) visible.push_back(i);
    }
    const auto menu_width = std::min(330.0f, width - 14);
    const auto filter_height = search_menu ? 31.0f : 0.0f;
    const auto row_height = 28.0f;
    const auto content = std::max(row_height, static_cast<float>(visible.size()) * row_height);
    const auto shown = std::min(360.0f, content);
    const auto full_height = shown + filter_height + 10.0f;
    const auto x = std::clamp(menu_anchor.x, 7.0f, std::max(7.0f, width - menu_width - 7));
    const auto y = std::clamp(menu_anchor.y + menu_anchor.height, 7.0f, std::max(7.0f, height - full_height - 7));
    auto &popup = region(root, menu_id, Role::Menu, {x, y, menu_width, full_height}, L"Commands");
    popup.block_input = true;
    if (search_menu) {
        edit_field(popup, "menu.search", {6, 5, menu_width - 12, 26}, L"Search commands", menu_search,
                   [this](std::wstring value) { menu_search = std::move(value); menu_y = 0; request(); }, true, true);
    }
    const Box list_box{6, 5 + filter_height, menu_width - 12, shown};
    auto &viewport = scroll(popup, "menu.items", list_box, L"Commands", menu_y, content);
    if (visible.empty()) label(viewport, "menu.empty", {5, 0, list_box.width - 10, row_height}, L"No matches", muted);
    const auto first = std::min(visible.size(), static_cast<std::size_t>(menu_y / row_height));
    const auto last = std::min(visible.size(), first + static_cast<std::size_t>(shown / row_height) + 2);
    for (std::size_t i = first; i < last; ++i) {
        const auto &entry = menu[visible[i]];
        auto title = entry.label;
        if (entry.shortcut != 0) title += std::format(L"  [{}]", entry.shortcut);
        button(viewport, entry.id, {0, i * row_height - menu_y, list_box.width - 13, 26}, std::move(title),
               [this, choose = entry.choose] { close_menu(); if (choose) choose(); }, entry.enabled, false, Role::MenuItem);
        if (!entry.tooltip.empty()) tooltips[entry.id] = entry.tooltip;
    }
    scrollbar(popup, "menu.scroll", {menu_width - 17, list_box.y, 11, shown}, menu_y, content);
}

void Workspace::State::arrange_workspace() {
    if (!rebuild) return;
    const auto begin = std::chrono::steady_clock::now();
    rebuild = false;
    tooltips.clear();
    const RECT client{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    regions_ = workspace_layout(client, layout, focus_viewport, diagnostics_visible);
    auto root = node("workspace", Role::Window, {0, 0, width, height}, L"TajsEngine");
    root.on_paint = [](const Item &self, DrawList &out) { surface(out, self.bounds, canvas); };
    build_header(root);
    build_viewport(root);
    if (const auto b = box(regions_.outliner); b.width > 0) build_outliner(root, b);
    if (const auto b = box(regions_.details); b.width > 0 && page == Panel::Inspector) build_details(root, b);
    if (const auto b = box(regions_.details); b.width > 0 && page == Panel::SceneSettings) build_settings(root, b);
    if (const auto b = box(regions_.assets); b.width > 0) build_content(root, b);
    if (const auto b = box(regions_.output_log); b.width > 0) build_log(root, b);
    if (const auto b = box(regions_.diagnostics); b.width > 0) build_diagnostics(root, b);
    build_chrome(root);
    build_menu(root);
    if (modal) {
        for (auto &child : root.children) child->enabled = false;
    }
    build_modal(root);
    tree.replace(std::move(root));
    tree.arrange({0, 0, width, height});
    ++profile.rebuilds;
    profile.rebuild_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    if (!pending_focus.empty()) {
        const auto id = std::exchange(pending_focus, {});
        tree.focus(id);
    }
}

Workspace::Workspace(platform::Window &window) : state_(std::make_unique<State>(window)) {}
Workspace::~Workspace() = default;

void Workspace::resize(float w, float h) {
    auto &s = *state_;
    if (w == s.width && h == s.height) return;
    s.width = w;
    s.height = h;
    s.request();
}

Rect Workspace::viewport_rect() {
    state_->arrange_workspace();
    return State::box(state_->regions_.viewport);
}

bool Workspace::viewport_interactive(Point point) {
    auto &s = *state_;
    const auto v = viewport_rect();
    return !s.modal && s.menu_id.empty() && State::inside(v, point) &&
        !State::inside(viewport_toolbar(v), point);
}

bool Workspace::caption_interactive(Point p) const {
    return !state_->modal && state_->menu_id.empty() && p.y >= 0 && p.y < 44 &&
        !(p.y >= 7 && p.y < 37 &&
          ((p.x >= 170 && p.x < (state_->width >= full_toolbar_width ? 487.f : 244.f)) ||
           p.x >= title_tools_start(state_->width)));
}

bool Workspace::caption_maximize(Point p) const {
    return !state_->modal && state_->menu_id.empty() &&
        State::inside({state_->width - 80, 8, 32, 28}, p);
}

std::optional<ui::Rect> Workspace::text_caret() const {
    const auto &s = *state_;
    const auto *focus = s.tree.focused();
    if (!s.edit || !focus || focus->id != s.edit->id) return std::nullopt;
    const auto b = focus->bounds;
    return s.edit->caret_bounds({b.x + 6, b.y, b.width - 12, b.height});
}

const DrawList &Workspace::draw_list() {
    auto &s = *state_;
    s.arrange_workspace();
    if (s.repaint || (s.tree.dirty() & Dirty::Paint) != Dirty::None) {
        const auto begin = std::chrono::steady_clock::now();
        s.draws.clear();
        s.tree.draw(s.draws);
        if (const auto *hover = s.tree.hovered(); hover && s.tooltip_visible && hover->id == s.hovered_tooltip) {
            if (const auto tip = s.tooltips.find(hover->id); tip != s.tooltips.end()) {
                const float width = std::min(s.width - 8, std::clamp(TextLine(tip->second, 27).width() + 14, 80.0f, 450.0f));
                const State::Box b{std::clamp(hover->bounds.x, 4.0f, std::max(4.0f, s.width - width - 4)),
                                   std::min(hover->bounds.bottom() + 4, s.height - 35), width, 28};
                State::surface(s.draws, b, State::header, true);
                State::caption(s.draws, {b.x + 7, b.y, b.width - 14, b.height}, tip->second);
            }
        }
        s.tree.clear_dirty(Dirty::Paint);
        s.repaint = false;
        ++s.profile.draws;
        s.profile.draw_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    }
    return s.draws;
}

Workspace::Profile Workspace::profile() const { return state_->profile; }

bool Workspace::consume_present_dirty() {
    auto &s = *state_;
    const bool pending = std::exchange(s.present_dirty, false) || (s.tree.dirty() & Dirty::Present) != Dirty::None;
    s.tree.clear_dirty(Dirty::Present);
    return pending;
}

bool Workspace::input(const InputEvent &event) {
    auto &s = *state_;
    s.arrange_workspace();
    if (event.type == InputType::KeyDown && event.key == VK_ESCAPE && s.modal) {
        s.finish_modal(2);
        return true;
    }
    if (event.type == InputType::KeyDown && event.key == VK_ESCAPE && !s.menu_id.empty()) {
        s.close_menu();
        return true;
    }
    if (event.type == InputType::KeyDown && !s.menu_id.empty() &&
        (event.key == VK_DOWN || event.key == VK_UP || event.key == VK_HOME || event.key == VK_END)) {
        std::vector<std::size_t> items;
        for (std::size_t i = 0; i < s.menu.size(); ++i) {
            if (s.menu[i].enabled && s.menu_matches(s.menu[i])) items.push_back(i);
        }
        if (items.empty()) return true;
        const auto *focus = s.tree.focused();
        const auto current = std::ranges::find_if(items, [&](auto i) { return focus && s.menu[i].id == focus->id; });
        auto row = current == items.end() ? std::size_t{0} : static_cast<std::size_t>(current - items.begin());
        if (event.key == VK_HOME) row = 0;
        else if (event.key == VK_END) row = items.size() - 1;
        else if (current != items.end() && event.key == VK_DOWN) row = (row + 1) % items.size();
        else if (event.key == VK_UP) row = (row + items.size() - 1) % items.size();
        const auto selected = items[row];
        unsigned preceding = 0;
        for (std::size_t i = 0; i < selected; ++i) if (s.menu_matches(s.menu[i])) ++preceding;
        s.menu_y = std::clamp(s.menu_y, std::max(0.0f, (preceding + 1) * 28.0f - 360.0f), preceding * 28.0f);
        s.pending_focus = s.menu[selected].id;
        s.request();
        return true;
    }
    if (event.type == InputType::KeyDown && event.key == VK_RETURN && !s.menu_id.empty() &&
        s.search_menu && s.tree.focused() && s.tree.focused()->id == "menu.search") {
        const auto entry = std::ranges::find_if(s.menu, [&](const State::MenuItem &item) {
            return item.enabled && s.menu_matches(item);
        });
        if (entry != s.menu.end()) {
            auto choose = entry->choose;
            s.close_menu();
            if (choose) choose();
        }
        return true;
    }
    if (event.type == InputType::KeyDown && event.key >= '1' && event.key <= '9' && s.menu_id == "menu.viewport" &&
        !event.control && !event.alt && !event.shift && s.menu_search.empty()) {
        const auto entry = std::ranges::find(s.menu, event.key - '0', &State::MenuItem::shortcut);
        if (entry != s.menu.end()) {
            auto choose = entry->choose;
            s.close_menu();
            choose();
        }
        return true;
    }
    const auto handled = s.tree.dispatch(event);
    return handled || s.modal.has_value();
}

bool Workspace::input_captured() const { return state_->tree.captured() != nullptr; }
void Workspace::cancel_input() { state_->tree.cancel(); state_->request(); }
Tree &Workspace::semantic_tree() {
    state_->arrange_workspace();
    return state_->tree;
}

void Workspace::poll() {
    if (state_->layout.output_log_visible) state_->refresh_log();
    auto &s = *state_;
    using Clock = std::chrono::steady_clock;
    const auto now = Clock::now();
    const auto *hover = s.tree.hovered();
    const bool has_tip = hover && s.tooltips.contains(hover->id);
    if (has_tip && hover->id != s.hovered_tooltip) {
        s.hovered_tooltip = hover->id;
        s.hover_time = now;
        s.tooltip_visible = false;
        s.request(false);
    } else if (has_tip && !s.tooltip_visible && now - s.hover_time >= std::chrono::milliseconds(480)) {
        s.tooltip_visible = true;
        s.request(false);
    } else if (!has_tip && !s.hovered_tooltip.empty()) {
        s.hovered_tooltip.clear();
        s.tooltip_visible = false;
        s.request(false);
    }
}

std::vector<Event> Workspace::take_events() {
    poll();
    return std::exchange(state_->events, {});
}

void Workspace::set_scene_session(std::uint64_t session) {
    if (state_->session == session) return;
    state_->commit_edit(true);
    state_->tree.cancel();
    state_->tree.focus({});
    state_->session = session;
    state_->close_menu();
}

void Workspace::set_view(std::wstring scene_name, std::wstring project_name, bool dirty, bool move_tool, bool can_undo,
                         bool can_redo, renderer::FrameOptions frame, const EditorPreferences &preferences,
                         const scene::SceneDocument &document) {
    auto &s = *state_;
    const bool update_title = s.scene_name != scene_name || s.dirty != dirty;
    if (frame.output != s.frame.output) {
        s.timing.clear();
        s.fallback.clear();
    }
    s.scene_name = std::move(scene_name);
    s.project_name = std::move(project_name);
    s.dirty = dirty;
    s.move_tool = move_tool;
    s.can_undo = can_undo;
    s.can_redo = can_redo;
    s.frame = frame;
    s.gpu_timings = preferences.gpu_timings;
    s.meters = preferences.always_meters;
    s.environment = document.environment;
    s.authored_camera = document.camera;
    if (!s.gpu_timings && frame.output != renderer::Output::PathReference) s.timing.clear();
    if (update_title) s.update_title();
    s.request();
}

void Workspace::set_transform_space(bool local) {
    state_->local = local;
    state_->request();
}

void Workspace::set_status(std::wstring value) {
    auto &s = *state_;
    if (s.status == value) return;
    s.status = std::move(value);
    if (auto *readout = s.tree.find("status.message")) readout->label = s.status;
    s.request(false);
}

void Workspace::set_system_load(platform::SystemLoad value) {
    auto &s = *state_;
    if (s.system_load == value) return;
    s.system_load = value;
    if (auto *readout = s.tree.find("status.utilization")) {
        readout->label = std::format(L"GPU {}  \u00b7  CPU {}", percentage(value.gpu), percentage(value.cpu));
    }
    s.request(false);
}

void Workspace::set_timings(const renderer::PassTimings &timings, const renderer::FramePlan &plan, unsigned samples, float fps) {
    auto &s = *state_;
    const auto provider = renderer::provider_label(plan.output_producer.effective);
    const bool diagnostics_layout = s.diagnostics_visible && s.timings.available != timings.available;
    const bool diagnostics_changed = s.diagnostics_visible &&
        (diagnostics_layout || s.timings.milliseconds != timings.milliseconds || s.provider != provider);
    s.timings = timings;
    s.provider = provider;
    std::wstring timing;
    if (plan.available() && plan.requested.output == renderer::Output::PathReference) {
        timing = std::format(L"{}/{} spp", samples, plan.requested.reference_samples);
    }
    if (plan.available() && s.gpu_timings) {
        const auto ms = std::accumulate(timings.milliseconds.begin(), timings.milliseconds.end(), 0.0);
        if (ms > 0) timing += (timing.empty() ? L"" : L"  \u00b7  ") + std::format(L"GPU {:.2f} ms", ms);
        if (fps > 0 && plan.requested.output != renderer::Output::PathReference) {
            timing += (timing.empty() ? L"" : L"  \u00b7  ") + std::format(L"{:.0f} FPS", fps);
        }
    }
    std::wstring fallback;
    for (const auto &choice : {plan.output_producer, plan.visibility, plan.occlusion, plan.reflections, plan.diffuse}) {
        if (choice.fallback != renderer::FrameFallback::None) {
            fallback = renderer::fallback_label(choice.fallback);
            break;
        }
    }
    if (timing != s.timing || fallback != s.fallback || diagnostics_changed) {
        s.timing = std::move(timing);
        s.fallback = std::move(fallback);
        if (auto *readout = s.tree.find("viewport.timing")) readout->label = s.timing;
        if (auto *readout = s.tree.find("viewport.fallback")) readout->label = s.fallback;
        if (diagnostics_changed && !diagnostics_layout) {
            if (auto *readout = s.tree.find("diagnostics.provider")) readout->label = L"Provider: " + s.provider;
            for (unsigned stage = 0; stage < timings.available.size(); ++stage) {
                if (auto *readout = s.tree.find(State::key("diagnostics.time", stage))) {
                    readout->label = std::format(L"{:.2f} ms", timings.milliseconds[stage]);
                }
            }
        }
        s.request(diagnostics_layout);
    }
}

void Workspace::show_panel(Panel page) {
    auto &s = *state_;
    auto next = s.layout;
    next.scene_settings = page == Panel::SceneSettings;
    show_dock(next, DockPanel::Details);
    s.page = page;
    s.focus_viewport = false;
    s.details_y = 0;
    s.apply_layout(next);
}

void Workspace::show_asset_browser(bool visible) {
    auto &s = *state_;
    auto next = s.layout;
    if (visible) {
        show_dock(next, DockPanel::Content);
        if (next.content_dock == DockSide::Bottom) s.diagnostics_visible = false;
    } else next.assets_visible = false;
    s.focus_viewport = false;
    s.apply_layout(next);
}

void Workspace::toggle_asset_browser() {
    show_asset_browser(state_->focus_viewport || !state_->layout.assets_visible);
}

void Workspace::toggle_output_log() {
    auto &s = *state_;
    auto next = s.layout;
    next.output_log_visible = s.focus_viewport || !next.output_log_visible;
    if (next.output_log_visible && next.content_dock == DockSide::Bottom) next.assets_visible = false;
    s.diagnostics_visible = false;
    s.focus_viewport = false;
    s.apply_layout(next);
}

void Workspace::toggle_diagnostics() {
    auto &s = *state_;
    auto next = s.layout;
    s.diagnostics_visible = s.focus_viewport || !s.diagnostics_visible;
    if (s.diagnostics_visible) {
        next.output_log_visible = false;
        if (next.content_dock == DockSide::Bottom) next.assets_visible = false;
    }
    s.focus_viewport = false;
    s.apply_layout(next);
}

void Workspace::toggle_viewport_focus() { state_->focus_viewport = !state_->focus_viewport; state_->request(); }

void Workspace::search_outliner() {
    auto &s = *state_;
    auto next = s.layout;
    show_dock(next, DockPanel::Outliner);
    s.focus_viewport = false;
    s.apply_layout(next);
    s.arrange_workspace();
    s.tree.focus("outliner.search");
}

void Workspace::restore_layout(WorkspacePreferences preferences) { state_->apply_layout(preferences, false); }
const WorkspacePreferences &Workspace::layout_preferences() const { return state_->layout; }

void Workspace::show_open_menu() {
    auto &s = *state_;
    const auto entry = [&s](Action action, std::wstring name = {}, bool enabled = true) {
        if (name.empty()) name = command_menu_label(action);
        return State::MenuItem{action_id(action) + ".menu", std::move(name), [&s, action] { s.send({action}); }, enabled};
    };
    s.open_menu("menu.file", {171, 8, 72, 28}, {entry(Action::OpenFile), entry(Action::NewScene), entry(Action::Save),
        entry(Action::SaveAs), entry(Action::SaveProject), entry(Action::Undo, {}, s.can_undo), entry(Action::Redo, {}, s.can_redo),
        entry(Action::OpenLab), entry(Action::AddMenu, L"Add object\u2026"), entry(Action::ProjectScenes, L"Project scenes\u2026"),
        entry(Action::Settings, L"Scene settings"), entry(Action::UseCamera, L"Set scene camera from viewport")});
}

void Workspace::show_add_menu() {
    auto &s = *state_;
    const auto entry = [&s](Action action, std::wstring name, bool enabled = true) {
        return State::MenuItem{action_id(action) + ".menu", std::move(name), [&s, action] { s.send({action}); }, enabled};
    };
    auto anchor = Rect{171, 8, 72, 28};
    if (const auto *add = s.tree.find("title.add")) anchor = add->bounds;
    s.open_menu("menu.add", anchor, {entry(Action::AddBox, L"Box"), entry(Action::AddColumn, L"Column"),
        entry(Action::AddGroup, L"Group"), entry(Action::AddPointLight, L"Point light"), entry(Action::AddSpotLight, L"Spotlight"),
        entry(Action::ImportAsset, L"Import glTF mesh\u2026", !s.assets_busy)});
}

void Workspace::show_layout_menu() {
    auto &s = *state_;
    std::vector<State::MenuItem> menu;
    const auto preset = [&s](bool rendering) {
        auto next = s.layout;
        next.outliner_visible = !rendering;
        next.assets_visible = false;
        next.output_log_visible = false;
        next.scene_settings = rendering;
        show_dock(next, DockPanel::Details);
        s.focus_viewport = false;
        s.diagnostics_visible = false;
        s.apply_layout(next);
    };
    menu.push_back({"menu.layout.edit", L"Scene editing layout", [preset] { preset(false); }});
    menu.push_back({"menu.layout.render", L"Rendering layout", [preset] { preset(true); }});
    menu.push_back({"menu.layout.log", L"Toggle Output Log", [this] { toggle_output_log(); }});
    menu.push_back({"menu.layout.reset", L"Reset layout", [&s] { s.focus_viewport = false; s.diagnostics_visible = false; s.apply_layout({}); }});
    for (const auto panel : {DockPanel::Outliner, DockPanel::Details, DockPanel::Content}) {
        const auto name = std::wstring(pane_names[static_cast<unsigned>(panel)]);
        const bool visible = panel == DockPanel::Outliner ? s.layout.outliner_visible :
                             panel == DockPanel::Details ? s.layout.details_visible : s.layout.assets_visible;
        menu.push_back({State::key("menu.layout.toggle", static_cast<unsigned>(panel)), (visible ? L"Hide " : L"Show ") + name,
                        [&s, panel, visible] {
            auto next = s.layout;
            if (!visible) {
                show_dock(next, panel);
                if (panel == DockPanel::Content && next.content_dock == DockSide::Bottom) s.diagnostics_visible = false;
            } else {
                switch (panel) {
                    case DockPanel::Outliner: next.outliner_visible = false; break;
                    case DockPanel::Details: next.details_visible = false; break;
                    case DockPanel::Content: next.assets_visible = false; break;
                }
            }
            s.focus_viewport = false;
            s.apply_layout(next);
        }});
        for (const auto side : {DockSide::Left, DockSide::Right, DockSide::Bottom}) {
            if (side == DockSide::Bottom && panel != DockPanel::Content) continue;
            const auto suffix = side == DockSide::Left ? L" left" : side == DockSide::Right ? L" right" : L" bottom";
            menu.push_back({State::key("menu.layout.dock", 3 * static_cast<unsigned>(panel) + static_cast<unsigned>(side)),
                            L"Dock " + name + suffix, [&s, panel, side] {
                                auto next = s.layout;
                                show_dock(next, panel, side);
                                s.focus_viewport = false;
                                if (side == DockSide::Bottom) s.diagnostics_visible = false;
                                s.apply_layout(next);
                            }});
        }
    }
    s.open_menu("menu.layout", {s.width - 327, 8, 63, 28}, std::move(menu));
}

void Workspace::show_view_picker() {
    auto &s = *state_;
    std::vector<State::MenuItem> items;
    unsigned shortcut = 1;
    for (auto value : renderer::viewport_outputs) {
        const auto index = static_cast<int>(value);
        const auto &info = view_catalog::hint(value);
        items.push_back({State::key("output", index), renderer::outputs[index].name,
                         [&s, index] { s.send({Action::SetOutput, index}); }, true, info.keywords, info.legend,
                         shortcut <= 9 ? shortcut : 0});
        ++shortcut;
    }
    const auto v = viewport_rect();
    s.open_menu("menu.viewport", {v.x + 7, v.y + 7, 167, 33}, std::move(items), true);
    s.arrange_workspace();
    s.tree.focus("menu.search");
}

void Workspace::set_project_scene_tabs(const scene::Project &project, const std::filesystem::path &path) {
    auto &s = *state_;
    if (s.project.scenes == project.scenes && s.active_scene == path) return;
    s.project.scenes = project.scenes;
    s.active_scene = path;
    s.request();
}

void Workspace::show_project_scenes(const scene::Project &project, const std::filesystem::path &active, bool from_tabs) {
    auto &s = *state_;
    std::vector<State::MenuItem> items;
    for (std::size_t i = 0; i < project.scenes.size(); ++i) {
        const auto &path = project.scenes[i];
        auto title = path.filename().wstring();
        if (path == project.startup_scene) title += L" (startup)";
        if (path == active) title += L" \u2713";
        items.push_back({State::key("menu.scene", i), std::move(title),
                         [&s, i] { s.send({Action::OpenProjectScene, static_cast<int>(i)}); }});
    }
    if (items.empty()) items.push_back({"menu.scenes.empty", L"No scenes in this project", {}, false});
    s.open_menu("menu.scenes", from_tabs ? State::Box{40, 48, 72, 31} : State::Box{171, 8, 72, 28}, std::move(items));
}

void Workspace::show_parent_menu(const scene::SceneDocument &document, int selection) {
    auto &s = *state_;
    if (selection < 0 || static_cast<std::size_t>(selection) >= document.objects.size()) return;
    const auto hierarchy = scene_outliner(document);
    const auto row = std::ranges::find(hierarchy, static_cast<std::size_t>(selection), &OutlinerEntry::object);
    if (row == hierarchy.end()) return;
    const auto subtree_end = std::find_if(row + 1, hierarchy.end(), [&](const auto &entry) { return entry.depth <= row->depth; });
    std::vector<State::MenuItem> menu{{"parent.root", L"Scene root", [&s] { s.send({Action::SetParent, no_selection}); }}};
    for (auto it = hierarchy.begin(); it != hierarchy.end(); ++it) {
        if (it >= row && it < subtree_end) continue;
        const auto i = static_cast<int>(it->object);
        const auto &object = document.objects[i];
        auto label = std::wstring(std::min(it->depth, 8U) * 2, L' ') + wide(object.name);
        menu.push_back({State::key("parent.entity", object.id), std::move(label), [&s, i] { s.send({Action::SetParent, i}); }});
    }
    const auto b = State::box(s.regions_.outliner);
    s.open_menu("menu.parent", {b.x + 12, b.y + b.height - 34, 92, 29}, std::move(menu));
}

std::optional<scene::MaterialProperty> Workspace::material_reset_menu() {
    using scene::MaterialProperty;
    auto &s = *state_;
    if (s.reset_property) return std::exchange(s.reset_property, std::nullopt);
    if (!s.object) return std::nullopt;
    std::vector<State::MenuItem> menu;
    const auto entry = [&s](MaterialProperty property, std::wstring title) {
        return State::MenuItem{State::key("material.reset", static_cast<unsigned>(property)), std::move(title),
                               [&s, property] { s.reset_property = property; s.send({Action::ResetMaterial}); }};
    };
    menu.push_back(entry(MaterialProperty::Count, L"Reset all overrides"));
    for (unsigned i = 0; i < scene::material_property_count; ++i) {
        const auto property = static_cast<MaterialProperty>(i);
        if (scene::material_overridden(*s.object, property)) menu.push_back(entry(property, scene::material_properties[i].label));
    }
    const auto b = State::box(s.regions_.details);
    s.open_menu("menu.reset", {b.x + 11, b.y + b.height - 34, 120, 28}, std::move(menu));
    return std::nullopt;
}

} // namespace tajs::editor
