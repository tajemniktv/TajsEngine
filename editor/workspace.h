#pragma once

#include "editor/document_views.h"
#include "editor/editor_commands.h"
#include "editor/render_preferences.h"
#include "engine/assets/asset_database.h"
#include "engine/project/project_authoring.h"
#include "engine/platform/system_utilization.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/ui/tajs_ui.h"

#include <array>
#include <memory>
#include <functional>
#include <span>
#include <variant>

namespace tajs::platform {
class Window;
}

namespace tajs::editor {
constexpr int no_selection = -1;

enum class AssetPreviewState { Loading, Ready, Unavailable };

struct AssetPreviewStatus {
    AssetPreviewState state;
    std::string       diagnostic;

    bool operator==(AssetPreviewStatus const&) const = default;
};

struct LiveAssetPreview {
    AssetPreviewStatus status{AssetPreviewState::Loading, {}};
    ui::Size           image_extent{};
    ui::Point          pan{};
    float              zoom = 1.F;
    bool               viewport = false;

    bool operator==(LiveAssetPreview const&) const = default;
};

enum class Field : unsigned {
    Name,
    X,
    Y,
    Z,
    LightRed,
    LightGreen,
    LightBlue,
    LightIntensity,
    LightRange,
    SpotInner,
    SpotOuter,
    RotationX,
    RotationY,
    RotationZ,
    ScaleX,
    ScaleY,
    ScaleZ,
    Count
};

struct Event {
    Action          action;
    int             index = 0;
    std::wstring    value{};
    scene::EntityId entity = 0;
    scene::EntityId target_entity = 0;
    ViewId          view = 0;
};

enum class AssetAction {
    Import,
    Create,
    Duplicate,
    Rename,
    Move,
    Delete,
    Reimport,
    Place,
    AssignMaterial,
    SetMaterialParent,
    SetMaterialParameter,
    SetMaterialTexture,
    SetMeshSlotMaterial,
    SetTextureColorSpace,
    SetTextureCompression,
    SetTextureMipmaps,
    SetEnvironment,
    AddComponent,
    CreateEntity,
    RemoveComponent,
    MakeActive,
    ViewFromCamera,
    AlignCameraToView,
    AssignMesh,
    UpdateComposition,
    SetCompositionProperty,
    SetEntityProperty,
    CreateSlotInstance,
    SetMeshCollision,
    FindReferences,
    NavigateReference,
    Relink,
    SetMeshBuildSetting,
    BrowseRefresh,
    BrowseOpen,
    BrowseCreateFolder,
    BrowseRename,
    BrowseDuplicate,
    BrowseDelete,
    BrowseMove,
    RelocateLevel,
    DuplicateLevel,
    DeleteLevel
};

struct AssetEvent {
    AssetAction                                action;
    assets::AssetId                            asset{}, reference{};
    assets::AssetKind                          kind = assets::AssetKind::StaticMesh;
    std::string                                property{};
    std::optional<std::wstring>                value{};
    unsigned                                   slot = 0;
    scene::EntityId                            entity = 0;
    std::optional<assets::AssetTextureBinding> texture_binding{};
    bool                                       managed_source = false;
    std::filesystem::path                      path{}, destination{};
    std::optional<ui::Point>                   viewport_drop{};
    std::optional<scene::ProjectReference>     project_reference{};
    ViewId                                     view = 0;
};

enum class DocumentAction { Open, Activate, Close, Save, Detach, Dock };

struct DocumentCommand {
    DocumentAction     action;
    ViewId             view = 0;
    scene::DocumentKey document{};
};

enum class ProjectSettingsOperation { SetValue, ActivateLayer, AddProfile, RenameProfile, RemoveProfile };

struct ProjectSettingsCommand {
    ProjectSettingsOperation    operation;
    ViewId                      view = 0;
    scene::DocumentKey          document{};
    std::string                 layer{}, property{};
    std::optional<std::wstring> value{};
};

using WorkspaceCommand = std::variant<Event, AssetEvent, DocumentCommand, ProjectSettingsCommand>;
using WorkspaceCommandSink = std::function<void(WorkspaceCommand)>;

struct ContentAssetPath {
    assets::AssetId       id;
    std::filesystem::path path;
};

class Workspace {
public:
    struct Profile {
        std::uint64_t rebuilds = 0, draws = 0;
        double        rebuild_ms = 0, draw_ms = 0;
    };

