#pragma once

#include <map>
#include <optional>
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
    NewScene,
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
    ProjectScenes,
    ShowOutliner,
    ShowAssets,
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
    ResetWorkspaceLayout = 650,
    DuplicateObject = 651,
    RenameObject = 652,
    UiGallery,
    RetryViewportPipelines,
    ContentActions,
    DetachDocument,
    RedockDocument,
    NewSceneViewport,
    SaveAll,
    CaptureMenu,
    CaptureConverged,
    CancelCapture,
    ToggleWalking,
    ImportAssets,
    PlayScene,
    PlaySceneWalking,
    ToggleSimulation,
    GeometryLab,
    UndoProject,
    RedoProject,
    ProjectHistory,
    PlaySceneWithoutPlayer,
    CompareRenderers,
    OpenComparison,
    OpenExperiments,
};

constexpr bool history_command(Action action) {
    return action == Action::Undo || action == Action::Redo || action == Action::UndoProject || action == Action::RedoProject;
}

enum class ShortcutScope { Workspace, Outliner, Viewport, Graph, Content };

struct KeyChord {
    unsigned key = 0;
    bool     control = false;
    bool     shift = false;
    bool     alt = false;
    bool operator==(KeyChord const&) const = default;
};

using KeyBindings = std::map<Action, std::optional<KeyChord>>;

struct EditorCommand {
    Action                  action;
    std::string_view        id;
    std::wstring_view       label;
    wchar_t                 icon = 0;
    ShortcutScope           scope = ShortcutScope::Workspace;
    std::optional<KeyChord> shortcut{};
};

std::span<EditorCommand const> editor_commands();
std::wstring command_menu_label(Action action, KeyBindings const& overrides = {}, std::wstring_view label = {});
} // namespace tajs::editor
