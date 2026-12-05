#pragma once

#include "editor/editor_commands.h"
#include "editor/render_preferences.h"
#include "engine/assets/asset_database.h"
#include "engine/scene/project_authoring.h"
#include "engine/platform/system_utilization.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/ui/tajs_ui.h"

#include <memory>
#include <functional>
#include <span>

namespace tajs::platform
    {
    class Window;
    }

namespace tajs::editor
    {
    constexpr int no_selection = -1;

    struct ProjectLevels
        {
        std::string                         name;
        std::filesystem::path               startup_scene;
        std::vector <std::filesystem::path> scenes;
        std::vector <std::filesystem::path> dirty_scenes;
        };

    enum class Field : unsigned
        {
        Name, X, Y, Z, Width, Height, Depth,
        LightRed, LightGreen, LightBlue, LightIntensity, LightRange,
        LightDirectionX, LightDirectionY, LightDirectionZ, SpotInner, SpotOuter,
        RotationX, RotationY, RotationZ, ScaleX, ScaleY, ScaleZ, Count
        };

    enum class RenderParameter : unsigned
        {
        EnvironmentStrength = 5, EnvironmentYaw, CameraNear = 9, CameraFar
        };

    struct Event
        {
        Action          action;
        int             index = 0;
        std::wstring    value{};
        scene::EntityId entity        = 0;
        std::uint64_t   scene_session = 0;
        };

    enum class AssetAction
        {
        Import, Create, Duplicate, Rename, Move, Delete, Reimport, Save, Place, AssignMaterial,
        SetMaterialParent, SetMaterialParameter, SetMaterialTexture, SetMeshSlotMaterial,
        SetTextureColorSpace, SetTextureCompression, SetTextureMipmaps, OpenLevel, SetEnvironment,
        AddComponent, RemoveComponent, MakeActive, UpdateComposition, SetEntityProperty, CreateSlotInstance, SetMeshCollision,
        FindReferences, Relink, SetMeshBuildSetting
        };

    struct AssetEvent
        {
        AssetAction                                 action;
        assets::AssetId                             asset{}, reference{};
        assets::AssetKind                           kind = assets::AssetKind::StaticMesh;
        std::string                                 property{};
        std::optional <std::wstring>                value{};
        unsigned                                    slot          = 0;
        scene::EntityId                             entity        = 0;
        std::uint64_t                               scene_session = 0;
        std::optional <assets::AssetTextureBinding> texture_binding{};
        assets::CompositionRole                     composition_role = assets::CompositionRole::Blueprint;
        bool                                        managed_source   = false;
        };


    class Workspace
        {
        public:
            struct Profile
                {
                std::uint64_t rebuilds   = 0, draws   = 0;
                double        rebuild_ms = 0, draw_ms = 0;
                };

            explicit Workspace(platform::Window & window);
            ~Workspace();
            Workspace(const Workspace &)             = delete;
            Workspace & operator=(const Workspace &) = delete;

            std::vector <Event>      take_events();
            std::vector <AssetEvent> take_asset_events();
            void                     set_scene_session(std::uint64_t session);
            void                     set_scene(const scene::LevelDocument & document, std::span <const std::uint8_t> hidden);
            void                     set_inspector(const scene::LevelDocument & document, int selection);
            void                     update_drag(const scene::SceneObject & object, bool dirty);
            void                     set_transform_options(bool local, bool snap);
            void                     set_view(
                    std::wstring                 scene_name,
                    std::wstring                 project_name,
                    bool                         dirty,
                    TransformTool                tool,
                    bool                         can_undo,
                    bool                         can_redo,
                    renderer::FrameOptions       frame,
                    const EditorPreferences &    preferences,
                    const scene::LevelDocument & document
                    );
            void set_status(std::wstring message);
            void set_render_settings(
                    const scene::LevelDocument &         document,
                    const scene::ProjectRenderSettings & project,
                    bool                                 project_open
                    );
            void set_system_load(platform::SystemLoad load);
            void set_timings(const renderer::PassTimings & timings, const renderer::FramePlan & plan, unsigned path_samples, float fps);

            enum class Panel { Inspector, SceneSettings, AssetInspector };

            void show_panel(Panel page);
            void show_project_scenes(const ProjectLevels & project, const std::filesystem::path & active_scene, bool from_tabs);
            void set_project_scene_tabs(const ProjectLevels & project, const std::filesystem::path & active_scene);
            void hide_project_scene_tab(const std::filesystem::path & scene);
            void show_asset_browser(bool visible);
            void toggle_asset_browser();
            void toggle_output_log();
            void toggle_diagnostics();
            void show_add_menu();
            void show_layout_menu();
            void show_view_picker();
            void toggle_viewport_focus();
            void search_outliner();
            void restore_layout(WorkspacePreferences preferences);
            const WorkspacePreferences & layout_preferences() const;
            void set_project_levels(std::span <const scene::NativeLevelEntry> levels);
            assets::AssetId reference_target() const;
            void set_project_references(assets::AssetId target, std::optional <std::vector <scene::ProjectReference>> references);
            void set_native_assets(const assets::AssetDatabase & database, assets::AssetId selected = {}, bool reset_selection = false);
            ui::TextureId native_asset_thumbnail(assets::AssetId asset) const;
            void set_assets_busy(bool busy);
            void show_open_menu();
            void show_prompt(
                    std::wstring                   title,
                    std::wstring                   message,
                    std::function <void(unsigned)> respond,
                    std::wstring                   accept    = L"Save",
                    std::wstring                   alternate = L"Discard"
                    );
            void show_preferences(EditorPreferences value, std::function <void(EditorPreferences)> apply);
            void show_engine_preferences();
            void show_project_settings(
                    scene::ProjectRenderSettings                       value,
                    std::function <void(scene::ProjectRenderSettings)> apply
                    );
            void show_color_picker(DirectX::XMFLOAT3 value, std::function <void(DirectX::XMFLOAT3)> apply);
            void show_parent_menu(const scene::LevelDocument & document, int selection);


            static constexpr ui::TextureId viewport_texture = 1;
            void                           resize(float width_dip, float height_dip);
            ui::Rect                       viewport_rect();
            bool                           viewport_interactive(ui::Point point);
            bool                           caption_interactive(ui::Point point) const;
            bool                           caption_maximize(ui::Point point) const;
            std::optional <ui::Rect>       text_caret() const;
            const ui::DrawList &           draw_list();
            Profile                        profile() const;
            bool                           consume_present_dirty();
            bool                           input(const ui::InputEvent & event);
            bool                           input_captured() const;
            void                           cancel_input();
            ui::Tree &                     semantic_tree();
            void                           poll();

        private:
            struct State;
            std::unique_ptr <State> state_;
        };
    } // namespace tajs::editor
