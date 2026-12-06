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
                WorkspaceShortcut{OpenFile, 'O', control, L"Ctrl+O"},
                WorkspaceShortcut{Save, 'S', control, L"Ctrl+S"},
                WorkspaceShortcut{SaveAs, 'S', control_shift, L"Ctrl+Shift+S"},
                WorkspaceShortcut{Undo, 'Z', control, L"Ctrl+Z"},
                WorkspaceShortcut{Redo, 'Y', control, L"Ctrl+Y"},
                WorkspaceShortcut{EditorSettings, VK_OEM_COMMA, control, L"Ctrl+,"},
                WorkspaceShortcut{SearchOutliner, 'F', control, L"Ctrl+F"},
                WorkspaceShortcut{ToggleOutputLog, 'L', control, L"Ctrl+L"},
                WorkspaceShortcut{ShowAssets, VK_SPACE, control, L"Ctrl+Space"},
                WorkspaceShortcut{ViewModeMenu, VK_F7, 0U, L"F7"},
                WorkspaceShortcut{ToggleViewportFocus, VK_F11, 0U, L"F11"},
                WorkspaceShortcut{Capture, VK_F12, 0U, L"F12"},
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
