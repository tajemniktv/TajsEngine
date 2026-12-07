#include "editor/workspace_internal.h"

#include "engine/platform/native_file_transaction.h"
#include "editor/scene_tools.h"

#include <algorithm>
#include <filesystem>
#include <unordered_set>

namespace tajs::editor {
using namespace ui;
namespace {
namespace fs = std::filesystem;

enum class EntryKind { Folder, Asset, Level, File };

struct ContentEntry {
    fs::path        path;
    EntryKind       kind;
    assets::AssetId id{};
    std::wstring    name;
    std::wstring    subtitle;
};

bool inside_folder(fs::path const& file, fs::path const& folder) {
    auto const relative = file.lexically_relative(folder);
    return !relative.empty() && !relative.has_root_path() && *relative.begin() != L"..";
}

std::string item_id(ContentEntry const& entry) {
    if (entry.id) {
        return (entry.kind == EntryKind::Level ? "content.level." : "content.asset.") + assets::asset_id_string(entry.id);
    }
    return "content.path." + utf8(entry.path.generic_wstring());
}
} // namespace

void Workspace::set_project_content(std::vector<fs::path> mounts, std::vector<ContentAssetPath> paths, assets::AssetId startup) {
    auto& state = *state_;
    if (state.content_mounts != mounts || (!mounts.empty() && std::ranges::none_of(mounts, [&](fs::path const& mount) {
            return inside_folder(state.content_folder, mount);
        }))) {
        state.content_folder = mounts.empty() ? fs::path{} : mounts.front();
        state.content_selection.clear();
        state.assets_y = 0.0F;
    }
    state.content_mounts = std::move(mounts);
    state.content_paths = std::move(paths);
    state.startup_level = startup;
    state.content_scanned_folder.clear();
    state.request();
}

void Workspace::remap_content_paths(fs::path const& source, fs::path const& destination) {
    auto const remap = [&](fs::path& path) {
        if (auto next = project::native_files::path_after_folder_move(path, source, destination)) {
            path = std::move(*next);
        }
    };
    remap(state_->content_folder);
    std::ranges::for_each(state_->content_selection, remap);
}

bool Workspace::State::try_asset_drop(assets::AssetId id, Point point) {
    auto const* asset = native_assets.find(id);
    if (!asset) {
        return false;
    }
    auto const nodes = tree.semantics();
    for (auto const& target : asset_drop_targets) {
        auto const node = std::ranges::find(nodes, target.widget, &SemanticNode::id);
        if (node != nodes.end() && node->enabled && node->bounds.contains(point) && target.accepts(asset->kind())) {
            target.assign(id);
            return true;
        }
    }
    return false;
}

void Workspace::State::build_content_entries(Item& dock, Box bounds, Box view, bool grid) {
    auto const folder = content_folder;
    auto const current_mount = std::ranges::find_if(content_mounts, [&](fs::path const& mount) { return inside_folder(folder, mount); });
    if (current_mount == content_mounts.end()) {
        return;
    }
    auto const navigate = [this](fs::path path) {
        content_folder = std::move(path);
        content_selection.clear();
        assets_y = 0.0F;
        request();
    };
    constexpr float tools_height = 30.0F;
    auto const      breadcrumb = "content.breadcrumb";
    auto const      tool = [&](std::string id, float x, float width, std::wstring title, Icon icon, std::function<void()> activate) {
        auto& widget =
            button(dock, std::move(id), {.x = x, .y = view.y, .width = width, .height = 25.0F}, std::move(title), std::move(activate));
        style_button(widget, icon, false, width <= 28.0F, true, width > 28.0F);
    };
    tool(
        breadcrumb, view.x, std::max(30.0F, view.width - 116.0F),
        (current_mount->filename() / (folder == *current_mount ? fs::path{} : folder.lexically_relative(*current_mount))).generic_wstring(),
        Icon::FolderOpen, [this, navigate, folder] {
            std::vector<MenuItem> entries;
            for (auto const& mount : content_mounts) {
                entries.push_back({.id = "content.mount." + utf8(mount.generic_wstring()),
                                   .label = mount.filename().wstring(),
                                   .choose = [navigate, mount] { navigate(mount); }});
                if (!inside_folder(folder, mount)) {
                    continue;
                }
                entries.push_back({.id = "content.refresh", .label = L"Refresh content", .choose = [this] {
                                       send_asset({.action = AssetAction::BrowseRefresh});
                                   }});
                auto prefix = mount;
                for (auto const& part : folder.lexically_relative(mount)) {
                    if (part == L".") {
                        continue;
                    }
                    prefix /= part;
                    entries.push_back({.id = "content.crumb." + utf8(prefix.generic_wstring()),
                                       .label = (mount.filename() / prefix.lexically_relative(mount)).generic_wstring(),
                                       .choose = [navigate, prefix] { navigate(prefix); }});
                }
            }
            if (auto const* anchor = tree.find("content.breadcrumb")) {
                open_menu("menu.content.folders", anchor->bounds, std::move(entries));
            }
        });
    tool("content.up", view.right() - 111.0F, 25.0F, L"Parent folder", Icon::ChevronRight, [folder, mount = *current_mount, navigate] {
        if (folder != mount) {
            navigate(folder.parent_path());
        }
    });
    tool("content.new_folder", view.right() - 83.0F, 25.0F, L"New folder", Icon::Folder, [this, folder] {
        ask_asset_text(L"New folder", L"New Folder", [this, folder](std::wstring value) {
            send_asset({.action = AssetAction::BrowseCreateFolder, .value = std::move(value), .path = folder});
        });
    });
    tool("content.sort", view.right() - 55.0F, 25.0F, content_sort_descending ? L"Sort names ascending" : L"Sort names descending",
         Icon::List, [this] {
             content_sort_descending = !content_sort_descending;
             assets_y = 0.0F;
             request();
         });
    tool("content.zoom", view.right() - 27.0F, 25.0F, L"Thumbnail size", Icon::Image, [this] {
        if (auto const* anchor = tree.find("content.zoom")) {
            std::vector<MenuItem> options;
            for (auto const [width, name] : {std::pair{104.0F, L"Small"}, {132.0F, L"Medium"}, {172.0F, L"Large"}}) {
                options.push_back({.id = "content.zoom." + std::to_string(static_cast<int>(width)), .label = name, .choose = [this, width] {
                                       thumbnail_width = width;
                                       assets_y = 0.0F;
                                       request();
                                   }});
            }
            open_menu("menu.content.zoom", anchor->bounds, std::move(options));
        }
    });
    view.y += tools_height;
    view.height = std::max(0.0F, view.height - tools_height);

    auto const asset_fits = [&](assets::AssetKind kind) {
        using enum assets::AssetKind;
        switch (native_asset_filter) {
            case AssetFilter::All:
                return true;
            case AssetFilter::Meshes:
                return kind == StaticMesh;
            case AssetFilter::Materials:
                return kind == Material || kind == MaterialInstance;
            case AssetFilter::Textures:
                return kind == Texture2D || kind == EnvironmentTexture;
            case AssetFilter::Compositions:
                return kind == Composition;
            case AssetFilter::Levels:
                return false;
        }
        return false;
    };
    bool const                   search = !asset_search.empty();
    std::vector<ContentEntry>    entries;
    std::unordered_set<fs::path> typed_paths;
    std::unordered_set<fs::path> folders;
    auto const                   include = [&](fs::path const& path) {
        if (!inside_folder(path, folder) || path == folder) {
            return false;
        }
        if (!search && path.parent_path() != folder) {
            auto const relative = path.lexically_relative(folder);
            folders.insert(folder / *relative.begin());
            return false;
        }
        return true;
    };
    for (auto const& entry : content_paths) {
        typed_paths.insert(entry.path);
        if (auto const* record = native_assets.find(entry.id); record && include(entry.path) && asset_fits(record->kind())) {
            entries.push_back({.path = entry.path,
                               .kind = EntryKind::Asset,
                               .id = entry.id,
                               .name = wide(record->name),
                               .subtitle = wide(assets::asset_kind_name(record->kind()))});
        }
    }
    for (auto const& level : project_levels) {
        typed_paths.insert(level.path);
        if (include(level.path) && (native_asset_filter == AssetFilter::All || native_asset_filter == AssetFilter::Levels)) {
            entries.push_back({.path = level.path,
                               .kind = EntryKind::Level,
                               .id = level.metadata.id,
                               .name = wide(level.metadata.name),
                               .subtitle = level.metadata.id == startup_level ? L"Startup Level" : L"Level"});
        }
    }
    if (content_scanned_folder != folder || content_scanned_recursively != search) {
        content_scanned_folder = folder;
        content_scanned_recursively = search;
        content_disk_entries.clear();
        auto const add_disk = [&](fs::directory_entry const& item) {
            auto const flags = GetFileAttributesW(item.path().c_str());
            if (flags != INVALID_FILE_ATTRIBUTES) {
                content_disk_entries.emplace_back(item.path(), flags);
            }
            return flags;
        };
        std::error_code error;
        if (search) {
            for (fs::recursive_directory_iterator file(folder, fs::directory_options::skip_permission_denied, error), end;
                 !error && file != end; file.increment(error)) {
                auto const attributes = add_disk(*file);
                if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0UL) {
                    file.disable_recursion_pending();
                }
            }
        } else {
            for (fs::directory_iterator file(folder, fs::directory_options::skip_permission_denied, error), end; !error && file != end;
                 file.increment(error)) {
                add_disk(*file);
            }
        }
    }
    for (auto const& [path, attributes] : content_disk_entries) {
        if (typed_paths.contains(path)) {
            continue;
        }
        if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0UL && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0UL) {
            folders.insert(path);
        } else if (native_asset_filter == AssetFilter::All) {
            entries.push_back({.path = path,
                               .kind = EntryKind::File,
                               .name = path.filename().wstring(),
                               .subtitle = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0UL ? L"Link" : path.extension().wstring()});
        }
    }
    for (auto const& path : folders) {
        entries.push_back({.path = path, .kind = EntryKind::Folder, .name = path.filename().wstring(), .subtitle = L"Folder"});
    }
    std::erase_if(entries, [&](auto const& entry) {
        return search && !matches(entry.name, asset_search) &&
               !matches(entry.path.lexically_relative(folder).generic_wstring(), asset_search) && !matches(entry.subtitle, asset_search);
    });
    std::ranges::sort(entries, [&](auto const& a, auto const& b) {
        if ((a.kind == EntryKind::Folder) != (b.kind == EntryKind::Folder)) {
            return a.kind == EntryKind::Folder;
        }
        auto const order = CompareStringOrdinal(a.name.c_str(), -1, b.name.c_str(), -1, TRUE);
        if (order == CSTR_EQUAL || order == 0) {
            return a.path < b.path;
        }
        return order == (content_sort_descending ? CSTR_GREATER_THAN : CSTR_LESS_THAN);
    });

    auto const  columns = grid ? std::max(1U, static_cast<unsigned>(view.width / thumbnail_width)) : 1U;
    float const row = grid ? thumbnail_width * .72F : 28.0F;
    auto const  rows = (entries.size() + columns - 1ULL) / columns;
    float const height = static_cast<float>(rows) * row;
    auto&       list = scroll(dock, "content.entries", view, L"Project content", assets_y, height);
    list.role = grid ? Role::Grid : Role::Tree;
    if (entries.empty()) {
        label(list, "content.empty", {.x = 4.0F, .y = 3.0F, .width = view.width - 8.0F, .height = 24.0F},
              search ? L"No matching entries" : L"Folder is empty", muted);
    }

    std::vector<fs::path>                         ordered;
    std::vector<std::pair<fs::path, std::string>> destinations;
    for (auto const& entry : entries) {
        ordered.push_back(entry.path);
        if (entry.kind == EntryKind::Folder) {
            destinations.emplace_back(entry.path, item_id(entry));
        }
    }
    auto const path_order = std::make_shared<std::vector<fs::path> const>(std::move(ordered));
    auto const target_ids = std::make_shared<decltype(destinations) const>(std::move(destinations));
    auto const folder_target = [this, target_ids](Point point) {
        for (auto const& [path, id] : *target_ids) {
            if (auto const* widget = tree.find(id); widget && widget->bounds.contains(point)) {
                return path;
            }
        }
        return fs::path{};
    };
    auto const range = visible_items(rows, row, assets_y, view.height);
    auto const cell = view.width / static_cast<float>(columns);
    for (auto index = range.begin * columns; index < std::min(entries.size(), range.end * columns); ++index) {
        auto const& entry = entries[index];
        auto const  open = [this, entry, navigate] {
            if (entry.kind == EntryKind::Folder) {
                navigate(entry.path);
            } else if (entry.kind == EntryKind::Level) {
                open_document(scene::DocumentKind::Level, entry.id);
            } else if (entry.kind == EntryKind::Asset) {
                open_document(scene::DocumentKind::Asset, entry.id);
            } else {
                send_asset({.action = AssetAction::BrowseOpen, .path = entry.path});
            }
        };
        auto select = [this, entry, path_order](bool control, bool shift) {
            if (shift && !content_selection.empty()) {
                auto first = std::ranges::find(*path_order, content_selection.front());
                auto last = std::ranges::find(*path_order, entry.path);
                if (first != path_order->end() && last != path_order->end()) {
                    auto const [a, b] = std::minmax(first, last);
                    content_selection.assign(a, b + 1);
                }
            } else if (control) {
                if (std::erase(content_selection, entry.path) == 0ULL) {
                    content_selection.push_back(entry.path);
                }
            } else {
                content_selection = {entry.path};
            }
            if (entry.kind == EntryKind::Asset) {
                inspect_asset(entry.id);
            }
            request();
        };
        auto const selected_path = std::ranges::contains(content_selection, entry.path);
        auto&      tile = button(list, item_id(entry),
                                 {.x = static_cast<float>(index % columns) * cell,
                                  .y = static_cast<float>(index / columns) * row - assets_y,
                                  .width = cell - 4.0F,
                                  .height = row - 4.0F},
                                 entry.name, open, true, selected_path, grid ? Role::GridItem : Role::TreeItem, entry.subtitle);
        tooltips[tile.id] = entry.path.filename().wstring();
        tile.on_input = [this, entry, open, select](Item& item, InputEvent const& event) {
            if (event.type == InputType::PointerDown && event.button == PointerButton::Right) {
                select(false, false);
                if (entry.kind == EntryKind::Asset) {
                    if (auto const* record = native_assets.find(entry.id)) {
                        open_asset_actions(*record, item.bounds);
                    }
                    return InputReply::Handled;
                }
                bool const level = entry.kind == EntryKind::Level;
                auto const prompt = [this, entry](std::wstring title, std::wstring initial, AssetAction action, std::string property = {}) {
                    ask_asset_text(std::move(title), std::move(initial), [this, entry, action, property](std::wstring value) {
                        send_asset(
                            {.action = action, .asset = entry.id, .property = property, .value = std::move(value), .path = entry.path});
                    });
                };
                std::vector<MenuItem> actions{
                    {.id = "browser.open", .label = L"Open", .choose = open},
                    {.id = "browser.rename",
                     .label = L"Rename…",
                     .choose =
                         [prompt, entry, level] {
                             prompt(L"Rename", level ? entry.path.stem().wstring() : entry.path.filename().wstring(),
                                    level ? AssetAction::RelocateLevel : AssetAction::BrowseRename);
                         }},
                    {.id = "browser.move",
                     .label = L"Move to folder…",
                     .choose =
                         [prompt, entry, level] {
                             prompt(L"Move to folder", entry.path.parent_path().wstring(),
                                    level ? AssetAction::RelocateLevel : AssetAction::BrowseMove, "folder");
                         }},
                    {.id = "browser.duplicate", .label = L"Duplicate…", .choose = [prompt, entry, level] {
                         prompt(L"Duplicate", entry.path.stem().wstring() + L" Copy" + (level ? L"" : entry.path.extension().wstring()),
                                level ? AssetAction::DuplicateLevel : AssetAction::BrowseDuplicate);
                     }}};
                auto const confirm = [this, entry, level](assets::AssetId replacement = {}) {
                    auto& prompt = modal.emplace();
                    prompt.title = L"Delete project content";
                    prompt.message = L"Delete \u201C" + entry.name + L"\u201D from the project?";
                    prompt.confirm_button = L"Delete";
                    prompt.respond = [this, entry, level, replacement](unsigned choice) {
                        if (choice == 0U) {
                            send_asset({.action = level ? AssetAction::DeleteLevel : AssetAction::BrowseDelete,
                                        .asset = entry.id,
                                        .reference = replacement,
                                        .path = entry.path});
                        }
                    };
                    request();
                };
                if (level && entry.id == startup_level) {
                    for (auto const& other : project_levels) {
                        if (other.metadata.id != entry.id && other.metadata.revision != 0ULL) {
                            actions.push_back({.id = "browser.replace_startup." + assets::asset_id_string(other.metadata.id),
                                               .label = L"Delete and start in " + wide(other.metadata.name),
                                               .choose = [confirm, id = other.metadata.id] { confirm(id); }});
                        }
                    }
                } else {
                    actions.push_back({.id = "browser.delete", .label = L"Delete…", .choose = [confirm] { confirm(); }});
                }
                open_menu("menu.browser", item.bounds, std::move(actions));
                return InputReply::Handled;
            }
            if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
                if (event.clicks > 1U) {
                    open();
                    return InputReply::Handled;
                }
                return InputReply::Capture;
            }
            if (event.type == InputType::PointerUp && event.button == PointerButton::Left && item.captured) {
                if (item.bounds.contains(event.position)) {
                    select(event.control, event.shift);
                }
                return InputReply::Release;
            }
            if (event.type == InputType::KeyDown && event.key == VK_RETURN) {
                open();
                return InputReply::Handled;
            }
            return InputReply::Ignored;
        };
        bind_drag(
            tile, content_drag,
            [this, entry, folder_target](std::optional<Point> point) {
                content_drop = point ? folder_target(*point) : fs::path{};
                if (content_drop == entry.path) {
                    content_drop.clear();
                }
                request();
            },
            [this, entry, folder_target](Point point) {
                if (entry.kind == EntryKind::Asset && try_asset_drop(entry.id, point)) {
                    return;
                }
                if (auto target = folder_target(point); !target.empty() && target != entry.path) {
                    auto const action = entry.kind == EntryKind::Asset   ? AssetAction::Move
                                        : entry.kind == EntryKind::Level ? AssetAction::RelocateLevel
                                                                         : AssetAction::BrowseMove;
                    send_asset({.action = action, .asset = entry.id, .path = entry.path, .destination = std::move(target)});
                } else if (entry.kind == EntryKind::Asset && active_document(scene::DocumentKind::Level) &&
                           box(regions_.viewport).contains(point)) {
                    auto const* record = native_assets.find(entry.id);
                    if (record && (record->kind() == assets::AssetKind::StaticMesh || record->kind() == assets::AssetKind::Composition)) {
                        send_asset({.action = AssetAction::Place, .asset = entry.id, .viewport_drop = point});
                    }
                } else if (entry.kind == EntryKind::Level) {
                    auto const* tabs = tree.find("workspace.scenes");
                    if (tabs && tabs->bounds.contains(point)) {
                        open_document(scene::DocumentKind::Level, entry.id);
                    }
                }
            });
        auto const icon = entry.kind == EntryKind::Folder  ? Icon::Folder
                          : entry.kind == EntryKind::Level ? Icon::Log
                          : entry.kind == EntryKind::Asset ? Icon::Box
                                                           : Icon::Image;
        auto const path = entry.path;
        auto const asset = entry.kind == EntryKind::Asset ? entry.id : assets::AssetId{};
        tile.on_paint = [this, grid, selected_path, icon, asset, path](Item const& item, DrawList& out) {
            auto const b = item.bounds;
            bool const target = content_drop == path;
            if (grid || target || selected_path || item.hovered || item.focused) {
                surface(out, b, target || selected_path || item.hovered ? selected : header, item.focused || target);
            }
            if (grid) {
                auto const square = std::max(1.0F, b.height - 43.0F);
                Box const  thumbnail{.x = b.x + (b.width - square) * .5F, .y = b.y + 4.0F, .width = square, .height = square};
                if (asset) {
                    paint_asset_preview(out, thumbnail, asset, icon, 24.0F);
                } else {
                    draw_icon(out, thumbnail, icon, muted, 24.0F);
                }
                caption(out, {.x = b.x + 7.0F, .y = thumbnail.bottom(), .width = b.width - 14.0F, .height = 19.0F}, item.label);
                caption(out, {.x = b.x + 7.0F, .y = b.bottom() - 16.0F, .width = b.width - 14.0F, .height = 14.0F}, item.value, muted);
            } else {
                draw_icon(out, {.x = b.x + 3.0F, .y = b.y, .width = 24.0F, .height = b.height}, icon, muted, 15.0F);
                caption(out, {.x = b.x + 31.0F, .y = b.y, .width = b.width * .72F - 31.0F, .height = b.height}, item.label);
                caption(out, {.x = b.x + b.width * .72F, .y = b.y, .width = b.width * .28F - 4.0F, .height = b.height}, item.value, muted);
            }
        };
    }
    scrollbar(dock, "content.entries.scroll", {.x = bounds.width - 11.0F, .y = view.y, .width = 9.0F, .height = view.height}, assets_y,
              height);
}
} // namespace tajs::editor
