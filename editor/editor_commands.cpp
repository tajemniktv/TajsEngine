#include "editor/editor_commands.h"

#include <array>

namespace tajs::editor
    {
    namespace
        {
        using enum Action;

        constexpr std::array commands{
                EditorCommand{OpenFile, L"Open..."},
                EditorCommand{NewScene, L"New level"},
                EditorCommand{Save, L"Save level"},
                EditorCommand{SaveAs, L"Save level as..."},
                EditorCommand{SaveProject, L"Save project..."},
                EditorCommand{Undo, L"Undo"},
                EditorCommand{Redo, L"Redo"},
                EditorCommand{EditorSettings, L"Editor preferences"},
                EditorCommand{EngineSettings, L"Engine preferences"},
                EditorCommand{ProjectSettings, L"Project settings"},
                EditorCommand{SearchOutliner, L"Find objects"},
                EditorCommand{ToggleOutputLog, L"Output Log"},
                EditorCommand{ShowAssets, L"Content"},
                EditorCommand{ViewModeMenu, L"Viewport outputs"},
                EditorCommand{ToggleViewportFocus, L"Focus"},
                EditorCommand{Capture, L"Save PNG"},
                EditorCommand{SelectTool, L"Select tool"},
                EditorCommand{MoveTool, L"Move tool"},
                EditorCommand{RotateTool, L"Rotate tool"},
                EditorCommand{ScaleTool, L"Scale tool"},
                EditorCommand{ToggleTransformSnap, L"Toggle transform snapping"},
                EditorCommand{FrameSelection, L"Frame selection"},
                EditorCommand{DeleteObject, L"Delete selection"},
                EditorCommand{ToggleObjectVisibility, L"Toggle object visibility"},
                EditorCommand{ToggleTransformSpace, L"Switch world or local axes"},
                EditorCommand{Bookmark, L"Bookmark camera"},
                EditorCommand{RestoreCamera, L"Restore bookmarked camera"},
                EditorCommand{ResetCamera, L"Reset camera"},
                };
        } // namespace

    std::span <const EditorCommand> editor_commands()
        {
        return commands;
        }
    } // namespace tajs::editor
