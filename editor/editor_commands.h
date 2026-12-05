#pragma once

#include <span>
#include <string>
#include <string_view>

namespace tajs::editor {

enum class MaterialWidgetCommand : unsigned { PickColor = 3, ChooseTexture, ClearTexture, ResetTexture };

enum class Action : unsigned {
    AddGroup = 520, ChooseParent, SetParent,
    Open = 100, Save, SaveAs, NewScene, OpenLab, Capture = 106, Close, OpenFile,
    Undo, Redo, SelectTool, MoveTool, AddBox, AddColumn, DeleteObject, UseCamera = 117,
    Bookmark, RestoreCamera, ResetCamera, Inspector, Settings, EditorSettings, ProjectScenes,
    ShowOutliner, ShowAssets, ImportAsset, PlaceAsset, ReimportAsset,
    ToggleOcclusion = 304, ToggleReflections, ResetSettings = 307,
    AddPointLight = 309, AddSpotLight, ToggleLightShadows, ToggleGpuCulling,
    ChooseEnvironment, ClearEnvironment, ToggleRayOcclusion, SaveProject,
    ToggleHybridReflections, ToggleTemporalAntialiasing, ToggleDiffuseProbes,
    SelectObject = 400, CommitField, SetOutput = 403, SetTechnique, CommitExposure,
    CommitRenderParameter = 407, OpenProjectScene, CloseProjectSceneTab,
    AddMenu = 600, LayoutMenu, ToggleViewportFocus, FrameSelection, SearchOutliner, SaveWorkspaceLayout,
    ToggleObjectVisibility, ShowAllObjects, ViewModeMenu, ToggleOutputLog,
    ResetMaterial = 611, CommitMaterialProperty = 621, ToggleTransformSpace = 630, ToggleDiagnostics,
    MinimizeWindow, ToggleMaximizeWindow
};

struct EditorCommand {
    Action action;
    std::wstring_view label;
};

std::span<const EditorCommand> editor_commands();
std::wstring command_menu_label(Action action);

} // namespace tajs::editor
