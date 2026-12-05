#include "editor/editor_commands.h"

#include <algorithm>
#include <array>

namespace tajs::editor {
namespace {
using enum Action;
using enum CommandScope;

constexpr std::array commands{
    EditorCommand{OpenFile, L"Open...", Workspace, 'O', FCONTROL, L"Ctrl+O"},
    EditorCommand{NewScene, L"New scene"},
    EditorCommand{Save, L"Save scene", Workspace, 'S', FCONTROL, L"Ctrl+S"},
    EditorCommand{SaveAs, L"Save scene as...", Workspace, 'S', FCONTROL | FSHIFT, L"Ctrl+Shift+S"},
    EditorCommand{SaveProject, L"Save project..."},
    EditorCommand{OpenLab, L"Open Lab project"},
    EditorCommand{Undo, L"Undo", Workspace, 'Z', FCONTROL, L"Ctrl+Z"},
    EditorCommand{Redo, L"Redo", Workspace, 'Y', FCONTROL, L"Ctrl+Y"},
    EditorCommand{EditorSettings, L"Editor settings", Workspace, VK_OEM_COMMA, FCONTROL, L"Ctrl+,"},
    EditorCommand{SearchOutliner, L"Find objects", Workspace, 'F', FCONTROL, L"Ctrl+F"},
    EditorCommand{ToggleOutputLog, L"Output Log", Workspace, 'L', FCONTROL, L"Ctrl+L"},
    EditorCommand{ShowAssets, L"Content", Workspace, VK_SPACE, FCONTROL, L"Ctrl+Space"},
    EditorCommand{ViewModeMenu, L"Viewport outputs", Workspace, VK_F7, 0, L"F7"},
    EditorCommand{ToggleViewportFocus, L"Focus", Workspace, VK_F11, 0, L"F11"},
    EditorCommand{Capture, L"Save PNG", Workspace, VK_F12, 0, L"F12"},
    EditorCommand{SelectTool, L"Select tool", Viewport, 'V', 0, L"V"},
    EditorCommand{MoveTool, L"Move tool", Viewport, 'G', 0, L"G"},
    EditorCommand{FrameSelection, L"Frame selection", Viewport, 'F', 0, L"F"},
    EditorCommand{DeleteObject, L"Delete selection", Viewport, VK_DELETE, 0, L"Delete"},
    EditorCommand{ToggleObjectVisibility, L"Toggle object visibility", Viewport, 'H', 0, L"H"},
    EditorCommand{Bookmark, L"Bookmark camera", Viewport, VK_F5, 0, L"F5"},
    EditorCommand{RestoreCamera, L"Restore bookmarked camera", Viewport, VK_HOME, 0, L"Home"},
    EditorCommand{ResetCamera, L"Reset camera", Viewport, VK_END, 0, L"End"},
};
} // namespace

std::span<const EditorCommand> editor_commands() {
    return commands;
}

std::vector<ACCEL> editor_accelerators() {
    std::vector<ACCEL> shortcuts;
    for (const auto &command : commands) {
        if (command.scope == CommandScope::Workspace) {
            shortcuts.push_back({static_cast<BYTE>(FVIRTKEY | command.modifiers), command.key,
                                 static_cast<WORD>(command.action)});
        }
    }
    return shortcuts;
}

std::wstring command_menu_label(Action action) {
    const auto command = std::ranges::find(commands, action, &EditorCommand::action);
    if (command == commands.end()) {
        return {};
    }
    std::wstring caption(command->label);
    if (*command->shortcut) {
        caption.append(L"\t").append(command->shortcut);
    }
    return caption;
}

} // namespace tajs::editor
