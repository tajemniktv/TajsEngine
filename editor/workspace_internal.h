#pragma once

#include "editor/ui_theme.h"
#include "editor/asset_import.h"

#include "engine/assets/derived_data_preferences.h"
#include "engine/scene/material_variants.h"

#include "editor/workspace.h"
#include "editor/diagnostics/diagnostics.h"
#include "editor/workspace_layout.h"
#include "engine/core/log.h"
#include "engine/platform/window.h"
#include "engine/project/project_authoring_session.h"
#include "engine/ui/controls/containers.h"
#include "engine/ui/controls/review.h"
#include "engine/ui/controls/popup_menu.h"
#include "tools/capture/experiment.h"

#include <array>
#include <functional>
#include <memory>
#include <string_view>
#include <unordered_map>

namespace tajs::application {
struct PlayFrame;
}

namespace tajs::editor {
struct Workspace::PreferencesView {
    struct CachePreferencesForm {
        assets::DerivedDataPreferences draft;
        assets::DerivedDataPreferences saved;
        std::wstring                   budget;
        std::wstring                   status;
        std::uint64_t                  used_bytes = 0;
    };

    EditorPreferences     editor;
    EditorPreferences     saved_editor;
    CachePreferencesForm  cache;
    std::function<void()> apply;
    std::wstring          error;
    std::wstring          cache_diagnostic;
    std::wstring          status;
    std::wstring          editor_search;
    float                 editor_scroll = 0.0F;
    bool                  keybind_page = false;
    float                 keybind_scroll = 0.F;

    std::optional<Action> capture_keybind;
};

struct Workspace::State {
    using Box = ui::Rect;
    using Item = ui::Widget;
    using Color = ui::Color;

    enum class Icon : wchar_t {
        None = 0,
        Sun = 0xe706,
        ChevronDown = 0xe70d,
        Plus = 0xe710,
        More = 0xe712,
        Settings = 0xe713,
        Link = 0xe71b,
        Filter = 0xe71c,
        Search = 0xe721,
        Camera = 0xe722,
        Reset = 0xe72c,
        Check = 0xe73e,
        Delete = 0xe74d,
        Save = 0xe74e,
        Spot = 0xe754,
        ChevronRight = 0xe76c,
        Globe = 0xe774,
        Redo = 0xe7a6,
        Undo = 0xe7a7,
        Box = 0xe7b8,
        Move = 0xe7c2,
        Select = 0xe7c9,
        FolderOpen = 0xe838,
        Eye = 0xe890,
        Log = 0xe8a5,
        Grid = 0xe8a9,
        Folder = 0xe8b7,
        Image = 0xe8b9,
        Close = 0xe8bb,
        Play = 0xe768,
        Group = 0xe902,
        Focus = 0xe92d,
        Layout = 0xe952,
        Frame = 0xe9a6,
        Diagnostics = 0xe9d9,
        Light = 0xea80,
        Hierarchy = 0xf168,
        List = 0xe8fd,
        EyeOff = 0xed1a,
        Mesh = 0xe914,
        Material = 0xe790
    };

    using MenuItem = ui::MenuItem;

    struct ReviewView {
        std::shared_ptr<assets::ImportReview const>   proposal;
        std::function<void(std::string, std::string)> respond;
        ui::ReviewBrowser::ChooseBatch                batch;
        std::vector<std::string>                      keys;
        std::size_t                                   blocking = 0, problems = 0;
        std::string                                   action = "cancel", value;
        bool                                          reimport = false;
        std::wstring                                  summary;
        std::string                                   hierarchy;
    };

    struct HistoryView {
        HistoryScope                                         scope;
        std::wstring                                         document;
        std::map<Action, std::vector<scene::HistoryPreview>> stacks;
        Action                                               action = Action::UndoProject;
    };

    struct ExperimentView {
        capture::Experiment                      draft;
        std::function<void(capture::Experiment)> start;
    };

