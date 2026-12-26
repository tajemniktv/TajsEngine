#pragma once

#include "editor/content_browser.h"
#include "editor/view_commands.h"
#include "editor/render_preferences.h"
#include "engine/assets/asset_database.h"
#include "engine/project/project_authoring.h"
#include "engine/platform/system_utilization.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/ui/tajs_ui.h"

#include <array>
#include <bitset>
#include <memory>
#include <functional>
#include <optional>
#include <span>
#include <variant>

namespace tajs::assets {
struct ImportReview;
}

namespace tajs::application {
class PlayRuntime;
}

namespace tajs::capture {
struct Experiment;
}

namespace tajs::platform {
class Window;
}

namespace tajs::scene {
struct ResolvedSceneGraph;
struct HistoryPreview;
}
namespace tajs::renderer {
struct CompletedRenderFrame;
}

namespace tajs::editor {
struct ImportRequest;
struct DiagnosticsView;
class SceneSimulation;
constexpr int no_selection = -1;

enum class AssetPreviewState { Loading, Ready, Stale, Unavailable };
enum class AssetDragPhase { Hover, Drop, Cancel };
enum class AssetDropResult { None, Rejected, Accepted };

struct AssetDropFeedback {
    AssetDropResult result = AssetDropResult::None;
    std::wstring    action;
};

struct AssetDropIntent {
    AssetEvent   edit;
    std::wstring label;
};

struct AssetPreviewStatus {
    AssetPreviewState state;
    std::string       diagnostic;

    bool operator==(AssetPreviewStatus const&) const = default;
};

struct LiveAssetPreview {
    AssetPreviewStatus status{AssetPreviewState::Loading, {}};
    std::uint64_t      displayed_revision = 0;
    ui::Size           image_extent{};
    ui::Point          pan{};
    float              zoom = 1.F;
    bool               viewport = false;

    bool        collision_pending = false;
    std::string collision_status{};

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
    AreaWidth,
    AreaHeight,
    Count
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
    void set_asset_drag_router(std::function<void(ContentEntry const&, ui::Point, AssetDragPhase)> route);
    void set_property_preview(std::function<void(std::optional<AssetEvent>)> preview);
    void set_asset_drop_preview(std::function<std::optional<AssetDropIntent>(assets::AssetId, ui::Point, ui::Rect)> viewport_target,
                                std::function<void(std::optional<AssetEvent>)>                                      preview);
    AssetDropFeedback asset_drop(ContentEntry const& entry, ui::Point point, AssetDragPhase phase, bool native_preview = false);
    void command(Event event);
    [[nodiscard]] bool command_available(Action action, bool explicit_entity = false) const;
    void commit_pending_input();
    void close_active_document();
    void set_document_tabs(std::vector<DocumentTab> tabs, ViewId active, bool detached = false);
    void focus_document_tab(ViewId view);
    void focus_panel_tab(DockPanel panel);
    void set_graph(scene::EntityWorld const& graph, std::span<std::uint8_t const> hidden);
    void set_scene_instance_context(scene::EntityWorld const& authored, scene::ResolvedSceneGraph const& resolved,
                                    scene::EntityId source_placement = 0);
    void clear_scene_instance_context();
    void set_source_edit_name(std::wstring name);
    void set_scene(scene::SceneDocument const& document, std::span<std::uint8_t const> hidden);
    void set_inspector(scene::EntityWorld const& document, int selection);
    void reveal_selection();
    void rename_selection();
    void update_drag(scene::EntityRecord const& object, bool dirty);
    void set_transform_options(bool local, bool snap);
    void set_view(std::wstring scene_name, std::wstring project_name, bool dirty, TransformTool tool, renderer::FrameOptions frame,
                  EditorPreferences const& preferences, bool project_open);
    void set_history(HistoryScope scope, scene::HistoryPreview undo, scene::HistoryPreview redo);
    void set_status(std::wstring value, assets::AssetId imported = {});
    void set_capture_pending(bool pending);
    void set_live_world(std::shared_ptr<application::PlayRuntime> const& play, std::shared_ptr<SceneSimulation> const& simulation);
    void set_pipeline_status(std::wstring detail, bool failed, bool gpu_validation);
    void set_unsaved_actions(std::size_t count);
    void set_system_load(platform::SystemLoad value);
    void set_quality_preview(std::optional<renderer::FrameAvailability> const& availability);
    void set_completed_frame(std::shared_ptr<renderer::CompletedRenderFrame const> frame);
    void bind_diagnostics(std::shared_ptr<DiagnosticsView> view);
    void refresh_diagnostics();
    void bind_panel(DockPanel panel);
    void set_floating_panels(std::bitset<5> panels);
    [[nodiscard]] std::optional<core::Rect> window_dock_preview(core::Point screen, std::optional<DockPanel> panel);
    void set_tab_drag_preview(std::function<bool(std::optional<core::Point>, std::wstring_view, std::wstring_view, bool)> preview,
                              std::function<bool(core::Point)> document_target, std::function<bool(DockPanel, core::Point)> panel_target);
    void close_panel();
    void hide_panel(DockPanel panel);
    [[nodiscard]] bool dock_panel(DockPanel panel, core::Point screen);
    void dock_panel(DockPanel panel, DockSide side);
    [[nodiscard]] bool document_drop_target(core::Point screen) const;
    void transfer_panel_state(DockPanel panel, Workspace const& source);
    [[nodiscard]] bool diagnostics_visible() const;

