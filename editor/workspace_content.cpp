#include "editor/workspace_internal.h"

#include "editor/scene_tools.h"

#include <algorithm>
#include <filesystem>

namespace tajs::editor {
using namespace ui;
namespace {
namespace fs = std::filesystem;

std::string item_id(ContentEntry const& entry) {
    if (entry.id) {
        return (entry.kind == ContentEntryKind::Level ? "content.level." : "content.asset.") + assets::asset_id_string(entry.id);
    }
    return "content.path." + utf8(entry.path.generic_wstring());
}
} // namespace

void Workspace::set_project_content(std::vector<fs::path> mounts, std::vector<ContentAssetPath> paths, assets::AssetId startup) {
    state_->content.set_project(std::move(mounts), std::move(paths), startup);
    state_->request();
}

void Workspace::remap_content_paths(fs::path const& source, fs::path const& destination) { state_->content.remap(source, destination); }

std::filesystem::path Workspace::import_destination() const { return state_->content.folder(); }

void Workspace::set_asset_drag_router(std::function<bool(assets::AssetId, Point, AssetDragPhase)> route) {
    state_->asset_drag_router = std::move(route);
}

AssetDropResult Workspace::asset_drop(assets::AssetId id, Point point, AssetDragPhase phase) {
    auto&                                   s = *state_;
    std::optional<State::AssetDropFeedback> feedback;
    auto                                    result = AssetDropResult::None;
    if (phase != AssetDragPhase::Cancel && !s.modal && !s.popup_menu.open()) {
        auto const* widget = s.tree.hit_test(point);
        auto const* asset = s.native_assets().find(id);
        if (widget && asset) {
            auto const target = std::ranges::find(s.asset_drop_targets, widget->id, &State::AssetDropTarget::widget);
            if (target != s.asset_drop_targets.end()) {
                bool const accepted = target->accepts(asset->kind());
                result = accepted ? AssetDropResult::Accepted : AssetDropResult::Rejected;
                if (phase == AssetDragPhase::Hover) {
                    feedback = State::AssetDropFeedback{widget->id, accepted};
                } else if (accepted) {
                    target->assign(id);
                }
            }
        }
    }
    if (s.asset_drop_feedback != feedback) {
        s.asset_drop_feedback = std::move(feedback);
        s.request(false);
    }
    return result;
}

void Workspace::State::navigate_content(fs::path path) {
    if (content.navigate(std::move(path))) {
        request();
    }
}

void Workspace::State::build_content_navigation(Item& dock, Box view, fs::path const& current_mount) {
    auto const folder = content.folder();
    auto const breadcrumb = "content.breadcrumb";
    auto const tool = [&](std::string id, float x, float width, std::wstring title, Icon icon, std::function<void()> activate) {
        auto& widget =
            button(dock, std::move(id), {.x = x, .y = view.y, .width = width, .height = 25.0F}, std::move(title), std::move(activate));
        style_button(widget, icon, false, width <= 28.0F, true, width > 28.0F);
    };
    tool(breadcrumb, view.x, std::max(30.0F, view.width - 116.0F),
         (current_mount.filename() / (folder == current_mount ? fs::path{} : folder.lexically_relative(current_mount))).generic_wstring(),
         Icon::FolderOpen, [this, folder] {
             std::vector<MenuItem> entries;
             for (auto const& mount : content.mounts()) {
                 entries.push_back({.id = "content.mount." + utf8(mount.generic_wstring()),
                                    .label = mount.filename().wstring(),
                                    .choose = [this, mount] { navigate_content(mount); }});
                 if (content.mount_for(folder) != &mount) {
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
                                        .choose = [this, prefix] { navigate_content(prefix); }});
                 }
             }
             if (auto const* anchor = tree.find("content.breadcrumb")) {
                 open_menu("menu.content.folders", anchor->bounds, std::move(entries));
             }
         });
    tool("content.up", view.right() - 111.0F, 25.0F, L"Parent folder", Icon::ChevronRight, [this, folder, mount = current_mount] {
        if (folder != mount) {
            navigate_content(folder.parent_path());
        }
    });
    tool("content.new_folder", view.right() - 83.0F, 25.0F, L"New folder", Icon::Folder, [this, folder] {
        ask_asset_text(L"New folder", L"New Folder", [this, folder](std::wstring value) {
            send_asset({.action = AssetAction::BrowseCreateFolder, .value = std::move(value), .path = folder});
        });
    });
    tool("content.sort", view.right() - 55.0F, 25.0F, content.descending() ? L"Sort names ascending" : L"Sort names descending", Icon::List,
         [this] {
             content.reverse_sort();
             request();
         });
    tool("content.zoom", view.right() - 27.0F, 25.0F, L"Thumbnail size", Icon::Image, [this] {
        if (auto const* anchor = tree.find("content.zoom")) {
            std::vector<MenuItem> options;
            for (auto const [width, name] : {std::pair{104.0F, L"Small"}, {132.0F, L"Medium"}, {172.0F, L"Large"}}) {
                options.push_back({.id = "content.zoom." + std::to_string(static_cast<int>(width)), .label = name, .choose = [this, width] {
                                       content.set_thumbnail_width(width);
                                       request();
                                   }});
            }
            open_menu("menu.content.zoom", anchor->bounds, std::move(options));
        }
    });
}

