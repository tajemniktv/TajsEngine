#include "editor/editor_shortcuts.h"

#include <algorithm>
#include <array>

namespace tajs::editor
    {
    namespace
        {
        using enum Action;

        struct WorkspaceShortcut
            {
            Action            action;
            WORD              key;
            BYTE              modifiers;
            std::wstring_view label;
            };

        constexpr BYTE control{FCONTROL};
        constexpr BYTE control_shift{FCONTROL | FSHIFT};
        constexpr std::array workspace_bindings{
                WorkspaceShortcut{.action = OpenFile, .key = 'O', .modifiers = control, .label = L"Ctrl+O"},
                WorkspaceShortcut{.action = Save, .key = 'S', .modifiers = control, .label = L"Ctrl+S"},
                WorkspaceShortcut{.action = SaveAs, .key = 'S', .modifiers = control_shift, .label = L"Ctrl+Shift+S"},
                WorkspaceShortcut{.action = Undo, .key = 'Z', .modifiers = control, .label = L"Ctrl+Z"},
                WorkspaceShortcut{.action = Redo, .key = 'Y', .modifiers = control, .label = L"Ctrl+Y"},
                WorkspaceShortcut{.action = EditorSettings, .key = VK_OEM_COMMA, .modifiers = control, .label = L"Ctrl+,"},
                WorkspaceShortcut{.action = SearchOutliner, .key = 'F', .modifiers = control, .label = L"Ctrl+F"},
                WorkspaceShortcut{.action = ToggleOutputLog, .key = 'L', .modifiers = control, .label = L"Ctrl+L"},
                WorkspaceShortcut{.action = ShowAssets, .key = VK_SPACE, .modifiers = control, .label = L"Ctrl+Space"},
                WorkspaceShortcut{.action = ViewModeMenu, .key = VK_F7, .modifiers = 0U, .label = L"F7"},
                WorkspaceShortcut{.action = ToggleViewportFocus, .key = VK_F11, .modifiers = 0U, .label = L"F11"},
                WorkspaceShortcut{.action = Capture, .key = VK_F12, .modifiers = 0U, .label = L"F12"},
                };

        constexpr std::array viewport_bindings{
                ViewportShortcut{.action = SelectTool, .key = 'V', .label = L"V"},
                ViewportShortcut{.action = MoveTool, .key = 'G', .label = L"G"},
                ViewportShortcut{.action = RotateTool, .key = 'R', .label = L"R"},
                ViewportShortcut{.action = ScaleTool, .key = 'T', .label = L"T"},
                ViewportShortcut{.action = ToggleTransformSnap, .key = 'X', .label = L"X"},
                ViewportShortcut{.action = FrameSelection, .key = 'F', .label = L"F"},
                ViewportShortcut{.action = DeleteObject, .key = VK_DELETE, .label = L"Delete"},
                ViewportShortcut{.action = ToggleObjectVisibility, .key = 'H', .label = L"H"},
                ViewportShortcut{.action = ToggleTransformSpace, .key = 'L', .label = L"L"},
                ViewportShortcut{.action = Bookmark, .key = VK_F5, .label = L"F5"},
                ViewportShortcut{.action = RestoreCamera, .key = VK_HOME, .label = L"Home"},
                ViewportShortcut{.action = ResetCamera, .key = VK_END, .label = L"End"},
                };
        } // namespace

    std::span <ViewportShortcut const> viewport_shortcuts()
        {
        return viewport_bindings;
        }

    std::vector <ACCEL> editor_accelerators()
        {
        std::vector <ACCEL> shortcuts;
        shortcuts . reserve(workspace_bindings . size());
        for (auto const & binding : workspace_bindings)
            {
            shortcuts . push_back(
                                  {
                                  .fVirt = static_cast <BYTE>(FVIRTKEY | binding . modifiers),
                                  .key = binding . key,
                                  .cmd = static_cast <WORD>(binding . action)
                                  }
                                 );
            }
        return shortcuts;
        }

    std::wstring_view shortcut_label(Action action)
        {
        if (auto const global = std::ranges::find(workspace_bindings, action, &WorkspaceShortcut::action); global != workspace_bindings . end())
            {
            return global -> label;
            }
        auto const viewport = std::ranges::find(viewport_bindings, action, &ViewportShortcut::action);
        return viewport == viewport_bindings . end() ? std::wstring_view{} : viewport -> label;
        }

    std::wstring command_menu_label(Action action)
        {
        auto const commands = editor_commands();
        auto const command  = std::ranges::find(commands, action, &EditorCommand::action);
        if (command == commands . end())
            {
            return {};
            }
        std::wstring caption(command -> label);
        if (auto const shortcut = shortcut_label(action); !shortcut . empty())
            {
            caption . append(L"\t") . append(shortcut);
            }
        return caption;
        }
    } // namespace tajs::editor
