#pragma once

#include "engine/assets/derived_data_preferences.h"

#include "editor/workspace.h"
#include "editor/workspace_layout.h"
#include "engine/core/log.h"
#include "engine/platform/window.h"
#include "engine/ui/text_edit.h"

#include <array>
#include <functional>
#include <string_view>
#include <unordered_map>

namespace tajs::editor
    {
    struct Workspace::State
        {
        using Box   = ui::Rect;
        using Item  = ui::Widget;
        using Color = ui::Color;

        enum class Icon : wchar_t
            {
            None   = 0, Sun           = 0xe706, ChevronDown = 0xe70d, Plus         = 0xe710, More      = 0xe712, Settings = 0xe713,
            Link   = 0xe71b, Filter   = 0xe71c, Search      = 0xe721, Camera       = 0xe722, Reset     = 0xe72c, Check    = 0xe73e,
            Delete = 0xe74d, Save     = 0xe74e, Spot        = 0xe754, ChevronRight = 0xe76c, Globe     = 0xe774,
            Redo   = 0xe7a6, Undo     = 0xe7a7, Box         = 0xe7b8, Move         = 0xe7c2, Select    = 0xe7c9, FolderOpen = 0xe838,
            Eye    = 0xe890, Log      = 0xe8a5, Grid        = 0xe8a9, Folder       = 0xe8b7, Image     = 0xe8b9, Close      = 0xe8bb,
            Group  = 0xe902, Minimize = 0xe921, Maximize    = 0xe922, Restore      = 0xe923, Focus     = 0xe92d,
            Layout = 0xe952, Frame    = 0xe9a6, Diagnostics = 0xe9d9, Light        = 0xea80, Hierarchy = 0xf168,
            List   = 0xe8fd, EyeOff   = 0xed1a, Mesh        = 0xe914, Material     = 0xe790
            };

        struct MenuItem
            {
            std::string            id;
            std::wstring           label;
            std::function <void()> choose;
            bool                   enabled = true;
            std::wstring_view      keywords{};
            std::wstring_view      tooltip{};
            unsigned               shortcut = 0;
            };

        struct Edit : ui::TextEdit
            {
            Edit(std::string name, std::wstring value, std::function <void(std::wstring)> apply)
                : ui::TextEdit(value),
                  id(std::move(name)),
                  original(std::move(value)),
                  commit(std::move(apply)) {}

            std::string                        id;
            std::wstring                       original;
            std::function <void(std::wstring)> commit;
            };

        struct SliderEdit
            {
            std::string id;
            float       pending = 0;
            };

        struct CachePreferencesForm
            {
            CachePreferencesForm();
            assets::DerivedDataPreferences draft;
            std::wstring                   budget;
            std::wstring                   status;
            std::uint64_t                  used_bytes = 0;
            };

        struct ProjectSettingsForm
            {
            scene::ProjectRenderSettings                       draft;
            std::function <void(scene::ProjectRenderSettings)> apply;
            std::string                                        layer{};
            std::wstring                                       profile_name{};
            float                                              scroll_y = 0;
            unsigned                                           group    = 0;
            };

        struct Modal
            {
            Modal();
            std::wstring                            title;
            std::wstring                            message;
            std::wstring                            error;
            std::function <void(unsigned)>          respond;
            std::function <void(EditorPreferences)> apply;
            std::function <void(DirectX::XMFLOAT3)> apply_color;
            std::function <void(std::wstring)>      apply_text;
            std::wstring                            entry;
            std::wstring                            confirm_button;
            std::wstring                            accept_button    = L"Save";
            std::wstring                            alternate_button = L"Discard";
            EditorPreferences                       draft;
            std::optional <CachePreferencesForm>    cache_preferences;
            std::optional <ProjectSettingsForm>     project_settings;
            DirectX::XMFLOAT3                       color{};
            };

        struct OutlinerRow
            {
            scene::EntityId entity = 0;
            int             object = no_selection;
            unsigned        depth  = 0;
            std::wstring    name;
            Icon            glyph  = Icon::Group;
            bool            hidden = false;
            };

        enum class OutlinerFilter { All, Visible, Hidden };

        enum class AssetFilter { All, Meshes, Materials, Textures, Compositions, Levels };

        enum class Category { Lighting, Indirect, Display, Geometry, Reference, Camera };

        enum class Splitter { LeftDock, RightDock, Drawer };

        enum LogLevel { All, Debug, Info, Warning, Error };

        explicit State(platform::Window & window) : window(window) {}
        Profile  profile;

        static Color rgb(unsigned hex)
            {
            return {((hex >> 16) & 255) / 255.0f, ((hex >> 8) & 255) / 255.0f, (hex & 255) / 255.0f, 1};
            }

        inline static const Color canvas = rgb(0x191a29), header = rgb(0x202132), panel    = rgb(0x242637),
                                  field  = rgb(0x2e3044), border = rgb(0x3c3e55), selected = rgb(0x4a3c65), text    = rgb(0xe2e7fa),
                                  muted  = rgb(0xaeb7d5), accent = rgb(0xca9ee6), live     = rgb(0xa6d189), warning = rgb(0xef9f76);

        static Box box(RECT r)
            {
            return {
                    static_cast <float>(r . left),
                    static_cast <float>(r . top),
                    static_cast <float>(r . right - r . left),
                    static_cast <float>(r . bottom - r . top)
                    };
            }

        static bool inside(Box b, ui::Point p)
            {
            return p . x >= b . x && p . y >= b . y && p . x < b . x + b . width && p . y < b . y + b . height;
            }

        static std::wstring number(float value);
        static bool         matches(std::wstring_view value, std::wstring_view query);
        static Item         node(std::string id, ui::Role role, Box b, std::wstring label = {});
        static void         surface(ui::DrawList & out, Box b, Color color, bool outline = false);
        static void         draw_icon(ui::DrawList & out, Box b, Icon icon, Color color = text, float size = 16);
        void                style_button(
                Item & item,
                Icon   icon,
                bool   active    = false,
                bool   icon_only = false,
                bool   quiet     = false,
                bool   dropdown  = false
                );
        static void        caption(ui::DrawList & out, Box b, std::wstring_view value, Color color = text, bool heading = false);
        static std::string key(std::string_view group, std::size_t id);
        Item &             region(Item & parent, std::string id, ui::Role role, Box b, std::wstring label = {}, Color fill = panel);
        Item &             label(Item & parent, std::string id, Box b, std::wstring value, Color color = text, bool heading = false);
        Item &             button(
                Item &                 parent,
                std::string            id,
                Box                    b,
                std::wstring           label,
                std::function <void()> activate,
                bool                   enabled = true,
                bool                   active  = false,
                ui::Role               role    = ui::Role::Button,
                std::wstring           value   = {}
                );
        Item & command(Item & parent, Box b, std::wstring label, Action action, bool enabled = true, bool active = false);
        Item & edit_field(
                Item &                             parent,
                std::string                        id,
                Box                                b,
                std::wstring                       label,
                std::wstring                       value,
                std::function <void(std::wstring)> commit,
                bool                               enabled = true,
                bool                               live    = false
                );
        void slider(
                Item &                      parent,
                std::string                 id,
                Box                         b,
                std::wstring                label,
                float                       value,
                std::function <void(float)> commit,
                bool                        enabled
                );
        Item & scroll(Item & parent, std::string id, Box b, std::wstring title, float & offset, float content_height);
        void   scrollbar(Item & parent, std::string id, Box b, float & offset, float content_height);
        void   splitter(Item & parent, Box b, Splitter kind);

        void send(Event event, bool scene = false);
        void send_asset(AssetEvent event);
        void update_title();
        void request(bool layout = true);
        void arrange_workspace();
        void apply_layout(WorkspacePreferences value, bool persist = true);
        void open_menu(std::string id, Box anchor, std::vector <MenuItem> entries, bool searchable = false);
        void close_menu();
        void build_menu(Item & root);
        void build_modal(Item & root);
        void build_cache_preferences(Item & dialog, float width);
        void build_project_settings(Item & dialog, float width, float height);
        void render_setting_row(
                Item &                                             list,
                std::string                                        id,
                float                                              y,
                float                                              width,
                std::size_t                                        index,
                const scene::EffectiveRenderSettings &             settings,
                bool                                               overridden,
                std::function <void(std::optional <std::wstring>)> commit
                );
        void         finish_modal(unsigned choice);
        void         build_header(Item & root);
        void         build_viewport(Item & root);
        void         build_chrome(Item & root);
        void         build_outliner(Item & root, Box b);
        void         build_details(Item & root, Box b);
        void         build_settings(Item & root, Box b);
        void         build_content(Item & root, Box b);
        void         build_native_assets(Item & root, Box b);
        void         build_asset_inspector(Item & root, Box b);
        static float entity_components_height(const scene::SceneObject & object);
        void         build_entity_components(Item & parent, Box area, const scene::SceneObject & selected_object);
        void         build_mesh_slots(Item & parent, Box area, const scene::SceneObject & selected_object);
        void         inspect_asset(assets::AssetId id);
        void         open_asset_actions(const assets::AssetRecord & record, Box at);
        void         ask_asset_text(std::wstring title, std::wstring initial, std::function <void(std::wstring)> apply);
        void         open_asset_choices(
                std::string                                       menu,
                std::string_view                                  anchor,
                std::function <bool(const assets::AssetRecord &)> filter,
                std::function <void(assets::AssetId)>             choose,
                std::vector <MenuItem>                            extra = {}
                );
        ui::TextureId asset_thumbnail(assets::AssetId id) const;
        void          build_log(Item & root, Box b);
        void          build_diagnostics(Item & root, Box b);
        void          refresh_outliner();
        void          refresh_log();
        void          copy_log();
        bool          write_clipboard(std::wstring_view text) const;
        std::wstring  read_clipboard() const;
        void          commit_edit(bool discard);
        bool          menu_matches(const MenuItem & item) const;

        platform::Window & window;
        ui::Tree tree;
        ui::DrawList draws;
        std::unordered_map <std::string, std::wstring> tooltips;
        std::string hovered_tooltip;
        std::chrono::steady_clock::time_point hover_time;
        bool tooltip_visible = false;
        WorkspaceLayout regions_;
        WorkspacePreferences layout;
        std::vector <Event> events;
        std::vector <AssetEvent> asset_events;
        float width = 0, height = 0;
        bool rebuild = true, repaint = true, present_dirty = true;
        bool focus_viewport = false, diagnostics_visible = false;
        bool pin_log = true;
        bool expand_objects = true;
        OutlinerFilter outliner_filter = OutlinerFilter::All;
        AssetFilter native_asset_filter = AssetFilter::All;
        bool show_asset_references = false;
        std::array <bool, 3> asset_material_sections{true, false, true};
        std::optional <bool> asset_grid;
        Panel page = Panel::Inspector;
        Category category = Category::Lighting;
        std::array <bool, 6> sections{true, false, true, true, false, true};
        std::array <std::wstring, static_cast <unsigned>(Field::Count)> fields;
        void set_transform_fields(const scene::SceneObject & object);
        std::optional <scene::SceneObject> object;
        int selection = no_selection;
        std::uint64_t session = 0;
        TransformTool transform_tool = TransformTool::Select;
        bool dirty = false, can_undo = false, can_redo = false, local = false, snap = false, gpu_timings = true;
        bool meters = false, assets_busy = false;
        bool project_open = false;
        scene::EffectiveRenderSettings authored_render;
        std::wstring scene_name, project_name, status, timing, gpu_timing, sample_progress, fallback;
        platform::SystemLoad system_load;
        renderer::FrameOptions frame;
        renderer::PassTimings timings;
        std::wstring provider;
        scene::Environment environment;
        scene::Camera authored_camera;
        scene::EntityId active_camera_entity = 0, active_environment_entity = 0, active_sun_entity = 0;
        std::vector <std::filesystem::path> project_scenes;
        std::vector <std::filesystem::path> dirty_scenes;
        std::filesystem::path active_scene;
        std::vector <std::filesystem::path> closed_scene_tabs;
        assets::AssetDatabase native_assets;
        assets::AssetId active_asset{};
        std::weak_ptr <const assets::ImageAsset> image_metadata_source;
        std::wstring image_dimensions;
        unsigned image_width = 0, image_height = 0;
        std::unordered_map <assets::AssetId, ui::TextureId, assets::AssetIdHash> asset_thumbnails;
        ui::TextureId next_asset_thumbnail = 1ull << 61;
        std::optional <std::vector <scene::ProjectReference>> project_references;
        std::vector <OutlinerRow> outliner;
        std::vector <scene::NativeLevelEntry> project_levels;
        std::vector <std::size_t> visible_objects, visible_logs;
        float outliner_y = 0, details_y = 0, assets_y = 0, asset_details_y = 0, log_y = 0, menu_y = 0;
        std::wstring outliner_search, asset_search, log_search, menu_search, log_subsystem;
        std::vector <core::LogRecord> logs;
        std::uint64_t log_sequence = 0;
        std::uint64_t log_clear_through = 0;
        std::uint64_t log_selected = 0;
        LogLevel severity = All;
        std::optional <Edit> edit;
        std::optional <SliderEdit> slide;
        std::optional <scene::MaterialProperty> reset_property;
        std::string menu_id;
        std::string pending_focus;
        Box menu_anchor{};
        bool search_menu = false;
        std::vector <MenuItem> menu;
        std::optional <Modal> modal;
        std::optional <ui::Point> splitter_start;
        WorkspacePreferences before_split;
        };

    // Define these after State is complete so clang-cl can check optional::emplace constraints.
    inline Workspace::State::CachePreferencesForm::CachePreferencesForm() = default;
    inline Workspace::State::Modal::Modal()                               = default;
    } // namespace tajs::editor
