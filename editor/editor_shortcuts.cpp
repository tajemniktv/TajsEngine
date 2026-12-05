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

        constexpr std::array workspace_bindings{
                WorkspaceShortcut{OpenFile, 'O', FCONTROL, L"Ctrl+O"},
                WorkspaceShortcut{Save, 'S', FCONTROL, L"Ctrl+S"},
                WorkspaceShortcut{SaveAs, 'S', FCONTROL | FSHIFT, L"Ctrl+Shift+S"},
                WorkspaceShortcut{Undo, 'Z', FCONTROL, L"Ctrl+Z"},
                WorkspaceShortcut{Redo, 'Y', FCONTROL, L"Ctrl+Y"},
                WorkspaceShortcut{EditorSettings, VK_OEM_COMMA, FCONTROL, L"Ctrl+,"},
                WorkspaceShortcut{SearchOutliner, 'F', FCONTROL, L"Ctrl+F"},
                WorkspaceShortcut{ToggleOutputLog, 'L', FCONTROL, L"Ctrl+L"},
                WorkspaceShortcut{ShowAssets, VK_SPACE, FCONTROL, L"Ctrl+Space"},
                WorkspaceShortcut{ViewModeMenu, VK_F7, 0, L"F7"},
                WorkspaceShortcut{ToggleViewportFocus, VK_F11, 0, L"F11"},
                WorkspaceShortcut{Capture, VK_F12, 0, L"F12"},
                };

        constexpr std::array viewport_bindings{
                ViewportShortcut{SelectTool, 'V', L"V"},
                ViewportShortcut{MoveTool, 'G', L"G"},
                ViewportShortcut{RotateTool, 'R', L"R"},
                ViewportShortcut{ScaleTool, 'T', L"T"},
                ViewportShortcut{ToggleTransformSnap, 'X', L"X"},
                ViewportShortcut{FrameSelection, 'F', L"F"},
                ViewportShortcut{DeleteObject, VK_DELETE, L"Delete"},
                ViewportShortcut{ToggleObjectVisibility, 'H', L"H"},
                ViewportShortcut{ToggleTransformSpace, 'L', L"L"},
                ViewportShortcut{Bookmark, VK_F5, L"F5"},
                ViewportShortcut{RestoreCamera, VK_HOME, L"Home"},
                ViewportShortcut{ResetCamera, VK_END, L"End"},
                };
        } // namespace

    std::span <const ViewportShortcut> viewport_shortcuts()
        {
        return viewport_bindings;
        }

    std::vector <ACCEL> editor_accelerators()
        {
        std::vector <ACCEL> shortcuts;
        shortcuts . reserve(workspace_bindings . size());
        for (const auto & binding : workspace_bindings)
            {
            shortcuts . push_back(
                                  {
                                  static_cast <BYTE>(FVIRTKEY | binding . modifiers),
                                  binding . key,
                                  static_cast <WORD>(binding . action)
                                  }
                                 );
            }
        return shortcuts;
        }

    std::wstring_view shortcut_label(Action action)
        {
        const auto global = std::ranges::find(workspace_bindings, action, &WorkspaceShortcut::action);
        if (global != workspace_bindings . end())
            {
            return global -> label;
            }
        const auto viewport = std::ranges::find(viewport_bindings, action, &ViewportShortcut::action);
        return viewport == viewport_bindings . end() ? std::wstring_view{} : viewport -> label;
        }

    std::wstring command_menu_label(Action action)
        {
        const auto commands = editor_commands();
        const auto command  = std::ranges::find(commands, action, &EditorCommand::action);
        if (command == commands . end())
            {
            return {};
            }
        std::wstring caption(command -> label);
        if (const auto shortcut = shortcut_label(action); !shortcut . empty())
            {
            caption . append(L"\t") . append(shortcut);
            }
        return caption;
        }
    } // namespace tajs::editor
