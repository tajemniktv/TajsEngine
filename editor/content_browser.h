#pragma once

#include "engine/assets/asset_database.h"
#include "engine/project/document_key.h"
#include "engine/project/native_project.h"
#include "engine/ui/controls/collection.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace tajs::editor {
// Every path claims its disk file. A missing id suppresses the old file of
// a moved/deleted draft, or marks a diagnostic when missing_dependency is set.
struct ContentAssetPath {
    assets::AssetId       id;
    std::filesystem::path path;
    bool                  draft_path = false;
    assets::AssetId       missing_dependency{};
};

enum class ContentEntryKind { Folder, Asset, Scene, File, Unavailable };
enum class ContentFilter { All, Meshes, Materials, Textures, Scenes, Terrain };

using ContentSelection = std::variant<scene::DocumentKey, std::filesystem::path>;

struct ContentEntry {
    std::filesystem::path path;
    ContentEntryKind      kind;
    assets::AssetId       id{};
    std::wstring          name;
    std::wstring          subtitle;

    [[nodiscard]] ContentSelection selection() const;
};

struct ContentView {
    std::vector<ContentEntry>     entries;
    std::vector<ContentSelection> order;
};

class ContentBrowser {
public:
    void invalidate_view() {
        view_.reset();
        selected_indices_.reset();
    }
    [[nodiscard]] std::shared_ptr<std::vector<std::size_t> const> selected_indices();
    [[nodiscard]] std::shared_ptr<ContentView const> view(assets::AssetDatabase const& database);
    void set_project(std::vector<std::filesystem::path> mounts, std::vector<ContentAssetPath> assets, assets::AssetId startup);
    void set_scenes(std::span<assets::NativeAssetEntry const> levels);
    void remap(std::filesystem::path const& source, std::filesystem::path const& destination);
    void reset_selection();
    void show_engine_content(bool show);
    [[nodiscard]] bool browsing_engine() const { return engine_; }
    [[nodiscard]] bool navigate(std::filesystem::path path);
    [[nodiscard]] bool navigate_history(bool forward);
    void set_expanded(std::filesystem::path const& path, bool expanded);
    void select(ContentSelection const& entry, std::span<ContentSelection const> order, bool control, bool shift);
    void select(ContentSelection const& entry, std::span<ContentSelection const> order, ui::SelectionChange operation);
    void set_filter(ContentFilter filter);
    void set_search(std::wstring search);
    void set_grid(bool grid);
    void set_thumbnail_width(float width);
    void reverse_sort();

    [[nodiscard]] std::span<assets::NativeAssetEntry const> scenes() const { return scenes_; }
    [[nodiscard]] std::span<std::filesystem::path const> mounts() const { return mounts_; }
    [[nodiscard]] std::filesystem::path const& folder() const { return folder_; }
    [[nodiscard]] std::filesystem::path const* mount_for(std::filesystem::path const& path) const;
    [[nodiscard]] assets::AssetId startup() const { return startup_; }
    [[nodiscard]] ContentFilter filter() const { return filter_; }
    [[nodiscard]] std::wstring const& search() const { return search_; }
    [[nodiscard]] bool grid(bool default_grid) const { return grid_.value_or(default_grid); }
    [[nodiscard]] float thumbnail_width() const { return thumbnail_width_; }
    [[nodiscard]] bool descending() const { return descending_; }
    [[nodiscard]] bool expanded(std::filesystem::path const& path) const { return expanded_.contains(path); }
    [[nodiscard]] std::span<std::filesystem::path const> child_folders(std::filesystem::path const& path);
    [[nodiscard]] float& folder_scroll() { return folder_scroll_; }
    [[nodiscard]] float& scroll() { return scroll_; }
    [[nodiscard]] bool selected(ContentSelection const& entry) const;
    [[nodiscard]] std::vector<bool> selected_entries(std::span<ContentSelection const> order) const;
    [[nodiscard]] ui::CollectionView& collection() { return collection_; }
    [[nodiscard]] std::optional<ContentSelection> single_selection() const {
        return selection_.items().size() == 1U ? std::optional{selection_.items().front()} : std::nullopt;
    }
    [[nodiscard]] std::vector<ContentEntry> entries(assets::AssetDatabase const& database);

private:
    std::shared_ptr<ContentView const>              view_;
    std::shared_ptr<std::vector<std::size_t> const> selected_indices_;
    struct DiskEntry {
        std::filesystem::path path;
        bool                  link;
    };

    struct Directory {
        std::vector<std::filesystem::path> folders;
        std::vector<DiskEntry>             files;
    };
    struct Listing {
        std::unordered_set<std::filesystem::path> files;
        std::vector<ContentEntry>                 entries;
        void add_files(std::span<DiskEntry const> children, ContentFilter filter);
        void append_unclaimed_files();
    };
    void index_draft_folders();
    void reconcile_folder();
    void discover(Listing& listing);
    void append_scenes(Listing& listing) const;
    void append_mounted_assets(Listing& listing, assets::AssetDatabase const& database) const;
    bool claim(Listing& listing, std::filesystem::path const& path, bool draft) const;
    Directory const& directory(std::filesystem::path const& path);
    bool available(std::filesystem::path const& path) const;
    void enter_folder(std::filesystem::path path);
    [[nodiscard]] bool allows(assets::AssetKind kind) const;

    std::vector<std::filesystem::path>                   mounts_;
    std::vector<ContentAssetPath>                        asset_paths_;
    std::vector<assets::NativeAssetEntry>                scenes_;
    assets::AssetId                                      startup_{};
    std::filesystem::path                                folder_;
    std::vector<std::filesystem::path>                   back_, forward_;
    std::unordered_set<std::filesystem::path>            expanded_;
    std::unordered_set<std::filesystem::path>            draft_folders_;
    std::unordered_map<std::filesystem::path, Directory> directories_;
    float                                                folder_scroll_ = 0.F;
    ui::Selection<ContentSelection>                      selection_;
    ui::CollectionView                                   collection_;
    ContentFilter                                        filter_ = ContentFilter::All;
    std::wstring                                         search_;
    std::optional<bool>                                  grid_;
    float                                                thumbnail_width_ = 132.F;
    float                                                scroll_ = 0.F;
    bool                                                 engine_ = false;
    bool                                                 descending_ = false;
};
} // namespace tajs::editor
