#pragma once

#include "engine/assets/native_asset_store.h"
#include "engine/scene/native_level.h"

namespace tajs::scene
    {
    inline constexpr auto native_levels_path = L"Content/Levels";

    struct ProjectContentLayout
        {
        std::vector <std::filesystem::path> content_roots{L"Content"};
        std::filesystem::path               levels_root;
        };

    struct NativeProjectDescriptor
        {
        assets::AssetId       id;
        std::string           name;
        assets::AssetId       startup_level;
        ProjectRenderSettings render_settings;
        ProjectContentLayout  layout;
        };

    struct NativeLevelEntry
        {
        NativeLevelMetadata   metadata;
        std::filesystem::path path;
        };

    struct NativeLevelSnapshot
        {
        NativeLevel           level;
        std::filesystem::path path;
        std::string           contents;
        };

    struct OpenedLevel
        {
        LevelDocument         document;
        assets::AssetDatabase assets;
        };

    bool                                  is_native_project(const std::filesystem::path & path);
    bool                                  is_native_level(const std::filesystem::path & path);
    std::optional <std::filesystem::path> find_native_project(const std::filesystem::path & level);

    class NativeProject
        {
        public:
            explicit NativeProject(const std::filesystem::path & descriptor_path);

            const NativeProjectDescriptor &  descriptor() const { return descriptor_; }
            const std::filesystem::path &    path() const { return path_; }
            std::filesystem::path            levels_directory() const;
            const assets::NativeAssetStore & asset_store() const { return assets_; }
            assets::NativeAssetStore &       asset_store() { return assets_; }

            std::vector <NativeLevelEntry> levels() const;
            std::filesystem::path          startup_level() const;
            RenderSettings                 level_render_defaults() const;
            assets::NativeDocumentWrite    settings_write(const ProjectRenderSettings & settings) const;
            void                           accept_settings_write(ProjectRenderSettings settings, std::string contents);
            NativeLevelSnapshot            read_level(const std::filesystem::path & path) const;
            assets::NativeDocumentWrite    level_write(
                    const std::filesystem::path & path,
                    const NativeLevel &           level,
                    const NativeLevelSnapshot *   expected = nullptr
                    ) const;
            void check_level_references(assets::AssetId asset, const std::filesystem::path & ignored_level = {}) const;

        private:
            struct OpenDescriptor
                {
                std::filesystem::path   path;
                NativeProjectDescriptor descriptor;
                std::string             contents;
                };

            explicit              NativeProject(OpenDescriptor opened);
            static OpenDescriptor open_descriptor(const std::filesystem::path & path);

            std::filesystem::path    path_;
            assets::NativeAssetStore assets_;
            NativeProjectDescriptor  descriptor_;
            std::string              descriptor_contents_;
        };

    void create_native_project(
            const std::filesystem::path & destination,
            std::string                   name,
            ProjectContentLayout          layout = {}
            );
    void create_native_project(
            const std::filesystem::path & destination,
            std::string                   name,
            NativeLevel                   level,
            const assets::AssetDatabase & assets
            );
    OpenedLevel open_level(const std::filesystem::path & path);
    } // namespace tajs::scene