    struct Modal {
        Modal();
        std::optional<ReviewView>                         review;
        std::unique_ptr<HistoryView>                      history;
        std::unique_ptr<ExperimentView>                   experiment;
        std::wstring                                      title;
        std::wstring                                      message;
        std::wstring                                      error;
        std::function<void(unsigned)>                     respond;
        std::function<void(DirectX::XMFLOAT3)>            apply_color;
        std::function<void(std::wstring)>                 apply_text;
        std::optional<ImportRequest>                      import_request;
        std::function<void(ImportRequest const&)>         validate_import;
        std::function<void(std::optional<ImportRequest>)> respond_import;
        bool                                              import_allow_missing_textures = false;
        std::wstring                                      entry;
        std::wstring                                      confirm_button;
        std::wstring                                      accept_button = L"Save";
        std::wstring                                      alternate_button = L"Discard";
        DirectX::XMFLOAT3                                 color{};
    };

    struct OutlinerRow {
        scene::EntityId entity = 0;
        int             object = no_selection;
        unsigned        depth = 0;
        std::wstring    name;
        Icon            glyph = Icon::Group;
        bool            hidden = false;
        assets::AssetId mesh{};
        bool            expandable = false;
        bool            terrain = false;
        bool            data_layer = false;
        bool            layer_active = true;
    };

    void select_row(OutlinerRow const& row, ui::SelectionChange operation);

    struct SceneInstanceContext {
        assets::AssetId                                   source;
        scene::EntityId                                   instance = 0;
        std::size_t                                       overrides = 0;
        std::wstring                                      instance_name{};
        bool                                              source_member = false;
        std::vector<std::pair<std::string, std::wstring>> changes{};
        std::vector<scene::SceneEntityAddress>            unresolved{};
    };

    enum class Splitter { LeftDock, RightDock, Drawer };
    enum class GraphInputFocus { None, Outliner, Viewport };
    static constexpr float outliner_row_height = 28.F;

    enum LogLevel { All, Debug, Info, Warning, Error };

    explicit State(platform::Window& window);
    Profile profile;

    static constexpr Color canvas = editor_theme.canvas, header = editor_theme.chrome, panel = editor_theme.panel,
                           field = editor_theme.field, border = editor_theme.border, selected = editor_theme.selection,
                           text = editor_theme.text, muted = editor_theme.muted, accent = editor_theme.accent, live = editor_theme.live,
                           warning = editor_theme.warning;

    static Box box(RECT r) {
        return {.x = static_cast<float>(r.left),
                .y = static_cast<float>(r.top),
                .width = static_cast<float>(r.right - r.left),
                .height = static_cast<float>(r.bottom - r.top)};
    }

    static bool inside(Box b, ui::Point p) { return p.x >= b.x && p.y >= b.y && p.x < b.x + b.width && p.y < b.y + b.height; }

    static std::wstring number(float value);
    static bool matches(std::wstring_view value, std::wstring_view query);
    static Item node(std::string id, ui::Role role, Box b, std::wstring label = {});
    static void surface(ui::DrawList& out, Box b, Color color, bool outline = false);
    static void draw_icon(ui::DrawList& out, Box b, Icon icon, Color color = text, float size = 16);
    void style_button(Item& item, Icon icon, bool active = false, bool icon_only = false, bool quiet = false, bool dropdown = false);
    static void caption(ui::DrawList& out, Box b, std::wstring_view value, ui::StyleRef const& style, Color color = text,
                        ui::TextOverflow overflow = ui::TextOverflow::Ellipsis);
    static std::string key(std::string_view group, std::size_t id);
    static Item& region(Item& parent, std::string id, ui::Role role, Box b, std::wstring name = {}, Color color = panel);
    Item& label(Item& parent, std::string id, Box b, std::wstring value, Color color = text, bool heading = false,
                ui::TextOverflow overflow = ui::TextOverflow::Ellipsis);
    Item& label_role(Item& parent, std::string id, Box b, std::wstring value, ui::TextRole role, Color color = text,
                     ui::TextOverflow overflow = ui::TextOverflow::Ellipsis);
    void refresh_ui_style(bool force = false);
    [[nodiscard]] WorkspaceChromeMetrics chrome_metrics() const noexcept;
    Item& button(Item& parent, std::string id, Box b, std::wstring title, std::function<void()> activate, bool enabled = true,
                 bool active = false, ui::Role role = ui::Role::Button, std::wstring value = {});
    Item& command(Item& parent, Box b, std::wstring title, Action action, bool enabled = true, bool active = false);
    Item& edit_field(Item& parent, std::string id, Box b, std::wstring title, std::wstring value, std::function<void(std::wstring)> commit,
                     bool enabled = true, bool live_edit = false);
    Box distance_field_bounds(Item& parent, std::string const& id, Box b);
    void distance_field(Item& parent, std::string id, Box b, std::wstring title, float meters, ui::Controls::SetText commit,
                        bool enabled = true);
    void slider(Item& parent, std::string id, Box b, std::wstring title, float value, std::function<void(float)> commit, bool enabled);
    Item& scroll(Item& parent, std::string id, Box b, std::wstring title, float& offset, float content_height);
    void scrollbar(Item& parent, std::string id, Box b, float& offset, float content_height);
    void splitter(Item& parent, Box b, Splitter kind);
    void dock_drag(Item& item, DockPanel panel);
    void place_panel(DockPanel panel, std::optional<DockSide> side = {}, std::optional<DockPanel> before = {});
    void toggle_panel(DockPanel panel);
    [[nodiscard]] std::optional<DockPanel> dock_tab_at(ui::Point point, DockPanel excluding);
    void send_panel(PanelCommand command);
    static constexpr float dock_drop_size = 52.F;
    [[nodiscard]] std::optional<ui::Dock> dock_target(ui::Point position) const;
    [[nodiscard]] Box dock_preview_bounds(DockPanel panel, ui::Dock side) const;
    void preview_tab_drag(std::optional<ui::Point> point, std::wstring const& title, std::optional<DockPanel> panel = {});
    void bind_document_tab_drag(Item& item, DocumentTab const& tab);
    [[nodiscard]] std::filesystem::path content_folder_target(ui::Point point);
    [[nodiscard]] bool document_drag_out(ui::Point point) const;
    void paint_drag_preview(ui::DrawList& out) const;

