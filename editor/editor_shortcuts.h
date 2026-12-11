#pragma once

#include "editor/editor_commands.h"
#include "engine/core/input_event.h"

namespace tajs::editor {
[[nodiscard]] std::optional<KeyChord> effective_shortcut(EditorCommand const& command, KeyBindings const& overrides);
[[nodiscard]] KeyChord chord_from_input(core::InputEvent const& event);
[[nodiscard]] std::optional<Action> resolve_shortcut(core::InputEvent const& event, ShortcutScope context, KeyBindings const& overrides);
[[nodiscard]] std::wstring chord_label(std::optional<KeyChord> chord);
[[nodiscard]] std::wstring_view shortcut_scope_name(ShortcutScope scope);
[[nodiscard]] bool bindable_shortcut(KeyChord chord);
[[nodiscard]] std::optional<Action> shortcut_conflict(Action action, KeyChord chord, KeyBindings const& overrides);
[[nodiscard]] EditorCommand const* command_descriptor(Action action);
[[nodiscard]] std::optional<KeyChord> parse_shortcut(std::string_view value);
[[nodiscard]] std::string format_shortcut(std::optional<KeyChord> value);
} // namespace tajs::editor