    void show_inspector();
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
    void set_project_scenes(std::span<assets::NativeAssetEntry const> levels);
    void set_project_content(std::vector<std::filesystem::path> mounts, std::vector<ContentAssetPath> paths, assets::AssetId startup);
    void remap_content_paths(std::filesystem::path const& source, std::filesystem::path const& destination);
    [[nodiscard]] std::filesystem::path import_destination() const;
    [[nodiscard]] assets::AssetId reference_target() const;
    void set_project_references(assets::AssetId target, std::optional<std::vector<scene::ProjectReference>> references, bool show);
    void show_reference_entity();
    void update_asset_payloads(std::shared_ptr<assets::AssetDatabase const> database);
    void set_native_assets(std::shared_ptr<assets::AssetDatabase const> database, assets::AssetId selected = {},
                           bool reset_selection = false);
    [[nodiscard]] ui::TextureId native_asset_thumbnail(assets::AssetId id) const;
    [[nodiscard]] assets::AssetId native_asset_for_thumbnail(ui::TextureId token) const;
    void set_asset_preview_lookup(std::function<AssetPreviewStatus(assets::AssetId)> lookup);
    void refresh_asset_previews();
    void set_assets_busy(bool busy);
    void set_import_progress(std::wstring text, std::function<void()> cancel = {});
    void show_open_menu(std::function<scene::HistoryPreview(Action)> const& preview = {});
    void show_history(std::function<std::vector<scene::HistoryPreview>(Action)> const& history);
    void show_capture_menu(bool exporting, bool comparing, bool has_result);
    void show_experiment(capture::Experiment draft, std::function<void(capture::Experiment)> start);
    void show_content_actions();
    void show_prompt(std::wstring title, std::wstring message, std::function<void(unsigned)> respond, std::wstring accept = L"Save",
                     std::wstring alternate = L"Discard");
    void show_import_review(std::shared_ptr<assets::ImportReview const> review, std::function<void(std::string, std::string)> respond,
                            std::string focus = {}, bool reimport = false,
                            std::function<void(std::vector<std::string>, std::string)> batch = {});
    void show_import(ImportRequest request, std::function<void(ImportRequest const&)> validate,
                     std::function<void(std::optional<ImportRequest>)> respond);
    struct PreferencesView;
    static std::shared_ptr<PreferencesView> create_preferences_view(EditorPreferences value, std::function<void()> apply);
    static bool preferences_dirty(PreferencesView const& view);
    static bool apply_preferences_draft(PreferencesView& view, std::function<void(EditorPreferences const&)> publish);
    void bind_preferences(std::shared_ptr<PreferencesView> view);
    void refresh_settings();
    void show_color_picker(DirectX::XMFLOAT3 value, std::function<void(DirectX::XMFLOAT3)> apply);
    void show_parent_menu(scene::EntityWorld const& document, int selection);

    static constexpr ui::TextureId viewport_texture = 1;
    static constexpr ui::TextureId asset_document_texture = 2;
    void set_live_asset_preview(LiveAssetPreview preview);
    void set_asset_document_input(std::function<bool(ui::InputEvent const&)> input);
    void set_viewport_input(std::function<ui::InputReply(ui::InputEvent const&, ui::Rect)> input);
    void set_navigation(scene::NavigationSettings const* settings, std::wstring status, bool preview, bool busy);
    ui::Rect asset_document_preview_rect();
    void resize(float width_dip, float height_dip, float dpi_scale = 1.F);
    ui::Rect viewport_rect();
    bool viewport_interactive(ui::Point point);
    [[nodiscard]] bool viewport_input_allowed() const;
    [[nodiscard]] bool content_interactive(ui::Point point);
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
