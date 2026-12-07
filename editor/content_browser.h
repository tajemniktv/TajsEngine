#pragma once

#include "engine/assets/asset_database.h"
#include "engine/project/document_key.h"
#include "engine/project/native_project.h"

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace tajs::editor {
struct ContentAssetPath {
    assets::AssetId       id;
    std::filesystem::path path;
};

enum class ContentEntryKind { Folder, Asset, Level, File };
enum class ContentFilter { All, Meshes, Materials, Textures, Compositions, Levels };

using ContentSelection = std::variant<scene::DocumentKey, std::filesystem::path>;

struct ContentEntry {
    std::filesystem::path path;
    ContentEntryKind      kind;
    assets::AssetId       id{};
    std::wstring          name;
    std::wstring          subtitle;

    [[nodiscard]] ContentSelection selection() const;
};

class ContentBrowser {
public:
    void set_project(std::vector<std::filesystem::path> mounts, std::vector<ContentAssetPath> assets, assets::AssetId startup);
    void set_levels(std::span<scene::NativeLevelEntry const> levels);
    void remap(std::filesystem::path const& source, std::filesystem::path const& destination);
    void reset_selection();
    [[nodiscard]] bool navigate(std::filesystem::path path);
    void select(ContentSelection const& entry, std::span<ContentSelection const> order, bool control, bool shift);
    void set_filter(ContentFilter filter);
    void set_search(std::wstring search);
    void set_grid(bool grid);
    void set_thumbnail_width(float width);
    void reverse_sort();

    [[nodiscard]] std::span<scene::NativeLevelEntry const> levels() const { return levels_; }
    [[nodiscard]] std::span<std::filesystem::path const> mounts() const { return mounts_; }
    [[nodiscard]] std::filesystem::path const& folder() const { return folder_; }
    [[nodiscard]] std::filesystem::path const* mount_for(std::filesystem::path const& path) const;
    [[nodiscard]] assets::AssetId startup() const { return startup_; }
    [[nodiscard]] ContentFilter filter() const { return filter_; }
    [[nodiscard]] std::wstring const& search() const { return search_; }
    [[nodiscard]] bool grid(bool default_grid) const { return grid_.value_or(default_grid); }
    [[nodiscard]] float thumbnail_width() const { return thumbnail_width_; }
    [[nodiscard]] bool descending() const { return descending_; }
    [[nodiscard]] float& scroll() { return scroll_; }
    [[nodiscard]] bool selected(ContentSelection const& entry) const;
    [[nodiscard]] std::vector<ContentEntry> entries(assets::AssetDatabase const& database);

private:
    struct DiskEntry {
        std::filesystem::path path;
        bool                  directory;
        bool                  link;
    };

    void scan(bool recursive);
    [[nodiscard]] bool allows(assets::AssetKind kind) const;

    std::vector<std::filesystem::path>   mounts_;
    std::vector<ContentAssetPath>        asset_paths_;
    std::vector<scene::NativeLevelEntry> levels_;
    assets::AssetId                      startup_{};
    std::filesystem::path                folder_;
    std::filesystem::path                scanned_folder_;
    std::vector<DiskEntry>               disk_entries_;
    std::vector<ContentSelection>        selection_;
    bool                                 scanned_recursively_ = false;
    ContentFilter                        filter_ = ContentFilter::All;
    std::wstring                         search_;
    std::optional<bool>                  grid_;
    float                                thumbnail_width_ = 132.F;
    float                                scroll_ = 0.F;
    bool                                 descending_ = false;
};
} // namespace tajs::editor
