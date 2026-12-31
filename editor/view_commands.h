#pragma once

#include "editor/document_views.h"
#include "editor/editor_commands.h"
#include "engine/assets/animation_edit.h"
#include "engine/core/input_event.h"
#include "engine/project/project_authoring.h"

#include <functional>
#include <variant>

namespace tajs::scene {
struct ComponentValues;
}

namespace tajs::editor {
enum class DockPanel;
enum class DockSide;
struct HistoryScope {
    std::uint64_t                     generation = 0;
    std::optional<scene::DocumentKey> target{};

    bool operator==(HistoryScope const&) const = default;
};

struct Event {
    Action                       action;
    int                          index = 0;
    unsigned                     light_slot = 0;
    renderer::NormalFilter       normal_filter = renderer::NormalFilter::Current;
    std::wstring                 value{};
    scene::EntityId              entity = 0;
    scene::EntityId              target_entity = 0;
    ViewId                       view = 0;
    std::vector<scene::EntityId> entities{};
    ui::SelectionChange          selection_change = ui::SelectionChange::Replace;
    std::uint64_t                history_action = 0;
    HistoryScope                 history_scope{};
    bool                         stop_live_world = false;
};

enum class AssetAction {
    Import,
    Create,
    CreateScene,
    Duplicate,
    Rename,
    Move,
    Delete,
    Reimport,
    Place,
    AssignMaterial,
    ApplyMaterialVariant,
    SetMaterialParent,
    SetMaterialParameter,
    SetMaterialTexture,
    SetMeshSlotMaterial,
    SetTextureColorSpace,
    SetTextureCompression,
    SetTextureLimit,
    SetTextureMipmaps,
    SetEnvironment,
    AddComponent,
    CreateEntity,
    RemoveComponent,
    SetComponentValues,
    MakeActive,
    ViewFromCamera,
    AlignCameraToView,
    AssignMesh,
    UpdateSceneFromSelection,
    EditSourceInContext,
    ExitSourceContext,
    RevertSceneOverrides,
    DetachSceneInstance,
    SetEntityProperty,
    TerrainAnchor,
    AddTerrainRegion,
    MoveTerrainRegion,
    ControlPreview,
    CopyAnimation,
    EditAnimationKey,
    CreateSlotInstance,
    SetMeshCollision,
    FindReferences,
    NavigateReference,
    Relink,
    SetMeshBuildSetting,
    SetTerrainParameter,
    SculptTerrain,
    ImportTerrainHeightmap,
    ExportTerrainHeightmap,
    BakeTerrainMesh,
    SaveTerrainAsset,
    SetTerrainPaintMaterial,
    ImportTerrainPaintWeights,
    ExportTerrainPaintWeights,
    SetNavigation,
    PreviewNavigation,
    BakeNavigation,
    CancelNavigation,
    ExcludeNavigationSelection,
    MoveNavigationExclusion,
    RemoveNavigationExclusion,
    SetSkyParameter,
    BrowseRefresh,
    BrowseOpen,
    BrowseCreateFolder,
    BrowseRename,
    BrowseDuplicate,
    BrowseDelete,
    BrowseMove,
    RelocateScene,
    DuplicateScene,
    SetStartupScene,
    DeleteScene,
    RepairSceneMember
};

enum class PreviewCommand {
    PlayClip,
    PauseClip,
    SeekClip,
    ResetClip,
    PlaySky,
    PauseSky,
    PlayParticles,
    PauseParticles,
    Freeze,
    Resume,
    Reset
};

struct AssetEvent {
    AssetAction                                   action;
    assets::AssetId                               asset{}, reference{};
    assets::AssetKind                             kind = assets::AssetKind::StaticMesh;
    std::string                                   property{};
    std::optional<std::wstring>                   value{};
    assets::SharedCollision                       collision = assets::SharedCollision::None;
    scene::EntityId                               entity = 0;
    std::optional<assets::AssetTextureBinding>    texture_binding{};
    std::filesystem::path                         path{}, destination{};
    std::optional<core::Point>                    viewport_drop{};
    std::optional<scene::ProjectReference>        project_reference{};
    ViewId                                        view = 0;
    std::optional<assets::TerrainBrush>           terrain_brush{};
    std::vector<assets::TerrainStrokePoint>       terrain_stroke{};
    std::vector<std::size_t>                      terrain_stroke_breaks{};
    std::shared_ptr<assets::TerrainSource const>  terrain_stroke_source{};
    std::shared_ptr<scene::ComponentValues const> component_values{};
    scene::EntityId                               terrain_target = 0;
    int                                           region_dx = 0, region_dz = 0;
    std::optional<assets::AnimationKeyEdit>       animation_key{};
    PreviewCommand                                preview = PreviewCommand::PlayClip;
    scene::SceneEntityAddress                     missing_member{};
    scene::EntityId                               replacement_member = 0;
};

enum class DocumentAction { Open, Activate, Close, Detach, Dock };

struct DocumentCommand {
    DocumentAction             action;
    ViewId                     view = 0;
    scene::DocumentKey         document{};
    std::optional<core::Point> screen_drop{};
};

enum class PanelAction { Detach, Dock, Close, Activate };

struct PanelCommand {
    PanelAction                action;
    DockPanel                  panel;
    std::optional<core::Point> screen_drop{};
    std::optional<DockSide>    side{};
};

struct ProjectSettingsCommand {
    ViewId                      view = 0;
    scene::DocumentKey          document{};
    std::string                 property{};
    std::optional<std::wstring> value{};
    bool                        diagnostics = false;
};

using WorkspaceCommand = std::variant<Event, AssetEvent, DocumentCommand, ProjectSettingsCommand, PanelCommand>;
using WorkspaceCommandSink = std::function<void(WorkspaceCommand)>;

} // namespace tajs::editor
