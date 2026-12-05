#pragma once

#include <span>
#include <string>
#include <string_view>

namespace tajs::editor
    {
    enum class TransformTool { Select, Move, Rotate, Scale };

    enum class Action : unsigned
        {
        AddGroup = 520, ChooseParent, SetParent,
        Open = 100, Save, SaveAs, NewScene, Capture = 106, Close, OpenFile,
        Undo, Redo, SelectTool, MoveTool, AddBox, AddColumn, DeleteObject, UseCamera = 117,
        Bookmark, RestoreCamera, ResetCamera, Inspector, Settings, EditorSettings, ProjectScenes,
        ShowOutliner, ShowAssets,
        ResetSettings         = 307,
        AddPointLight         = 309, AddSpotLight, ChooseEnvironment = 313, ClearEnvironment, SaveProject = 316,
        SelectObject          = 400, SetOutput                       = 403,
        CommitRenderParameter = 407, OpenProjectScene, CloseProjectSceneTab,
        AddMenu               = 600, LayoutMenu, ToggleViewportFocus, FrameSelection, SearchOutliner, SaveWorkspaceLayout,
        ToggleObjectVisibility, ShowAllObjects, ViewModeMenu, ToggleOutputLog,
        ToggleTransformSpace = 630, ToggleDiagnostics,
        MinimizeWindow, ToggleMaximizeWindow, EngineSettings,
        RotateTool      = 640, ScaleTool, ToggleTransformSnap,
        ProjectSettings = 646, EditLevelSetting, ResetLevelSetting
        };

    struct EditorCommand
        {
        Action            action;
        std::wstring_view label;
        };

    std::span <const EditorCommand> editor_commands();
    std::wstring                    command_menu_label(Action action);
    } // namespace tajs::editor