    void send(Event event);
    [[nodiscard]] bool command_available(Action action, bool explicit_entity = false) const;
    [[nodiscard]] bool structure_editable(scene::EntityId entity) const;
    [[nodiscard]] bool parent_allowed(scene::EntityId entity, scene::EntityId parent) const;
    void send_asset(AssetEvent event);
    void send_document(DocumentCommand command);
    void open_document(scene::DocumentKind kind, assets::AssetId id);
    [[nodiscard]] DocumentTab const* active_tab() const;
    [[nodiscard]] bool tab_dirty(DocumentTab const& tab) const;
    [[nodiscard]] assets::AssetId active_document(scene::DocumentKind kind) const;
    [[nodiscard]] SceneDocumentViewState& scene_view();
    void update_title() const;
    void request(bool layout = true);
    void arrange_workspace();
    void apply_layout(WorkspacePreferences value, bool persist = true);
    void open_menu(std::string id, Box anchor, std::vector<MenuItem> entries, bool searchable = false, bool viewport_owner = false);
    [[nodiscard]] std::vector<MenuItem> entity_creation_items(scene::EntityId parent = 0);
    [[nodiscard]] std::vector<MenuItem> preview_items();
    [[nodiscard]] std::vector<MenuItem> component_creation_items(scene::EntityId entity, std::string anchor);
    void close_menu();
    void build_menu(Item& root);
    void build_modal(Item& root);
    void build_import_review(Item& root);
    void build_history(Item& root, Modal const& form);
    void build_experiment(Item& root);
    void select_history(Action action);
    ui::ReviewBrowser review_browser;
    void build_import_options(Item& dialog, float width);
    void refresh_import_defaults();
    void build_preferences(Item& root, Box bounds);
    void build_keybind_preferences(Item& shell, Box bounds);
    bool capture_keybind(ui::InputEvent const& event);
    std::wstring shortcut_hint(Action action, std::wstring title) const;
    Item& settings_shell(Item& root, Box& bounds, bool project, bool second, std::wstring const& query, std::function<void(bool)> choose,
                         std::function<void(std::wstring)> search);
    void build_settings_tabs(Item& parent, bool project_selected);
    void build_editor_preferences(Item& dialog, float width, float height);
    void apply_preferences();
    void build_cache_preferences(Item& dialog, float width);
    void build_project_settings_document(Item& root, Box bounds, DocumentTab const& tab);
    void build_project_settings(Item& dialog, float width, float height, DocumentTab const& tab);
    static bool matches_render_setting(scene::RenderSettingDefinition const& setting, std::wstring_view query);
    float setting_row(Item& list, std::string const& id, float y, float width, core::SettingDefinition const& definition,
                      core::SettingValue const& value, core::SettingChoices choices,
                      std::function<void(std::optional<std::wstring>)> commit, bool flexible_height = false,
                      std::string_view inactive_reason = {});
    void build_diagnostics_settings(Item& dialog, float width, float height, DocumentTab const& tab,
                                    std::function<void(ProjectSettingsCommand)> const& edit);
    Modal& begin_modal(bool discard = false);
    void finish_modal(unsigned choice);
    [[nodiscard]] std::wstring save_label() const;
    void build_header(Item& root);
    void build_document_tabs(Item& root);
    void build_terrain_toolbar(Item& root, SceneDocumentViewState& level, Box area);
    void build_overview(Item& root, Box area);
    void build_viewport(Item& root);
    void build_camera_toolbar(Item& root, Box bounds);
    void update_terrain_hover_modifiers(ui::InputEvent const& event);
    void build_chrome(Item& root);
    void build_status(Item& root);
    void build_detached_header(Item& root);
    void build_outliner(Item& root, Box b);
    void build_details(Item& root, Box b);
    void build_play_view(Item& root, Box bounds);
    void build_live_outliner(Item& root, Box bounds);
    void build_live_details(Item& root, Box bounds);
    void poll_live_world();
    bool live_world() const { return !play.expired() || !simulation.expired(); }
    bool play_key(ui::InputEvent const& event);
    ui::InputReply play_pointer(ui::InputEvent event, Box bounds);
    void animation_timeline(Item& list, float& y, float width, float row, scene::EntityId entity, assets::AssetRecord const& record,
                            std::size_t clip_index);
    void build_content(Item& root, Box b);
    void build_native_assets(Item& root, Box b);
    void navigate_content(std::filesystem::path path);
    void build_content_folders(Item& dock, Box view);
    void build_content_navigation(Item& dock, Box view, std::filesystem::path const& current_mount);
    void build_content_entries(Item& dock, Box bounds, Box view, bool grid, std::shared_ptr<ContentView const> snapshot);
    void bind_virtual_content_entries(Item& list, ui::IndexRange range, std::shared_ptr<ContentView const> model,
                                      std::shared_ptr<std::vector<std::size_t> const> selected);
    void open_content_entry(ContentEntry const& entry);
    void open_content_item_actions(ContentEntry const& entry, Box anchor);
    [[nodiscard]] std::vector<ui::MenuItem> content_file_actions(ContentEntry const& entry);
    void append_content_removal_actions(std::vector<ui::MenuItem>& actions, ContentEntry const& entry);
    void confirm_content_removal(ContentEntry const& entry, assets::AssetId replacement = {});
    void open_content_options(Box anchor, bool grid);
    void open_content_create(Box anchor);
    struct AssetDropTarget {
        std::string                                widget;
        std::wstring                               label;
        std::function<bool(assets::AssetKind)>     accepts;
        std::function<AssetEvent(assets::AssetId)> edit;
    };
    void build_asset_inspector(Item& root, Box b, DocumentTab const& tab);
    void build_asset_document(Item& root, Box b, DocumentTab const& tab);
    void build_reference_results(Item& root);
    void build_add_component(Item& parent, Box area, scene::EntityRecord const& selected_object);
    float build_mesh_slots(Item& parent, Box area, scene::EntityRecord const& selected_object);
    float build_terrain_properties(Item& list, float width, float y, assets::StaticMeshAsset const* mesh, assets::AssetId id,
                                   scene::EntityId entity, std::wstring name);
    void open_asset_document(assets::AssetId id);
    void open_asset_actions(assets::AssetRecord const& record, Box at);
    void ask_asset_text(std::wstring title, std::wstring initial, std::function<void(std::wstring)> apply);
    void open_asset_choices(std::string popup_id, std::string_view anchor, std::function<bool(assets::AssetRecord const&)> const& filter,
                            std::function<void(assets::AssetId)> const& choose, std::vector<MenuItem> extra = {});
    [[nodiscard]] ui::TextureId asset_thumbnail(assets::AssetId id) const;
    [[nodiscard]] AssetPreviewStatus asset_preview(assets::AssetId id) const;
    void paint_asset_preview(ui::DrawList& out, Box bounds, assets::AssetId asset, Icon icon, float icon_size) const;
    void build_log(Item& root, Box b);
    void build_diagnostics_workspace(Item& root, Box b);
    void refresh_outliner();
    void refresh_log();
    void copy_log();
    void commit_edit(bool discard);
    void flush_edit();