void Workspace::State::build_content_entries(Item& dock, Box bounds, Box view, bool grid) {
    auto const* mount = content.mount_for(content.folder());
    bool const  mounted = mount != nullptr;
    if (mounted) {
        build_content_navigation(dock, view, *mount);
        constexpr float tools_height = 30.0F;
        view.y += tools_height;
        view.height = std::max(0.0F, view.height - tools_height);
    }

    auto const        entries = content.entries(native_assets());
    bool const        search = !content.search().empty();
    auto const        thumbnail_width = content.thumbnail_width();
    auto&             assets_y = content.scroll();
    auto const        columns = grid ? std::max(1U, static_cast<unsigned>(std::max(0.F, view.width) / thumbnail_width)) : 1U;
    float const       row = grid ? thumbnail_width * .72F : 28.0F;
    auto const        rows = (entries.size() + columns - 1ULL) / columns;
    float const       height = static_cast<float>(rows) * row;
    std::string const list_id = mounted                                     ? "content.entries"
                                : content.filter() == ContentFilter::Levels ? "content.levels"
                                                                            : "content.native_assets";
    auto&             list = scroll(dock, list_id, view, L"Project content", assets_y, height);
    list.role = grid ? Role::Grid : Role::Tree;
    if (entries.empty()) {
        label(list, "content.empty", {.x = 4.0F, .y = 3.0F, .width = view.width - 8.0F, .height = 24.0F},
              search    ? L"No matching entries"
              : mounted ? L"Folder is empty"
                        : L"Create or import an asset.",
              muted);
    }

    std::vector<ContentSelection>                 ordered;
    std::vector<std::pair<fs::path, std::string>> destinations;
    for (auto const& entry : entries) {
        ordered.push_back(entry.selection());
        if (entry.kind == ContentEntryKind::Folder) {
            destinations.emplace_back(entry.path, item_id(entry));
        }
    }
    auto const path_order = std::make_shared<decltype(ordered) const>(std::move(ordered));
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
        auto const  open = [this, entry] {
            if (entry.kind == ContentEntryKind::Folder) {
                navigate_content(entry.path);
            } else if (entry.kind == ContentEntryKind::Level) {
                open_document(scene::DocumentKind::Level, entry.id);
            } else if (entry.kind == ContentEntryKind::Asset) {
                open_document(scene::DocumentKind::Asset, entry.id);
            } else {
                send_asset({.action = AssetAction::BrowseOpen, .path = entry.path});
            }
        };
        auto select = [this, entry, path_order](bool control, bool shift) {
            content.select(entry.selection(), *path_order, control, shift);
            if (entry.kind == ContentEntryKind::Asset) {
                inspect_asset(entry.id);
            }
            request();
        };
        auto const selected_path = content.selected(entry.selection());
        auto&      tile = button(list, item_id(entry),
                                 {.x = static_cast<float>(index % columns) * cell,
                                  .y = static_cast<float>(index / columns) * row - assets_y,
                                  .width = cell - 4.0F,
                                  .height = row - 4.0F},
                                 entry.name, open, true, selected_path, grid ? Role::GridItem : Role::TreeItem, entry.subtitle);
        tooltips[tile.id] = mounted ? entry.path.filename().wstring() : entry.name;
        tile.on_input = [this, entry, open, select, mounted](Item& item, InputEvent const& event) {
            if (event.type == InputType::PointerDown && event.button == PointerButton::Right) {
                select(false, false);
                if (entry.kind == ContentEntryKind::Asset) {
                    if (auto const* record = native_assets().find(entry.id)) {
                        open_asset_actions(*record, item.bounds);
                    }
                    return InputReply::Handled;
                }
                if (!mounted) {
                    open_menu("menu.browser", item.bounds, {{.id = "browser.open", .label = L"Open", .choose = open}});
                    return InputReply::Handled;
                }
                bool const level = entry.kind == ContentEntryKind::Level;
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
                if (level && entry.id == content.startup()) {
                    for (auto const& other : content.levels()) {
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
                bool const routed =
                    entry.kind == ContentEntryKind::Asset && asset_drag_router &&
                    asset_drag_router(entry.id, point.value_or(Point{}), point ? AssetDragPhase::Hover : AssetDragPhase::Cancel);
                content_drop = point && !routed ? folder_target(*point) : fs::path{};
                if (content_drop == entry.path) {
                    content_drop.clear();
                }
                request();
            },
            [this, entry, folder_target](Point point) {
                if (entry.kind == ContentEntryKind::Asset && asset_drag_router &&
                    asset_drag_router(entry.id, point, AssetDragPhase::Drop)) {
                    return;
                }
                if (auto target = folder_target(point); !target.empty() && target != entry.path) {
                    auto const action = entry.kind == ContentEntryKind::Asset   ? AssetAction::Move
                                        : entry.kind == ContentEntryKind::Level ? AssetAction::RelocateLevel
                                                                                : AssetAction::BrowseMove;
                    send_asset({.action = action, .asset = entry.id, .path = entry.path, .destination = std::move(target)});
                } else if (entry.kind == ContentEntryKind::Asset && active_document(scene::DocumentKind::Level) &&
                           box(regions_.viewport).contains(point)) {
                    auto const* record = native_assets().find(entry.id);
                    if (record && (record->kind() == assets::AssetKind::StaticMesh || record->kind() == assets::AssetKind::Composition)) {
                        send_asset({.action = AssetAction::Place, .asset = entry.id, .viewport_drop = point});
                    }
                } else if (entry.kind == ContentEntryKind::Level) {
                    auto const* tabs = tree.find("workspace.documents");
                    if (tabs && tabs->bounds.contains(point)) {
                        open_document(scene::DocumentKind::Level, entry.id);
                    }
                }
            });
        auto const icon = entry.kind == ContentEntryKind::Folder  ? Icon::Folder
                          : entry.kind == ContentEntryKind::Level ? Icon::Log
                          : entry.kind == ContentEntryKind::Asset ? Icon::Box
                                                                  : Icon::Image;
        auto const path = entry.path;
        auto const asset = entry.kind == ContentEntryKind::Asset ? entry.id : assets::AssetId{};
        tile.on_paint = [this, grid, selected_path, icon, asset, path](Item const& item, DrawList& out) {
            auto const b = item.bounds;
            bool const target = !content_drop.empty() && content_drop == path;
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
    scrollbar(dock, list_id + ".scroll", {.x = bounds.width - 11.0F, .y = view.y, .width = 9.0F, .height = view.height}, assets_y, height);
}
} // namespace tajs::editor
