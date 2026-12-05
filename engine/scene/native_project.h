#pragma once

#include "engine/assets/native_asset_store.h"
#include "engine/scene/native_level.h"

#include <map>

namespace tajs::scene {

struct NativeProjectDescriptor {
    assets::AssetId id;
    std::string name;
    assets::AssetId startup_level;
    RenderSettingsLayer render_defaults;
    std::map<std::string, RenderSettingsLayer, std::less<>> quality_profiles;
    std::string quality_profile;
};

struct NativeLevelEntry {
    NativeLevelMetadata metadata;
    std::filesystem::path path;
};

struct NativeLevelSnapshot {
    NativeLevel level;
    std::filesystem::path path;
    std::string contents;
};

bool is_native_project(const std::filesystem::path &path);
bool is_native_level(const std::filesystem::path &path);
std::optional<std::filesystem::path> find_native_project(const std::filesystem::path &level);

class NativeProject {
public:
    explicit NativeProject(const std::filesystem::path &descriptor_path);

    const NativeProjectDescriptor &descriptor() const { return descriptor_; }
    const std::filesystem::path &path() const { return path_; }
    std::filesystem::path levels_directory() const;
    const assets::NativeAssetStore &asset_store() const { return assets_; }
    assets::NativeAssetStore &asset_store() { return assets_; }

    std::vector<NativeLevelEntry> levels() const;
    std::filesystem::path startup_level() const;
    RenderSettings level_render_defaults() const;
    NativeLevelSnapshot read_level(const std::filesystem::path &path) const;
    assets::NativeDocumentWrite level_write(const std::filesystem::path &path, const NativeLevel &level,
                                            const NativeLevelSnapshot *expected = nullptr) const;
    void check_level_references(assets::AssetId asset) const;

private:
    std::filesystem::path path_;
    assets::NativeAssetStore assets_;
    NativeProjectDescriptor descriptor_;
};

void create_native_project(const std::filesystem::path &destination, std::string name);
void write_new_native_project(const std::filesystem::path &destination, const NativeProjectDescriptor &descriptor,
                              std::span<const assets::NativeAssetWrite> asset_writes,
                              std::vector<assets::NativeDocumentWrite> documents);
void migrate_legacy_project(const std::filesystem::path &source, const std::filesystem::path &destination);
void consolidate_native_project(const std::filesystem::path &source);
SceneDocument read_native_scene(const std::filesystem::path &path);

} // namespace tajs::scene