    platform::Window&                                             window;
    ui::TypographyProfile                                         typography_profile;
    std::shared_ptr<ui::UiStyle const>                            ui_style;
    std::uint64_t                                                 style_generation = 0;
    float                                                         style_system_scale = 1.F;
    ui::Tree                                                      tree;
    ui::Controls                                                  controls;
    ui::DrawList                                                  draws;
    std::unordered_map<std::string, std::wstring>                 tooltips;
    std::string                                                   hovered_tooltip;
    std::chrono::steady_clock::time_point                         hover_time;
    bool                                                          tooltip_visible = false;
    WorkspaceLayout                                               regions_;
    WorkspacePreferences                                          layout;
    WorkspaceCommandSink                                          command_sink;
    float                                                         width = 0, height = 0, dpi_scale = 1.F;
    bool                                                          rebuild = true, repaint = true, present_dirty = true;
    bool                                                          focus_viewport = false;
    std::optional<DockPanel>                                      detached_panel;
    std::bitset<5>                                                floating_panels;
    ui::PointerDrag                                               document_drag;
    std::shared_ptr<DiagnosticsView>                              diagnostics_view;
    std::optional<renderer::FrameAvailability>                    quality_preview;
    std::shared_ptr<renderer::CompletedRenderFrame const>         completed_frame;
    bool                                                          diagnostics_hud = true;
    bool                                                          diagnostics_gpu = true;
    std::uint64_t                                                 diagnostics_revision = 0;
    ui::DockTabDrag                                               docking_drag;
    ui::PointerDrag                                               hierarchy_drag;
    scene::EntityId                                               hierarchy_target = 0;
    GraphInputFocus                                               graph_input_focus = GraphInputFocus::None;
    bool                                                          pin_log = true;
    std::array<std::wstring, static_cast<unsigned>(Field::Count)> fields;
    DirectX::XMFLOAT3                                             position_fields{};
    void set_transform_fields(scene::EntityRecord const& value);
    std::optional<scene::EntityRecord>       object;
    int                                      selection = no_selection;
    TransformTool                            transform_tool = TransformTool::Select;
    bool                                     dirty = false, local = false, snap = false, gpu_timings = true;
    HistoryScope                             history_scope;
    scene::HistoryPreview                    undo, redo;
    DistanceUnit                             distance_unit = DistanceUnit::Meters;
    bool                                     assets_busy = false;
    std::wstring                             import_progress;
    std::function<void()>                    cancel_import;
    bool                                     project_open = false;
    std::map<Action, std::wstring>           history_help;
    assets::AssetId                          imported_asset{};
    std::wstring                             scene_name, project_name, status, timing, gpu_timing, sample_progress;
    std::vector<std::wstring>                fallback;
    std::optional<scene::NavigationSettings> navigation_settings;
    std::wstring                             navigation_status;
    bool                                     navigation_preview = false;
    bool                                     navigation_busy = false;
    void show_navigation_settings();
    void show_navigation_exclusions();
    std::wstring                                          pipeline_status;
    bool                                                  capture_pending = false;
    std::weak_ptr<SceneSimulation>                        simulation;
    std::weak_ptr<application::PlayRuntime>               play;
    std::shared_ptr<application::PlayFrame const>         play_frame;
    std::chrono::steady_clock::time_point                 live_readout{};
    float                                                 live_outliner_scroll = 0;
    bool                                                  pipeline_failed = false;
    bool                                                  pipeline_validation = false;
    platform::SystemLoad                                  system_load;
    renderer::FrameOptions                                frame;
    scene::EntityId                                       active_camera_entity = 0, active_environment_entity = 0;
    std::vector<std::pair<scene::EntityId, std::wstring>> scene_cameras;
    std::vector<DocumentTab>                              document_tabs;
    std::vector<scene::DocumentKey>                       recent_documents;
    float                                                 overview_scroll = 0.F;
    ViewId                                                active_view = 0;
    bool                                                  detached_document = false;
    SceneDocumentViewState                                empty_scene_view;
    std::shared_ptr<assets::AssetDatabase const>          asset_catalog;
    [[nodiscard]] assets::AssetDatabase const& native_assets() const;
    struct TextureMetadata {
        std::weak_ptr<assets::ImageAsset const> image_source;
        std::wstring                            image_dimensions;
        unsigned                                image_width = 0, image_height = 0;
    };
    std::unordered_map<assets::AssetId, TextureMetadata, assets::AssetIdHash> texture_metadata;
    std::unordered_map<assets::AssetId, ui::TextureId, assets::AssetIdHash>   asset_thumbnails;
    std::unordered_map<ui::TextureId, assets::AssetId>                        thumbnail_assets;
    LiveAssetPreview                                                          live_asset_preview;
    std::function<bool(ui::InputEvent const&)>                                asset_document_input;
    struct AssetPreviewDrag {
        ui::Point previous;
        bool      moved = false;
    };
    std::function<ui::InputReply(ui::InputEvent const&, ui::Rect)> viewport_input;

