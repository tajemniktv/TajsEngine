#include "editor/editor_commands.h"

#include <array>

namespace tajs::editor
    {
    namespace
        {
        using enum Action;

        constexpr std::array commands{
                EditorCommand{.action = OpenFile, .label = L"Open..."},
                EditorCommand{.action = NewScene, .label = L"New level"},
                EditorCommand{.action = Save, .label = L"Save level"},
                EditorCommand{.action = SaveAs, .label = L"Save level as..."},
                EditorCommand{.action = SaveProject, .label = L"Save project..."},
                EditorCommand{.action = Undo, .label = L"Undo"},
                EditorCommand{.action = Redo, .label = L"Redo"},
                EditorCommand{.action = EditorSettings, .label = L"Editor preferences"},
                EditorCommand{.action = EngineSettings, .label = L"Engine preferences"},
                EditorCommand{.action = ProjectSettings, .label = L"Project settings"},
                EditorCommand{.action = SearchOutliner, .label = L"Find objects"},
                EditorCommand{.action = ToggleOutputLog, .label = L"Output Log"},
                EditorCommand{.action = ShowAssets, .label = L"Content"},
                EditorCommand{.action = ViewModeMenu, .label = L"Viewport outputs"},
                EditorCommand{.action = ToggleViewportFocus, .label = L"Focus"},
                EditorCommand{.action = Capture, .label = L"Save PNG"},
                EditorCommand{.action = SelectTool, .label = L"Select tool"},
                EditorCommand{.action = MoveTool, .label = L"Move tool"},
                EditorCommand{.action = RotateTool, .label = L"Rotate tool"},
                EditorCommand{.action = ScaleTool, .label = L"Scale tool"},
                EditorCommand{.action = ToggleTransformSnap, .label = L"Toggle transform snapping"},
                EditorCommand{.action = FrameSelection, .label = L"Frame selection"},
                EditorCommand{.action = DeleteObject, .label = L"Delete selection"},
                EditorCommand{.action = ToggleObjectVisibility, .label = L"Toggle object visibility"},
                EditorCommand{.action = ToggleTransformSpace, .label = L"Switch world or local axes"},
                EditorCommand{.action = Bookmark, .label = L"Bookmark camera"},
                EditorCommand{.action = RestoreCamera, .label = L"Restore bookmarked camera"},
                EditorCommand{.action = ResetCamera, .label = L"Reset camera"},
                };
        } // namespace

    std::span <EditorCommand const> editor_commands()
        {
        return commands;
        }
    } // namespace tajs::editor
