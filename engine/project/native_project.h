#pragma once

#include "engine/assets/native_asset_store.h"
#include "engine/project/native_document_write.h"
#include "engine/scene/native_level.h"
#include "engine/scene/render_settings.h"

#include <memory>
#include <span>
#include <utility>

namespace tajs::scene {
inline constexpr auto native_levels_path = L"Content/Levels";

struct ProjectContentLayout {
    std::vector<std::filesystem::path> content_roots{L"Content"};
    std::filesystem::path              levels_root;
};

struct NativeProjectDescriptor {
    assets::AssetId       id;
    std::string           name;
    assets::AssetId       startup_level;
    ProjectRenderSettings render_settings;
    ProjectContentLayout  layout;
    bool                  scene_format = false;
};

struct NativeLevelEntry {
    NativeLevelMetadata   metadata;
    std::filesystem::path path;
};

struct NativeLevelSnapshot {
    NativeLevel           level;
    std::filesystem::path path;
    std::string           contents;
};

struct OpenedLevel {
    LevelDocument         document;
    assets::AssetDatabase assets;
    RenderSettings        render_settings{};
};

struct SceneUpgrade {
    std::filesystem::path source;
    std::filesystem::path destination;
};

bool is_native_project(std::filesystem::path const& path);
bool is_native_level(std::filesystem::path const& path);
bool is_native_scene(std::filesystem::path const& path);
std::optional<std::filesystem::path> find_native_project(std::filesystem::path const& level);

class NativeProject {
public:
    explicit NativeProject(std::filesystem::path const& descriptor_path);

    [[nodiscard]] NativeProjectDescriptor const& descriptor() const { return descriptor_; }
    [[nodiscard]] std::filesystem::path const& path() const { return path_; }
    [[nodiscard]] std::filesystem::path levels_directory() const;
    [[nodiscard]] std::vector<std::filesystem::path> content_mounts() const;
    [[nodiscard]] std::filesystem::path checked_content_path(std::filesystem::path const& path) const;
    [[nodiscard]] std::filesystem::path checked_level_path(std::filesystem::path const& path) const;
    [[nodiscard]] assets::NativeAssetStore const& asset_store() const { return assets_; }

    [[nodiscard]] std::vector<NativeLevelEntry> levels() const;
    [[nodiscard]] std::optional<std::filesystem::path> find_startup_level() const;
    [[nodiscard]] std::filesystem::path startup_level() const;
    [[nodiscard]] RenderSettings effective_render_settings() const;
    [[nodiscard]] project::NativeDocumentWrite settings_write(ProjectRenderSettings const& settings) const;
    [[nodiscard]] NativeLevelSnapshot read_level(std::filesystem::path const& source) const;
    [[nodiscard]] bool same_descriptor(NativeProject const& other) const { return descriptor_contents_ == other.descriptor_contents_; }
    [[nodiscard]] std::vector<assets::AssetId> changed_assets(NativeProject const& other) const;
    void relocate_content_folder(std::filesystem::path const& source, std::filesystem::path const& destination,
                                 std::span<NativeLevelSnapshot const* const> opened_levels = {});
    project::NativeDocumentWrite level_write(std::filesystem::path const& path, NativeLevel const& level,
                                             NativeLevelSnapshot const* expected = nullptr) const;
    void write(std::span<assets::NativeAssetWrite const> assets, std::span<project::NativeDocumentWrite const> documents = {},
               std::span<assets::NativeAssetDelete const> deletions = {});
    void set_startup_level(assets::AssetId id);
    void delete_level(NativeLevelSnapshot const& source, assets::AssetId replacement = {});
    std::vector<SceneUpgrade> upgrade_scenes(bool publish);

private:
    friend class ProjectAuthoringSession;
    friend void create_native_project(std::filesystem::path const& destination, std::string name, ProjectContentLayout layout);
    friend void create_native_scene_project(std::filesystem::path const& destination, std::string name);
    friend void create_native_project(std::filesystem::path const& destination, std::string name, NativeLevel level,
                                      assets::AssetDatabase const& database);

    friend OpenedLevel open_level(std::filesystem::path const& source);

    struct DocumentBatch;
    struct OpenDescriptor {
        std::filesystem::path   path;
        NativeProjectDescriptor descriptor;
        std::string             contents;
    };

    explicit NativeProject(OpenDescriptor opened);
    static OpenDescriptor open_descriptor(std::filesystem::path const& path);
    static std::pair<std::unique_ptr<NativeProject>, NativeLevelSnapshot> create(std::filesystem::path const& destination, std::string name,
                                                                                 NativeLevel level, assets::AssetDatabase const& database,
                                                                                 ProjectContentLayout layout, bool scene_format = false);
    [[nodiscard]] std::vector<NativeLevelEntry> levels_locked() const;
    [[nodiscard]] std::vector<NativeLevelEntry> legacy_levels_locked() const;
    [[nodiscard]] DocumentBatch stage_documents(std::span<project::NativeDocumentWrite const> writes) const;
    void validate_documents(DocumentBatch const& batch, std::span<assets::NativeAssetDelete const> deletions,
                            assets::NativeAssetStore::StagedAssets const& staged, assets::AssetId startup, bool require_startup) const;

    std::filesystem::path    path_;
    assets::NativeAssetStore assets_;
    NativeProjectDescriptor  descriptor_;
    std::string              descriptor_contents_;
};

void create_native_project(std::filesystem::path const& destination, std::string name, ProjectContentLayout layout = {});
void create_native_scene_project(std::filesystem::path const& destination, std::string name);
void create_native_project(std::filesystem::path const& destination, std::string name, NativeLevel level,
                           assets::AssetDatabase const& database);
OpenedLevel open_level(std::filesystem::path const& source);
} // namespace tajs::scene
