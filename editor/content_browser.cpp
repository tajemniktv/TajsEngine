#include "editor/content_browser.h"
#include "engine/assets/engine_content.h"
#include "engine/core/diagnostics/diagnostics.h"

#include "editor/scene_tools.h"
#include "engine/platform/native_file_transaction.h"

#include <algorithm>
#include <cwctype>
#include <unordered_set>
#include <utility>
#include <windows.h>

namespace tajs::editor {
namespace fs = std::filesystem;
namespace {
// Enumeration already supplies attributes. Re-querying each file for both
// the sidebar and grid adds two filesystem round trips per manifest.
template <typename Visit> void visit_children(fs::path const& folder, Visit const& visit) {
    WIN32_FIND_DATAW data{};
    auto const       close = [](HANDLE handle) { FindClose(handle); };
    auto const       first =
        FindFirstFileExW((folder / L"*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (first == INVALID_HANDLE_VALUE) {
        return;
    }
    std::unique_ptr<void, decltype(close)> const search(first, close);
    do {
        std::wstring_view const name(data.cFileName);
        if (name != L"." && name != L"..") {
            visit(name, (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0,
                  (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0);
        }
    } while (FindNextFileW(search.get(), &data));
}

bool inside_folder(fs::path const& path, fs::path const& folder) {
    auto const relative = path.lexically_relative(folder);
    return !relative.empty() && !relative.has_root_path() && *relative.begin() != L"..";
}

struct ContentSelectionHash {
    std::size_t operator()(ContentSelection const& selection) const {
        if (auto const* key = std::get_if<scene::DocumentKey>(&selection)) {
            return assets::AssetIdHash{}(key->id) ^ static_cast<std::size_t>(key->kind);
        }
        return fs::hash_value(std::get<fs::path>(selection));
    }
};

using ContentPaths = std::unordered_set<fs::path>;

template <typename Append> void append_catalog_assets(auto records, bool include_scenes, Append const& append) {
    for (auto const& record : records) {
        if (include_scenes || record.kind() != assets::AssetKind::Scene) {
            append(record, record.folder);
        }
    }
}

template <typename Include>
void append_scenes(std::span<assets::NativeAssetEntry const> levels, assets::AssetId startup, ContentFilter filter,
                   ContentPaths& native_paths, std::vector<ContentEntry>& result, Include const& include) {
    bool const show_levels = filter == ContentFilter::All || filter == ContentFilter::Scenes;
    for (auto const& level : levels) {
        native_paths.insert(level.path);
        if (!include(level.path, level.metadata.revision == 0) || !show_levels) {
            continue;
        }

        result.push_back({.path = level.path,
                          .kind = ContentEntryKind::Scene,
                          .id = level.metadata.id,
                          .name = wide(level.metadata.name),
                          .subtitle = level.metadata.id == startup ? L"Startup Scene" : L"Scene"});
    }
}

}

ContentSelection ContentEntry::selection() const {
    if (id) {
        auto const document = kind == ContentEntryKind::Scene ? scene::DocumentKind::Scene : scene::DocumentKind::Asset;
        return scene::DocumentKey{document, id};
    }
    return path;
}

void ContentBrowser::set_project(std::vector<fs::path> mounts, std::vector<ContentAssetPath> assets, assets::AssetId startup) {
    bool const changed = mounts_ != mounts;
    mounts_ = std::move(mounts);
    if (changed || (!mounts_.empty() && !mount_for(folder_))) {
        back_.clear();
        forward_.clear();
        expanded_.clear();
        folder_scroll_ = 0.F;
        enter_folder(mounts_.empty() ? fs::path{} : mounts_.front());
    }
    asset_paths_ = std::move(assets);
    startup_ = startup;
    draft_folders_.clear();
    for (auto const& asset : asset_paths_) {
        if (!asset.draft_path)
            continue;
        if (auto const* mount = mount_for(asset.path)) {
            auto path = asset.path.parent_path();
            while (path != *mount && draft_folders_.insert(path).second)
                path = path.parent_path();
        }
    }
    if (auto const* mount = mount_for(folder_)) {
        auto parent = folder_;
        while (parent != *mount && !available(parent))
            parent = parent.parent_path();
        if (folder_ != parent) {
            if (engine_)
                folder_ = std::move(parent);
            else
                enter_folder(std::move(parent));
        }
    }
    selection_.reconcile([this](ContentSelection const& entry) {
        if (auto const* doc = std::get_if<scene::DocumentKey>(&entry)) {
            return assets::engine_asset(doc->id) || doc->kind != scene::DocumentKind::Asset || mounts_.empty() ||
                   std::ranges::contains(asset_paths_, doc->id, &ContentAssetPath::id);
        }
        std::error_code error;
        return fs::exists(std::get<fs::path>(entry), error) || static_cast<bool>(error);
    });
    invalidate_view();
    directories_.clear();
}

void ContentBrowser::set_scenes(std::span<assets::NativeAssetEntry const> levels) {
    invalidate_view();
    scenes_.assign(levels.begin(), levels.end());
    selection_.reconcile([this](ContentSelection const& entry) {
        auto const* doc = std::get_if<scene::DocumentKey>(&entry);
        return !doc || doc->kind != scene::DocumentKind::Scene ||
               std::ranges::any_of(scenes_, [&](auto const& level) { return level.metadata.id == doc->id; });
    });
}

void ContentBrowser::remap(fs::path const& source, fs::path const& destination) {
    auto const remap_path = [&](fs::path& path) {
        if (auto next = project::native_files::path_after_folder_move(path, source, destination)) {
            path = std::move(*next);
        }
    };
    remap_path(folder_);
    for (auto& path : back_) {
        remap_path(path);
    }
    for (auto& path : forward_) {
        remap_path(path);
    }
    auto previous_expanded = std::exchange(expanded_, {});
    for (auto path : previous_expanded) {
        remap_path(path);
        expanded_.insert(std::move(path));
    }
    invalidate_view();
    directories_.clear();
    selection_.remap([&](ContentSelection& entry) {
        if (auto* path = std::get_if<fs::path>(&entry)) {
            remap_path(*path);
        }
    });
}

void ContentBrowser::show_engine_content(bool show) {
    if (engine_ == show) {
        return;
    }
    reset_selection();
    engine_ = show;
    search_.clear();
    filter_ = ContentFilter::All;
}

void ContentBrowser::reset_selection() {
    selection_.clear();
    invalidate_view();
    collection_ = {};
    scroll_ = 0.F;
}

fs::path const* ContentBrowser::mount_for(fs::path const& path) const {
    auto const mount = std::ranges::find_if(mounts_, [&](fs::path const& candidate) { return inside_folder(path, candidate); });
    return mount == mounts_.end() ? nullptr : &*mount;
}

bool ContentBrowser::available(fs::path const& path) const {
    std::error_code error;
    return draft_folders_.contains(path) || std::ranges::contains(mounts_, path) || fs::is_directory(path, error);
}

bool ContentBrowser::navigate(fs::path path) {
    if (!mount_for(path) || !available(path)) {
        return false;
    }
    if (path != folder_) {
        back_.push_back(folder_);
        forward_.clear();
    }
    enter_folder(std::move(path));
    return true;
}

bool ContentBrowser::navigate_history(bool forward) {
    auto& source = forward ? forward_ : back_;
    auto& destination = forward ? back_ : forward_;
    while (!source.empty()) {
        auto path = std::move(source.back());
        source.pop_back();
        if (path != folder_ && mount_for(path) && available(path)) {
            destination.push_back(folder_);
            enter_folder(std::move(path));
            return true;
        }
    }
    return false;
}

void ContentBrowser::enter_folder(fs::path path) {
    show_engine_content(false);
    folder_ = std::move(path);
    if (auto const* mount = mount_for(folder_)) {
        auto const relative = folder_.lexically_relative(*mount);
        auto       parent = *mount;
        for (auto const& part : relative) {
            if (part != L".") {
                expanded_.insert(parent);
                parent /= part;
            }
        }
        expanded_.insert(*mount);
    }
    reset_selection();
}

void ContentBrowser::set_expanded(fs::path const& path, bool expanded) {
    if (expanded) {
        expanded_.insert(path);
    } else {
        expanded_.erase(path);
    }
}

std::span<fs::path const> ContentBrowser::child_folders(fs::path const& path) { return directory(path).folders; }

ContentBrowser::Directory const& ContentBrowser::directory(fs::path const& path) {
    auto [children, inserted] = directories_.try_emplace(path);
    auto& result = children->second;
    if (inserted) {
        visit_children(path, [&](std::wstring_view name, bool directory, bool link) {
            if (directory && !link) {
                result.folders.push_back(path / name);
            } else {
                result.files.push_back({path / name, link});
            }
        });
        for (auto const& draft : draft_folders_) {
            if (draft.parent_path() == path && !std::ranges::contains(result.folders, draft))
                result.folders.push_back(draft);
        }
        std::ranges::sort(result.folders, [](fs::path const& a, fs::path const& b) {
            auto const first = a.filename();
            auto const second = b.filename();
            return CompareStringOrdinal(first.c_str(), -1, second.c_str(), -1, TRUE) == CSTR_LESS_THAN;
        });
    }
    return result;
}

void ContentBrowser::select(ContentSelection const& entry, std::span<ContentSelection const> order, bool control, bool shift) {
    select(entry, order, shift ? ui::SelectionChange::Extend : control ? ui::SelectionChange::Toggle : ui::SelectionChange::Replace);
}

void ContentBrowser::select(ContentSelection const& entry, std::span<ContentSelection const> order, ui::SelectionChange operation) {
    selected_indices_.reset();
    selection_.change(entry, order, operation);
}

std::shared_ptr<std::vector<std::size_t> const> ContentBrowser::selected_indices() {
    if (!selected_indices_) {
        auto indices = std::make_shared<std::vector<std::size_t>>();
        if (view_ && !selection_.items().empty()) {
            auto const selected = selected_entries(view_->order);
            for (std::size_t i = 0; i < selected.size(); ++i) {
                if (selected[i]) {
                    indices->push_back(i);
                }
            }
        }
        selected_indices_ = std::move(indices);
    }
    return selected_indices_;
}

bool ContentBrowser::selected(ContentSelection const& entry) const { return selection_.contains(entry); }

std::vector<bool> ContentBrowser::selected_entries(std::span<ContentSelection const> order) const {
    auto const                                                       picked = selection_.items();
    std::unordered_set<ContentSelection, ContentSelectionHash> const keys(picked.begin(), picked.end());
    std::vector<bool>                                                selected;
    selected.reserve(order.size());
    for (auto const& entry : order) {
        selected.push_back(keys.contains(entry));
    }
    return selected;
}

void ContentBrowser::set_filter(ContentFilter filter) {
    if (filter_ != filter) {
        filter_ = filter;
        invalidate_view();
        collection_ = {};
        scroll_ = 0.F;
    }
}

void ContentBrowser::set_search(std::wstring search) {
    if (search_ != search) {
        search_ = std::move(search);
        invalidate_view();
        collection_ = {};
        scroll_ = 0.F;
    }
}
void ContentBrowser::set_grid(bool grid) { grid_ = grid; }
void ContentBrowser::set_thumbnail_width(float width) { thumbnail_width_ = width; }
void ContentBrowser::reverse_sort() {
    invalidate_view();
    descending_ = !descending_;
}

bool ContentBrowser::allows(assets::AssetKind kind) const {
    using enum assets::AssetKind;
    switch (filter_) {
        case ContentFilter::All:
            return true;
        case ContentFilter::Meshes:
            return kind == StaticMesh;
        case ContentFilter::Materials:
            return kind == Material || kind == MaterialInstance;
        case ContentFilter::Textures:
            return kind == Texture2D || kind == EnvironmentTexture;
        case ContentFilter::Scenes:
            return false;
        case ContentFilter::Terrain:
            return kind == Terrain;
    }
    return false;
}

std::shared_ptr<ContentView const> ContentBrowser::view(assets::AssetDatabase const& database) {
    if (!view_) {
        auto next = std::make_shared<ContentView>();
        next->entries = entries(database);
        next->order.reserve(next->entries.size());
        for (auto const& entry : next->entries) {
            next->order.push_back(entry.selection());
        }
        selected_indices_.reset();
        view_ = std::move(next);
    }
    return view_;
}

std::vector<ContentEntry> ContentBrowser::entries(assets::AssetDatabase const& database) {
    TAJS_PROFILE_SCOPE_CATEGORY("Content catalog", diagnostics::Category::Editor);
    bool const                    mounted = !engine_ && !folder_.empty();
    bool const                    recursive = !search_.empty();
    std::vector<ContentEntry>     result;
    ContentPaths                  native_paths, folders, files;
    std::vector<DiskEntry const*> disk;
    if (mounted) {
        TAJS_PROFILE_SCOPE_CATEGORY("Content discovery", diagnostics::Category::Editor);
        std::vector<fs::path> pending{folder_};
        while (!pending.empty()) {
            auto const& children = directory(pending.back());
            pending.pop_back();
            for (auto const& child : children.folders) {
                folders.insert(child);
                if (recursive)
                    pending.push_back(child);
            }
            for (auto const& file : children.files) {
                disk.push_back(&file);
                if (!file.link)
                    files.insert(file.path);
            }
        }
    }
    auto const include = [&](fs::path const& path, bool draft) {
        if (!mounted)
            return true;
        if (!draft)
            return files.contains(path);
        return path.parent_path() == folder_ || (recursive && inside_folder(path, folder_));
    };
    auto const add_asset = [&](assets::AssetRecord const& record, fs::path const& path) {
        if (allows(record.kind())) {
            result.push_back({.path = path,
                              .kind = ContentEntryKind::Asset,
                              .id = record.id,
                              .name = wide(record.name),
                              .subtitle = wide(assets::asset_kind_name(record.kind()))});
        }
    };
    if (engine_) {
        append_catalog_assets(assets::engine_content(), true, add_asset);
    } else if (mounted) {
        for (auto const& entry : asset_paths_) {
            if (!include(entry.path, entry.draft_path))
                continue;
            native_paths.insert(entry.path);
            if (entry.missing_dependency) {
                if (filter_ == ContentFilter::All)
                    result.push_back({.path = entry.path,
                                      .kind = ContentEntryKind::Unavailable,
                                      .name = entry.path.filename().wstring(),
                                      .subtitle = L"Missing dependency: " + wide(assets::asset_id_string(entry.missing_dependency))});
            } else if (auto const* record = database.find(entry.id); record && record->kind() != assets::AssetKind::Scene) {
                add_asset(*record, entry.path);
            }
        }
    } else {
        append_catalog_assets(database.records(), false, add_asset);
    }
    if (!engine_) {
        append_scenes(scenes_, startup_, filter_, native_paths, result, include);
    }
    if (filter_ == ContentFilter::All) {
        for (auto const* file : disk) {
            if (!native_paths.contains(file->path))
                result.push_back({.path = file->path,
                                  .kind = ContentEntryKind::File,
                                  .name = file->path.filename().wstring(),
                                  .subtitle = file->link ? L"Link" : file->path.extension().wstring()});
        }
    }
    for (auto const& path : folders) {
        result.push_back({.path = path, .kind = ContentEntryKind::Folder, .name = path.filename().wstring(), .subtitle = L"Folder"});
    }
    if (recursive) {
        auto const matches = [this](std::wstring_view value) {
            return !std::ranges::search(value, search_, [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); }).empty();
        };
        std::erase_if(result, [&](auto const& entry) {
            auto const path = mounted ? entry.path.lexically_relative(folder_) : entry.path;
            return !matches(entry.name) && !matches(path.generic_wstring()) && !matches(entry.subtitle);
        });
    }
    std::ranges::sort(result, [&](auto const& a, auto const& b) {
        if ((a.kind == ContentEntryKind::Folder) != (b.kind == ContentEntryKind::Folder)) {
            return a.kind == ContentEntryKind::Folder;
        }
        if (!mounted && a.path != b.path) {
            return a.path < b.path;
        }
        auto const order = CompareStringOrdinal(a.name.c_str(), -1, b.name.c_str(), -1, TRUE);
        return order == CSTR_EQUAL || order == 0 ? a.path < b.path : order == (descending_ ? CSTR_GREATER_THAN : CSTR_LESS_THAN);
    });
    return result;
}
} // namespace tajs::editor
