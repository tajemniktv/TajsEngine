#pragma once

#include "engine/assets/native_asset_store.h"
#include "engine/scene/native_level.h"

#include <span>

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

bool is_native_project(std::filesystem::path const& path);
bool is_native_level(std::filesystem::path const& path);
std::optional<std::filesystem::path> find_native_project(std::filesystem::path const& level);

class NativeProject {
public:
    explicit NativeProject(std::filesystem::path const& descriptor_path);

    [[nodiscard]] NativeProjectDescriptor const& descriptor() const { return descriptor_; }
    [[nodiscard]] std::filesystem::path const& path() const { return path_; }
    [[nodiscard]] std::filesystem::path levels_directory() const;
    [[nodiscard]] std::filesystem::path checked_content_path(std::filesystem::path const& path) const;
    [[nodiscard]] std::filesystem::path checked_level_path(std::filesystem::path const& path) const;
    [[nodiscard]] assets::NativeAssetStore const& asset_store() const { return assets_; }
    [[nodiscard]] assets::NativeAssetStore& asset_store() { return assets_; }

    [[nodiscard]] std::vector<NativeLevelEntry> levels() const;
    [[nodiscard]] std::filesystem::path startup_level() const;
    [[nodiscard]] RenderSettings effective_render_settings() const;
    [[nodiscard]] assets::NativeDocumentWrite settings_write(ProjectRenderSettings const& settings) const;
    // Installs the prepared snapshot after the project transaction has committed.
    void accept_settings_write(ProjectRenderSettings&& settings, std::string&& contents) noexcept;
    [[nodiscard]] assets::NativeDocumentWrite startup_level_write(assets::AssetId replacement) const;
    void accept_startup_level_write(assets::AssetId replacement, std::string&& contents) noexcept;
    [[nodiscard]] NativeLevelSnapshot read_level(std::filesystem::path const& source) const;
    void relocate_content_folder(std::filesystem::path const& source, std::filesystem::path const& destination,
                                 std::span<NativeLevelSnapshot const* const> opened_levels = {});
    assets::NativeDocumentWrite level_write(std::filesystem::path const& path, NativeLevel const& level,
                                            NativeLevelSnapshot const* expected = nullptr) const;
    void check_level_references(assets::AssetId asset, std::filesystem::path const& ignored_level = {}) const;

private:
    struct OpenDescriptor {
        std::filesystem::path   path;
        NativeProjectDescriptor descriptor;
        std::string             contents;
    };

    explicit NativeProject(OpenDescriptor opened);
    static OpenDescriptor open_descriptor(std::filesystem::path const& path);
    [[nodiscard]] std::vector<std::filesystem::path> level_roots() const;

    std::filesystem::path    path_;
    assets::NativeAssetStore assets_;
    NativeProjectDescriptor  descriptor_;
    std::string              descriptor_contents_;
};

void create_native_project(std::filesystem::path const& destination, std::string name, ProjectContentLayout layout = {});
void create_native_project(std::filesystem::path const& destination, std::string name, NativeLevel level,
                           assets::AssetDatabase const& database);
OpenedLevel open_level(std::filesystem::path const& source);
} // namespace tajs::scene