    std::optional<AssetPreviewDrag>                           asset_preview_drag;
    std::function<AssetPreviewStatus(assets::AssetId)>        preview_lookup;
    ui::TextureId                                             next_asset_thumbnail = 1ULL << 61;
    std::optional<std::vector<scene::ProjectReference>>       project_references;
    assets::AssetId                                           reference_asset{};
    float                                                     reference_results_y = 0.F;
    std::vector<OutlinerRow>                                  outliner;
    std::unordered_map<scene::EntityId, scene::EntityId>      entity_parents;
    std::unordered_map<scene::EntityId, SceneInstanceContext> scene_instance_context;
    std::wstring                                              source_edit_name;
    std::unordered_set<scene::EntityId>                       local_source_entities;
    scene::MaterialVariantOptions                             material_variants;
    std::shared_ptr<scene::ComponentValues const>             copied_values;
    std::weak_ptr<ContentView const>                          content_model;
    ContentBrowser                                            content;
    bool                                                      content_action_available = false;
    KeyBindings                                               keybindings;
    ui::PointerDrag                                           content_drag;
    std::filesystem::path                                     content_drop;

    std::vector<std::size_t>                visible_objects, visible_logs;
    ui::CollectionView                      outliner_model, reference_model, log_model;
    float                                   log_y = 0;
    std::wstring                            log_search, log_subsystem;
    std::vector<core::LogRecord>            logs;
    std::uint64_t                           log_sequence = 0;
    std::uint64_t                           log_clear_through = 0;
    std::uint64_t                           log_selected = 0;
    LogLevel                                severity = All;
    std::optional<assets::MaterialProperty> reset_property;
    std::string                             pending_focus;
    ui::PopupMenu                           popup_menu;
    bool                                    pending_viewport_focus = false;
    std::optional<Modal>                    modal;
    std::string                             modal_invoker;
    std::shared_ptr<PreferencesView>        preferences_view;
    std::size_t                             unsaved_actions = 0;
    ui::ResizeGesture                       splitter_gesture;

    struct DragCard {
        ui::Point       point;
        std::wstring    title, action;
        Box             destination{};
        assets::AssetId asset{};
        Color           color = accent;
        bool            floating = false;
        bool            native = false;
    };
    std::optional<DragCard>                                                                     drag_card;
    std::function<bool(std::optional<core::Point>, std::wstring_view, std::wstring_view, bool)> tab_drag_preview;
    std::function<bool(core::Point)>                                                            document_dock_target;
    std::function<bool(DockPanel, core::Point)>                                                 panel_dock_target;
    std::function<void(ContentEntry const&, ui::Point, AssetDragPhase)>                         asset_drag_router;
    std::function<void(std::optional<AssetEvent>)>                                              property_preview;
    std::function<std::optional<AssetDropIntent>(assets::AssetId, ui::Point, Box)>              viewport_asset_target;
    std::function<void(std::optional<AssetEvent>)>                                              asset_hover;
    std::vector<AssetDropTarget>                                                                asset_drop_targets;
    std::unordered_map<std::string, std::filesystem::path>                                      asset_drop_folders;
};

// Define these after State is complete so clang-cl can check optional::emplace constraints.
inline Workspace::State::Modal::Modal() = default;
} // namespace tajs::editor
