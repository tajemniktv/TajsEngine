#include "editor/editor_shortcuts.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <windows.h>

namespace tajs::editor {
namespace {
bool includes(ShortcutScope scope, ShortcutScope context) {
    return scope == ShortcutScope::Workspace || scope == context ||
           (scope == ShortcutScope::Graph && (context == ShortcutScope::Outliner || context == ShortcutScope::Viewport));
}
} // namespace

EditorCommand const* command_descriptor(Action action) {
    auto const commands = editor_commands();
    auto const found = std::ranges::find(commands, action, &EditorCommand::action);
    return found == commands.end() ? nullptr : &*found;
}

std::optional<KeyChord> effective_shortcut(EditorCommand const& command, KeyBindings const& overrides) {
    auto const entry = overrides.find(command.action);
    return entry == overrides.end() ? command.shortcut : entry->second;
}

KeyChord chord_from_input(core::InputEvent const& event) { return {event.key, event.control, event.shift, event.alt}; }

std::optional<Action> resolve_shortcut(core::InputEvent const& event, ShortcutScope context, KeyBindings const& overrides) {
    if (event.type != core::InputType::KeyDown) {
        return std::nullopt;
    }
    auto const chord = chord_from_input(event);
    for (auto const& command : editor_commands()) {
        if (includes(command.scope, context) && effective_shortcut(command, overrides) == chord) {
            return command.action;
        }
    }
    return std::nullopt;
}

std::wstring_view shortcut_scope_name(ShortcutScope scope) {
    switch (scope) {
        case ShortcutScope::Workspace:
            return L"Workspace";
        case ShortcutScope::Outliner:
            return L"Outliner";
        case ShortcutScope::Viewport:
            return L"Viewport";
        case ShortcutScope::Graph:
            return L"Outliner and viewport";
        case ShortcutScope::Content:
            return L"Content";
    }
    return {};
}

bool bindable_shortcut(KeyChord chord) {
    auto const key = chord.key;
    if (key == 0 || key > 254 || key == VK_ESCAPE || key == VK_TAB || key == VK_APPS || key == VK_LWIN || key == VK_RWIN ||
        (key >= VK_SHIFT && key <= VK_MENU) || (key >= VK_LSHIFT && key <= VK_RMENU) || key == VK_PROCESSKEY ||
        (chord.alt && (key == VK_F4 || key == VK_SPACE || key == VK_RETURN)) || (chord.control && chord.alt && key == VK_DELETE) ||
        (chord.shift && !chord.control && !chord.alt && key == VK_F10)) {
        return false;
    }
    return !chord.alt || !chord.control;
}

std::optional<Action> shortcut_conflict(Action action, KeyChord chord, KeyBindings const& overrides) {
    auto const* selected = command_descriptor(action);
    if (!selected) {
        return std::nullopt;
    }
    for (auto const& command : editor_commands()) {
        if (action == command.action || effective_shortcut(command, overrides) != chord) {
            continue;
        }
        for (auto const context : {ShortcutScope::Workspace, ShortcutScope::Outliner, ShortcutScope::Viewport, ShortcutScope::Content}) {
            if (includes(selected->scope, context) && includes(command.scope, context)) {
                return command.action;
            }
        }
    }
    return std::nullopt;
}

std::wstring chord_label(std::optional<KeyChord> chord) {
    if (!chord) {
        return L"Unbound";
    }
    std::wstring caption;
    if (chord->control) {
        caption += L"Ctrl+";
    }
    if (chord->shift) {
        caption += L"Shift+";
    }
    if (chord->alt) {
        caption += L"Alt+";
    }
    auto const key = chord->key;
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) {
        return caption + static_cast<wchar_t>(key);
    }
    if (key >= VK_F1 && key <= VK_F24) {
        return caption + std::format(L"F{}", key - VK_F1 + 1U);
    }
    switch (key) {
        case VK_SPACE:
            return caption + L"Space";
        case VK_RETURN:
            return caption + L"Enter";
        case VK_DELETE:
            return caption + L"Delete";
        case VK_HOME:
            return caption + L"Home";
        case VK_END:
            return caption + L"End";
        case VK_LEFT:
            return caption + L"Left";
        case VK_RIGHT:
            return caption + L"Right";
        case VK_UP:
            return caption + L"Up";
        case VK_DOWN:
            return caption + L"Down";
        case VK_PRIOR:
            return caption + L"Page Up";
        case VK_NEXT:
            return caption + L"Page Down";
        case VK_OEM_COMMA:
            return caption + L",";
        default:
            break;
    }
    auto const scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
    wchar_t    text[64]{};
    auto const parameter = static_cast<LONG>(((scan & 0xFF) << 16) | ((scan & 0xFF00) ? 1U << 24 : 0U));
    auto const length = GetKeyNameTextW(parameter, text, static_cast<int>(std::size(text)));
    return length > 0 ? caption + text : caption + std::format(L"Key {}", key);
}

std::optional<KeyChord> parse_shortcut(std::string_view value) {
    unsigned   code = 0;
    auto const parsed = std::from_chars(value.data(), value.data() + value.size(), code);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || code > 0x7ffU) {
        return std::nullopt;
    }
    KeyChord const chord{code & 255U, (code & 256U) != 0, (code & 512U) != 0, (code & 1024U) != 0};
    return bindable_shortcut(chord) ? std::optional(chord) : std::nullopt;
}

std::string format_shortcut(std::optional<KeyChord> value) {
    return value ? std::to_string(value->key | (value->control ? 256U : 0U) | (value->shift ? 512U : 0U) | (value->alt ? 1024U : 0U))
                 : "none";
}

std::wstring command_menu_label(Action action, KeyBindings const& overrides, std::wstring_view label) {
    auto const* command = command_descriptor(action);
    if (!command) {
        return {};
    }
    std::wstring caption(label.empty() ? command->label : label);
    if (auto const binding = effective_shortcut(*command, overrides)) {
        caption.append(L"\t").append(chord_label(binding));
    }
    return caption;
}
} // namespace tajs::editor
