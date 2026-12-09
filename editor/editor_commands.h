#pragma once

#include <span>
#include <string>
#include <string_view>

namespace tajs::editor {
enum class TransformTool { Select, Move, Rotate, Scale, Combined };

enum class Action : unsigned {
    ChooseParent = 521,
    SetParent,
    Open = 100,
    Save,
    SaveAs,
    NewLevel,
    Capture = 106,
    Close,
    OpenFile,
    Undo,
    Redo,
    SelectTool,
    MoveTool,
    DeleteObject = 116,
    Bookmark = 118,
    RestoreCamera,
    ResetCamera,
    Inspector,
    Preferences = 123,
    ProjectLevels,
    ShowOutliner,
    ShowAssets,
    SaveProject = 316,
    SelectObject = 400,
    SetOutput = 403,
    AddMenu = 600,
    ToggleViewportFocus = 602,
    FrameSelection,
    SearchOutliner,
    SaveWorkspaceLayout,
    ToggleObjectVisibility,
    ShowAllObjects,
    ViewModeMenu,
    ToggleOutputLog,
    ToggleTransformSpace = 630,
    ToggleDiagnostics,
    RotateTool = 640,
    ScaleTool,
    ToggleTransformSnap,
    ProjectSettings = 646,
    CombinedTool,
    TogglePreferencesHost,
    ClosePreferences,
    ResetWorkspaceLayout,
    DuplicateObject = 651,
    RenameObject = 652,
    OpenDiagnostics = 653,
    CloseDiagnostics,
};

struct EditorCommand {
    Action            action;
    std::wstring_view label;
};

std::span<EditorCommand const> editor_commands();
std::wstring command_menu_label(Action action);
} // namespace tajs::editor