    explicit Workspace(platform::Window& window);
    ~Workspace();
    Workspace(Workspace const&) = delete;
    Workspace& operator=(Workspace const&) = delete;

    void set_command_sink(WorkspaceCommandSink sink);
    void command(Event event);
    void commit_pending_input();
    void close_active_document();
    void set_document_tabs(std::vector<DocumentTab> tabs, ViewId active, bool detached = false);
    void set_graph(scene::EntityGraph const& graph, std::span<std::uint8_t const> hidden);
    void set_scene(scene::LevelDocument const& document, std::span<std::uint8_t const> hidden);
    void set_inspector(scene::EntityGraph const& document, int selection);
    void update_drag(scene::EntityRecord const& object, bool dirty);
    void set_transform_options(bool local, bool snap);
    void set_view(std::wstring scene_name, std::wstring project_name, bool dirty, TransformTool tool, bool can_undo, bool can_redo,
                  renderer::FrameOptions frame, EditorPreferences const& preferences, bool project_open);
    void set_status(std::wstring value);
    void set_system_load(platform::SystemLoad value);
    void set_presentation_rate(double fps);
    void set_timings(renderer::PassTimings const& timings, renderer::FramePlan const& plan, unsigned path_samples);

    enum class Panel { Inspector, AssetInspector };

    void show_panel(Panel page);
    void show_project_levels(bool from_tabs);
    void show_asset_browser(bool visible);
    void toggle_asset_browser();
    void toggle_output_log();
    void toggle_diagnostics();
    void show_add_menu();
    void show_view_picker();
    void toggle_viewport_focus();
    void search_outliner();
    void restore_layout(WorkspacePreferences preferences);
    [[nodiscard]] WorkspacePreferences const& layout_preferences() const;
    void set_project_levels(std::span<scene::NativeLevelEntry const> levels);
    void set_project_content(std::vector<std::filesystem::path> mounts, std::vector<ContentAssetPath> paths, assets::AssetId startup);
    void remap_content_paths(std::filesystem::path const& source, std::filesystem::path const& destination);
    [[nodiscard]] assets::AssetId reference_target() const;
    void set_project_references(assets::AssetId target, std::optional<std::vector<scene::ProjectReference>> references, bool show);
    void show_reference_entity();
    void set_native_assets(assets::AssetDatabase const& database, assets::AssetId selected = {}, bool reset_selection = false);
    [[nodiscard]] ui::TextureId native_asset_thumbnail(assets::AssetId id) const;
    [[nodiscard]] assets::AssetId native_asset_for_thumbnail(ui::TextureId token) const;
    void set_asset_preview_lookup(std::function<AssetPreviewStatus(assets::AssetId)> lookup);
    void refresh_asset_previews();
    void set_assets_busy(bool busy);
    void show_open_menu();
    void show_prompt(std::wstring title, std::wstring message, std::function<void(unsigned)> respond, std::wstring accept = L"Save",
                     std::wstring alternate = L"Discard");
    struct PreferencesView;
    static std::shared_ptr<PreferencesView> create_preferences_view(EditorPreferences value, std::function<void(EditorPreferences)> apply);
    void bind_preferences(std::shared_ptr<PreferencesView> view, bool detached);
    void close_preferences();
    void show_color_picker(DirectX::XMFLOAT3 value, std::function<void(DirectX::XMFLOAT3)> apply);
    void show_parent_menu(scene::EntityGraph const& document, int selection);

    static constexpr ui::TextureId viewport_texture = 1;
    static constexpr ui::TextureId asset_document_texture = 2;
    void set_live_asset_preview(LiveAssetPreview preview);
    void set_asset_document_input(std::function<bool(ui::InputEvent const&)> input);
    ui::Rect asset_document_preview_rect();
    void resize(float width_dip, float height_dip);
    ui::Rect viewport_rect();
    bool viewport_interactive(ui::Point point);
    [[nodiscard]] bool content_interactive(ui::Point point);
    [[nodiscard]] bool caption_interactive(ui::Point point) const;
    [[nodiscard]] bool caption_maximize(ui::Point point) const;
    [[nodiscard]] std::optional<ui::Rect> text_caret() const;
    ui::DrawList const& draw_list();
    [[nodiscard]] Profile profile() const;
    bool consume_present_dirty();
    bool input(ui::InputEvent const& event);
    [[nodiscard]] bool input_captured() const;
    void cancel_input();
    ui::Tree& semantic_tree();
    void poll();

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace tajs::editor
