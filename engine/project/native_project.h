#pragma once

#include "engine/assets/native_asset_store.h"
#include "engine/platform/native_file_transaction.h"
#include "engine/project/native_document_write.h"
#include "engine/scene/document.h"
#include "engine/scene/render_settings.h"

#include <memory>
#include <span>

namespace tajs::scene {
struct ProjectContentLayout {
    std::vector<std::filesystem::path> content_roots{L"Content"};
};

struct NativeProjectDescriptor {
    assets::AssetId         id;
    std::string             name;
    assets::AssetId         startup_scene;
    ProjectRenderSettings   render_settings;
    ProjectContentLayout    layout;
    assets::SharedCollision mesh_import_collision = assets::SharedCollision::Bounds;
};

struct OpenedScene {
    SceneDocument         document;
    assets::AssetDatabase assets;
    RenderSettings        render_settings{};
};

bool is_native_project(std::filesystem::path const& path);
bool is_native_scene(std::filesystem::path const& path);
std::optional<std::filesystem::path> find_native_project(std::filesystem::path const& scene);

class NativeProject {
public:
    // Hosts that need only settings or a display name must not index project content.
    static NativeProjectDescriptor read_descriptor(std::filesystem::path const& descriptor_path);
    explicit NativeProject(std::filesystem::path const& descriptor_path, assets::AssetDatabase* initial_catalog = nullptr);

    static std::unique_ptr<NativeProject> create(std::filesystem::path const& destination, std::string name,
                                                 assets::AssetDatabase const& database, assets::AssetId startup,
                                                 ProjectContentLayout layout = {}, ProjectRenderSettings settings = {},
                                                 std::span<assets::NativeAssetWrite const> paths = {});

    [[nodiscard]] NativeProjectDescriptor const& descriptor() const { return descriptor_; }
    [[nodiscard]] std::filesystem::path const& path() const { return path_; }
    [[nodiscard]] std::vector<std::filesystem::path> content_mounts() const;
    [[nodiscard]] std::filesystem::path checked_content_path(std::filesystem::path const& path) const;
    [[nodiscard]] assets::NativeAssetStore const& asset_store() const { return assets_; }

    [[nodiscard]] bool has_folder(std::filesystem::path const& path) const;
    [[nodiscard]] std::vector<assets::NativeAssetEntry> scenes() const;
    [[nodiscard]] std::optional<std::filesystem::path> find_startup_scene() const;
    [[nodiscard]] std::filesystem::path startup_scene() const;
    [[nodiscard]] RenderSettings effective_render_settings() const;
    [[nodiscard]] project::NativeDocumentWrite settings_write(ProjectRenderSettings const&   settings,
                                                              std::optional<assets::AssetId> startup = {}) const;
    [[nodiscard]] assets::AssetRecord read_scene(std::filesystem::path const& path) const;
    [[nodiscard]] bool same_descriptor(NativeProject const& other) const { return descriptor_contents_ == other.descriptor_contents_; }
    [[nodiscard]] std::vector<assets::AssetId> changed_assets(NativeProject const& other) const;

    [[nodiscard]] std::vector<std::filesystem::path> const& folders() const { return assets_.folders_; }
    void edit_folder(std::filesystem::path const& folder, bool create);
    void repair_source_paths(std::filesystem::path const& source, std::filesystem::path const& destination);
    // A missing identity means the action expects a catalog-only folder.
    void relocate_content(std::filesystem::path const& source, std::filesystem::path const& destination,
                          std::optional<project::native_files::FileIdentity> expected);
    void write(std::span<assets::NativeAssetWrite const> assets, std::span<project::NativeDocumentWrite const> documents = {},
               std::span<assets::NativeAssetDelete const> deletions = {});
    void set_startup_scene(assets::AssetId id);
    void delete_scene(assets::NativeAssetDelete const& deletion, assets::AssetId replacement = {});

private:
    void relocate_paths(std::filesystem::path const& source, std::filesystem::path const& destination, bool repair,
                        std::optional<project::native_files::FileIdentity> expected);
    struct OpenDescriptor {
        std::filesystem::path                path;
        NativeProjectDescriptor              descriptor;
        std::string                          contents;
        std::optional<project::ObjectReader> reader{};
        project::CatalogSnapshot             snapshot{};
    };

    explicit NativeProject(OpenDescriptor opened, assets::AssetDatabase* initial_catalog = nullptr);
    static OpenDescriptor open_descriptor(std::filesystem::path const& path, bool metadata_only = false);
    [[nodiscard]] project::NativeDocumentWrite startup_write(assets::AssetId startup) const;
    void validate_scenes(std::span<assets::AssetRecord const> records, std::span<assets::NativeAssetDelete const> deletions) const;

    std::filesystem::path    path_;
    assets::NativeAssetStore assets_;
    NativeProjectDescriptor  descriptor_;
    std::string              descriptor_contents_;
};

void create_native_project(std::filesystem::path const& destination, std::string name, ProjectContentLayout layout = {});
void create_native_project(std::filesystem::path const& destination, std::string name, assets::AssetDatabase const& database,
                           assets::AssetId startup);
OpenedScene open_scene(std::filesystem::path const& source);
} // namespace tajs::scene
