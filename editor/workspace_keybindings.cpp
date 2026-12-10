#include "editor/workspace_internal.h"
#include "editor/editor_shortcuts.h"

#include <cwctype>

namespace tajs::editor {
std::wstring Workspace::State::shortcut_hint(Action action, std::wstring title) const {
    if (auto const* command = command_descriptor(action)) {
        if (auto const binding = effective_shortcut(*command, keybindings)) {
            title += L" (" + chord_label(binding) + L")";
        }
    }
    return title;
}

bool Workspace::State::capture_keybind(ui::InputEvent const& event) {
    auto const* tab = active_tab();
    if (event.type != ui::InputType::KeyDown || !preferences_view || !preferences_view->capture_keybind || !tab ||
        tab->document.kind != scene::DocumentKind::ProjectSettings || modal || popup_menu.open()) {
        return false;
    }
    auto&      form = *preferences_view;
    auto const action = *form.capture_keybind;
    if (event.key == VK_TAB) {
        form.capture_keybind.reset();
        form.error.clear();
        request();
        return false;
    }
    if (event.key == VK_ESCAPE) {
        form.capture_keybind.reset();
    } else if (event.key == VK_SHIFT || event.key == VK_CONTROL || event.key == VK_MENU || event.repeat) {
        return true;
    } else if (auto const chord = chord_from_input(event); !bindable_shortcut(chord)) {
        form.error = L"Choose a shortcut available to the editor.";
        request();
        return !event.alt;
    } else if (auto const conflict = shortcut_conflict(action, chord, form.editor.keybindings)) {
        form.error = L"Already assigned to " + std::wstring(command_descriptor(*conflict)->label);
        request();
        return true;
    } else {
        form.editor.keybindings.insert_or_assign(action, chord);
        form.capture_keybind.reset();
    }
    form.error.clear();
    request();
    return true;
}

void Workspace::State::build_keybind_preferences(Item& shell, Box bounds) {
    auto&      form = *preferences_view;
    auto const w = bounds.width - 32.F;
    edit_field(
        shell, "keybinds.search", {16.F, 45.F, std::max(80.F, w - 158.F), 28.F}, L"Search actions or contexts", form.keybind_search,
        [this](std::wstring query) {
            preferences_view->keybind_search = std::move(query);
            preferences_view->keybind_scroll = 0.F;
            request();
        },
        true, true);
    button(shell, "keybinds.reset_all", {bounds.width - 162.F, 45.F, 146.F, 28.F}, L"Reset all keybinds", [this] {
        preferences_view->editor.keybindings.clear();
        preferences_view->capture_keybind.reset();
        preferences_view->error.clear();
        request();
    });
    std::vector<EditorCommand const*> results;
    for (auto const& command : editor_commands()) {
        auto title = std::wstring(command.label) + L" " + std::wstring(shortcut_scope_name(command.scope));
        if (matches(std::move(title), form.keybind_search)) {
            results.push_back(&command);
        }
    }
    constexpr float row = 33.F;
    auto const      h = std::max(0.F, bounds.height - 142.F);
    auto const      extent = row * static_cast<float>(results.size());
    auto&           list = scroll(shell, "keybinds.actions", {16.F, 81.F, w - 12.F, h}, L"Editor shortcuts", form.keybind_scroll, extent);
    if (results.empty()) {
        label(list, "keybinds.empty", {0.F, 0.F, w - 16.F, 30.F}, L"No matching actions", muted);
    }
    auto const shown = ui::visible_items(results.size(), row, form.keybind_scroll, h);
    for (auto index = shown.begin; index < shown.end; ++index) {
        auto const& command = *results[index];
        auto const  id = "keybind." + std::string(command.id);
        float const y = static_cast<float>(index) * row - form.keybind_scroll;
        auto const  name = std::wstring(command.label) + L" · " + std::wstring(shortcut_scope_name(command.scope));
        label(list, id + ".name", {0.F, y, std::max(0.F, w - 344.F), 28.F}, name);
        label(list, id + ".default", {w - 340.F, y, 101.F, 28.F}, L"Default " + chord_label(command.shortcut));
        auto const capturing = form.capture_keybind == command.action;
        auto&      current = button(
            list, id + ".capture", {w - 230.F, y, 105.F, 28.F},
            capturing ? L"Press keys…" : chord_label(effective_shortcut(command, form.editor.keybindings)),
            [this, action = command.action, button_id = id + ".capture"] {
                preferences_view->error.clear();
                preferences_view->capture_keybind = action;
                tree.focus(button_id);
                request();
            },
            true, capturing);
        current.semantics.help = L"Change shortcut for " + std::wstring(command.label);
        button(list, id + ".clear", {w - 120.F, y, 49.F, 28.F}, L"Clear", [this, action = command.action] {
            preferences_view->editor.keybindings.insert_or_assign(action, std::nullopt);
            preferences_view->capture_keybind.reset();
            preferences_view->error.clear();
            request();
        });
        button(
            list, id + ".reset", {w - 66.F, y, 48.F, 28.F}, L"Reset",
            [this, action = command.action] {
                auto&       view = *preferences_view;
                auto const* command = command_descriptor(action);
                auto const  conflict =
                    command->shortcut ? shortcut_conflict(action, *command->shortcut, view.editor.keybindings) : std::nullopt;
                if (conflict) {
                    view.error = L"The default is assigned to " + std::wstring(command_descriptor(*conflict)->label);
                } else {
                    view.editor.keybindings.erase(action);
                    view.error.clear();
                }
                view.capture_keybind.reset();
                request();
            },
            form.editor.keybindings.contains(command.action));
    }
    scrollbar(shell, "keybinds.scroll", {bounds.width - 24.F, 81.F, 9.F, h}, form.keybind_scroll, extent);
}
} // namespace tajs::editor
