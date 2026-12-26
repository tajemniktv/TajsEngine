#include "editor/workspace_internal.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/assets/engine_content.h"
#include "engine/ui/controls/interactions.h"

#include "editor/editor_shortcuts.h"
#include "editor/scene_tools.h"

#include <algorithm>
#include <array>
#include <filesystem>

namespace tajs::editor {
using namespace ui;
namespace {
namespace fs = std::filesystem;

std::string item_id(ContentEntry const& entry) {
    if (entry.id) {
        return (entry.kind == ContentEntryKind::Scene ? "content.level." : "content.asset.") + assets::asset_id_string(entry.id);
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

void Workspace::set_asset_drag_router(std::function<void(ContentEntry const&, Point, AssetDragPhase)> route) {
    state_->asset_drag_router = std::move(route);
}

void Workspace::set_property_preview(std::function<void(std::optional<AssetEvent>)> preview) {
    state_->property_preview = std::move(preview);
}

void Workspace::set_asset_drop_preview(std::function<std::optional<AssetDropIntent>(assets::AssetId, Point, Rect)> viewport_target,
                                       std::function<void(std::optional<AssetEvent>)>                              preview) {
    state_->viewport_asset_target = std::move(viewport_target);
    state_->asset_hover = std::move(preview);
}

AssetDropFeedback Workspace::asset_drop(ContentEntry const& entry, Point point, AssetDragPhase phase, bool native_preview) {
    auto& s = *state_;
    if (s.drag_card) {
        s.drag_card.reset();
        s.request(false);
    }
    std::optional<AssetDropIntent> intent;
    auto const                     id = entry.id;
    auto const* asset = phase != AssetDragPhase::Cancel && !s.modal && !s.popup_menu.open() ? s.native_assets().find(id) : nullptr;
    bool        targeted = false;
    ui::Rect    destination{};
    if (asset) {
        auto const* widget = s.tree.hit_test(point);
        if (!widget) {
            if (auto const* viewport = s.tree.find("viewport.image"); viewport && viewport->bounds.contains(point)) {
                widget = viewport;
            }
        }
        if (widget) {
            auto const folder = s.asset_drop_folders.find(widget->id);
            auto const target = std::ranges::find(s.asset_drop_targets, widget->id, &State::AssetDropTarget::widget);
            if (folder != s.asset_drop_folders.end()) {
                targeted = true;
                destination = widget->bounds;
                if (!assets::reserved_engine_id(id) && folder->second != entry.path.parent_path()) {
                    intent = AssetDropIntent{{.action = AssetAction::Move, .asset = id, .destination = folder->second},
                                             L"Move to " + folder->second.filename().wstring()};
                }
            } else if (target != s.asset_drop_targets.end()) {
                targeted = true;
                destination = widget->bounds;
                if (target->accepts(asset->kind())) {
                    intent = AssetDropIntent{target->edit(id), target->label};
                }
            } else if (s.viewport_asset_target && (widget->id == "viewport.image" || widget->id == "asset_document.preview")) {
                targeted = true;
                destination = widget->bounds;
                intent = s.viewport_asset_target(id, point, widget->bounds);
            }
        }
    }
    bool const simulated = (s.simulating || !s.play.expired()) && intent && intent->edit.action != AssetAction::Move;
    if (simulated) {
        intent.reset();
    }
    AssetDropFeedback feedback{.result = intent     ? AssetDropResult::Accepted
                                         : targeted ? AssetDropResult::Rejected
                                                    : AssetDropResult::None,
                               .action = intent      ? intent->label
                                         : simulated ? L"Stop playback to drop assets here."
                                                     : L"No compatible asset target"};
    if (asset && phase == AssetDragPhase::Hover) {
        s.drag_card = State::DragCard{.point = point,
                                      .title = entry.name,
                                      .action = feedback.action,
                                      .destination = destination,
                                      .asset = id,
                                      .color = intent ? State::live : State::warning,
                                      .native = native_preview};
        s.request(false);
    }
    if (s.asset_hover) {
        if (intent && intent->edit.action != AssetAction::Move && phase == AssetDragPhase::Hover) {
            intent->edit.view = s.active_view;
            s.asset_hover(intent->edit);
        } else {
            s.asset_hover(std::nullopt);
        }
    }
    if (intent && phase == AssetDragPhase::Drop) {
        s.send_asset(std::move(intent->edit));
    }
    return feedback;
}

std::filesystem::path Workspace::State::content_folder_target(Point point) {
    if (auto const* widget = tree.hit_test(point)) {
        if (auto const target = asset_drop_folders.find(widget->id); target != asset_drop_folders.end()) {
            return target->second;
        }
    }
    return {};
}

void Workspace::State::navigate_content(fs::path path) {
    if (content.navigate(std::move(path))) {
        request();
    }
}

void Workspace::State::build_native_assets(Item& root, Box b) {
    auto&           dock = region(root, "dock.content", Role::Panel, b, L"Content");
    bool const      bottom = detached_panel == DockPanel::Content || layout.content_dock == DockSide::Bottom;
    bool const      grid = content.grid(bottom);
    constexpr float toolbar_y = 7.F;

    constexpr float options_width = 26.F;
    constexpr float add_width = 26.F;
    constexpr float actions_width = 60.F;
    constexpr float folder_gap = 7.F;
    constexpr float field_gap = 5.F;
    constexpr float mounted_search_share = .44F;
    constexpr float minimum_search_with_sidebar = 92.F;
    auto const      options_x = b.width - options_width - 8.F;
    auto const      actions_x = options_x - actions_width - field_gap;
    auto const      add_x = actions_x - add_width - field_gap;
    auto const*     mount = content.mount_for(content.folder());
    float           start = 8.F;
    auto const      sidebar_width = std::clamp(b.width * .26F, 94.F, 170.F);
    auto const      sidebar_end = start + sidebar_width + folder_gap;
    if (mount && (add_x - sidebar_end - field_gap) * mounted_search_share >= minimum_search_with_sidebar) {
        build_content_folders(dock,
                              {.x = start, .y = toolbar_y, .width = sidebar_width, .height = std::max(0.F, b.height - toolbar_y - 7.F)});
        start = sidebar_end;
    }
    auto const snapshot = content.view(native_assets());
    auto const search_width = std::min(244.F, std::max(0.F, add_x - start - field_gap) * (mount ? mounted_search_share : 1.F));
    auto const search_x = add_x - search_width - field_gap;
    if (content.browsing_engine()) {
        auto const width = std::max(0.F, search_x - start - 5.F);
        style_button(button(dock, "content.project", {start, toolbar_y, width, 25.F}, L"Project Content",
                            [this] {
                                content.show_engine_content(false);
                                request();
                            }),
                     Icon::FolderOpen, false, width < 120.F);
    } else if (mount) {
        build_content_navigation(dock, {.x = start, .y = toolbar_y, .width = std::max(0.F, search_x - start - 5.F), .height = 25.F},
                                 *mount);
    }
    edit_field(
        dock, "content.asset_search", {.x = search_x, .y = toolbar_y, .width = search_width, .height = 25.F},
        content.browsing_engine() ? L"Search Engine Content" : L"Search project assets", content.search(),
        [this](std::wstring value) {
            content.set_search(std::move(value));
            request();
        },
        true, true);
    content_action_available = !content.selected_indices()->empty();
    style_button(button(
                     dock, "content.add", {add_x, toolbar_y, add_width, 25.F}, L"Add content",
                     [this] {
                         if (auto const* anchor = tree.find("content.add")) {
                             open_content_create(anchor->bounds);
                         }
                     },
                     !content.browsing_engine()),
                 Icon::Plus, false, true, true);
    auto& actions = button(
        dock, "content.actions", {actions_x, toolbar_y, actions_width, 25.F}, L"Actions",
        [this] { send({.action = Action::ContentActions}); }, content_action_available);
    style_button(actions, Icon::None);
    tooltips[actions.id] = shortcut_hint(Action::ContentActions, L"Actions for selected items");
    style_button(button(dock, "content.options", {.x = options_x, .y = toolbar_y, .width = options_width, .height = 25.F},
                        L"Content options",
                        [this, grid] {
                            if (auto const* anchor = tree.find("content.options")) {
                                open_content_options(anchor->bounds, grid);
                            }
                        }),
                 Icon::More, false, true, true);

    float const body_y = toolbar_y + 31.F;
    build_content_entries(
        dock, b,
        {.x = start, .y = body_y, .width = std::max(0.F, b.width - start - 15.F), .height = std::max(0.F, b.height - body_y - 7.F)}, grid,
        snapshot);
}

void Workspace::show_content_actions() {
    auto&       state = *state_;
    auto const* anchor = state.tree.find("content.actions");
    if (anchor && anchor->enabled) {
        auto const snapshot = state.content.view(state.native_assets());
        auto const indices = state.content.selected_indices();
        if (!indices->empty()) {
            state.open_content_item_actions(snapshot->entries[indices->front()], anchor->bounds);
        }
    }
}

void Workspace::State::open_content_options(Box anchor, bool grid) {
    auto const checked = [](bool active, std::wstring_view title) { return active ? L"✓ " + std::wstring(title) : std::wstring(title); };
    constexpr std::array  categories{L"All files", L"Meshes", L"Materials", L"Textures", L"Scenes", L"Terrain"};
    std::vector<MenuItem> filters;
    for (unsigned i = 0; i < categories.size(); ++i) {
        auto const filter = static_cast<ContentFilter>(i);
        filters.push_back(
            {.id = key("content.asset_type", i), .label = checked(content.filter() == filter, categories[i]), .choose = [this, filter] {
                 content.set_filter(filter);
                 request();
             }});
    }
    std::vector<MenuItem> thumbnails;
    for (auto const [width, title] : {std::pair{104.F, L"Small"}, {132.F, L"Medium"}, {172.F, L"Large"}}) {
        thumbnails.push_back({.id = "content.zoom." + std::to_string(static_cast<int>(width)),
                              .label = checked(width == content.thumbnail_width(), title),
                              .choose = [this, width] {
                                  content.set_thumbnail_width(width);
                                  request();
                              }});
    }
    open_menu(
        "menu.content.options", anchor,
        {{.id = "content.namespace",
          .label = content.browsing_engine() ? L"Project Content" : L"Engine Content (read-only)",
          .choose =
              [this] {
                  content.show_engine_content(!content.browsing_engine());
                  request();
              }},
         {.id = "content.filter", .label = L"Filter", .children = std::move(filters)},
         {.id = "content.sort",
          .label = content.descending() ? L"Sort A–Z" : L"Sort Z–A",
          .choose =
              [this] {
                  content.reverse_sort();
                  request();
              }},
         {.id = "content.view",
          .label = L"View",
          .children = {{.id = "content.asset_grid",
                        .label = checked(grid, L"Grid"),
                        .choose =
                            [this] {
                                content.set_grid(true);
                                request();
                            }},
                       {.id = "content.asset_list",
                        .label = checked(!grid, L"List"),
                        .choose =
                            [this] {
                                content.set_grid(false);
                                request();
                            }}}},
         {.id = "content.zoom", .label = L"Thumbnail size", .enabled = grid, .children = std::move(thumbnails)},
         {.id = "content.refresh", .label = L"Refresh content", .choose = [this] { send_asset({.action = AssetAction::BrowseRefresh}); }}});
}

void Workspace::State::build_content_folders(Item& dock, Box view) {
    TAJS_PROFILE_SCOPE_CATEGORY("Content folders", diagnostics::Category::Editor);
    struct FolderRow {
        fs::path path;
        unsigned depth;
    };
    std::vector<FolderRow> rows;
    auto const             add = [&](auto&& visit, fs::path const& path, unsigned depth) -> void {
        rows.push_back({path, depth});
        if (content.expanded(path)) {
            for (auto const& child : content.child_folders(path)) {
                visit(visit, child, depth + 1U);
            }
        }
    };
    for (auto const& mount : content.mounts()) {
        add(add, mount, 0U);
    }
    float const row_height = ui_style->folder_row_height();
    float const engine_h = ui_style->inspector_row_height();
    auto const  extent = static_cast<float>(rows.size()) * row_height;
    auto&       offset = content.folder_scroll();
    auto&       panel = region(dock, "content.folder_panel", Role::Panel, view, L"Folders", header);
    auto&       engine = button(
        panel, "content.engine", {3.F, view.height - engine_h - 3.F, view.width - 6.F, engine_h}, L"Engine Content",
        [this] {
            content.show_engine_content(true);
            request();
        },
        true, content.browsing_engine());
    style_button(engine, Icon::Box, content.browsing_engine(), false, true);
    tooltips[engine.id] = L"Read-only primitives, materials and textures";
    auto& list = scroll(panel, "content.folders",
                        {.x = 3.F, .y = 3.F, .width = view.width - 13.F, .height = std::max(0.F, view.height - engine_h - 8.F)}, L"Folders",
                        offset, extent);
    list.role = Role::Tree;
    auto const range = visible_items(rows.size(), row_height, offset, list.placement.height);
    for (auto i = range.begin; i < range.end; ++i) {
        auto const& [path, depth] = rows[i];
        auto const id = "content.folder." + utf8(path.generic_wstring());
        auto const y = static_cast<float>(i) * row_height - offset;
        auto const indent = std::min(static_cast<float>(depth) * 12.F, list.placement.width * .3F);
        bool const open = content.expanded(path);
        bool const active = !content.browsing_engine() && path == content.folder();
        auto const x = indent + 17.F;
        auto&      folder = button(
            list, id, {.x = x, .y = y, .width = list.placement.width - x, .height = row_height - 1.F}, path.filename().wstring(),
            [this, path] { navigate_content(path); }, true, active, Role::TreeItem);
        style_button(folder, open ? Icon::FolderOpen : Icon::Folder, active, false, true);
        if (!content.child_folders(path).empty()) {
            auto const expand = [this, path](bool enabled) {
                content.set_expanded(path, enabled);
                request();
            };
            bind_disclosure(folder, open, expand);
            style_button(button(list, id + ".expand", {.x = indent, .y = y, .width = 17.F, .height = row_height - 1.F},
                                open ? L"Collapse folder" : L"Expand folder", [expand, open] { expand(!open); }),
                         open ? Icon::ChevronDown : Icon::ChevronRight, false, true, true);
        }
    }
    scrollbar(panel, "content.folders.scroll", {.x = view.width - 10.F, .y = 3.F, .width = 9.F, .height = list.placement.height}, offset,
              extent);
}

void Workspace::State::build_content_navigation(Item& dock, Box view, fs::path const& current_mount) {
    auto const            folder = content.folder();
    std::vector<fs::path> paths{current_mount};
    for (auto const& part : folder.lexically_relative(current_mount)) {
        if (part != L".") {
            paths.push_back(paths.back() / part);
        }
    }

    float x = view.x;
    float remaining = view.width;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        auto const& path = paths[i];
        auto const  name = path.filename().wstring();
        auto const  count = static_cast<float>(paths.size() - i);
        auto const  maximum = std::max(remaining / count, remaining - (count - 1.F) * 48.F);
        auto const  control_style = ui_style->role(TextRole::Control);
        auto const  size = std::min(maximum, TextLine(name, view.height, control_style).width() + 33.F);
        auto&       crumb = button(
            dock, "content.crumb." + utf8(path.generic_wstring()), {.x = x, .y = view.y, .width = size, .height = view.height}, name,
            [this, path] { navigate_content(path); }, true, path == folder);
        crumb.on_paint = [has_next = path != folder, control_style](Item const& self, DrawList& out) {
            auto const area = self.bounds;
            auto const trailing = has_next ? std::min(16.F, area.width * .25F) : 0.F;
            if (self.hovered || self.focused) {
                surface(out, area, selected, self.focused);
            }
            caption(out, {.x = area.x + 3.F, .y = area.y, .width = std::max(0.F, area.width - trailing - 6.F), .height = area.height},
                    self.label, control_style, has_next ? muted : text);
            if (trailing >= 8.F) {
                draw_icon(out, {.x = area.right() - trailing, .y = area.y, .width = trailing, .height = area.height}, Icon::ChevronRight,
                          muted, 10.F);
            }
        };
        tooltips[crumb.id] = name;
        x += size;
        remaining -= size;
    }
}

void Workspace::State::open_content_entry(ContentEntry const& entry) {
    if (entry.kind == ContentEntryKind::Unavailable) {
        status = entry.subtitle;
        request();
    } else if (entry.kind == ContentEntryKind::Folder) {
        navigate_content(entry.path);
    } else if (entry.kind == ContentEntryKind::Scene) {
        open_document(scene::DocumentKind::Scene, entry.id);
    } else if (entry.kind == ContentEntryKind::Asset) {
        open_document(scene::DocumentKind::Asset, entry.id);
    } else if (assets::native_import_source_kind(entry.path)) {
        if (!assets_busy) {
            send_asset({.action = AssetAction::Import, .path = entry.path, .destination = content.folder()});
        }
    } else {
        send_asset({.action = AssetAction::BrowseOpen, .path = entry.path});
    }
}

void Workspace::State::open_content_item_actions(ContentEntry const& entry, Box anchor) {
    auto const snapshot = content.view(native_assets());
    auto const indices = content.selected_indices();
    if (indices->size() > 1 && content.selected(entry.selection())) {
        std::vector<ContentEntry> group;
        bool                      writable = !content.browsing_engine() && content.mount_for(content.folder());
        bool                      startup = false;
        for (auto index : *indices) {
            auto const& item = snapshot->entries[index];
            group.push_back(item);
            writable = writable && item.kind != ContentEntryKind::Unavailable;
            startup |= item.kind == ContentEntryKind::Scene && item.id == content.startup();
        }
        auto const count = group.size();
        open_menu("menu.browser", anchor,
                  {{.id = "browser.move",
                    .label = std::format(L"Move {} items to folder…", count),
                    .choose =
                        [this, group] {
                            ask_asset_text(L"Move selected items to folder", content.folder().wstring(), [this, group](std::wstring value) {
                                if (value.empty()) {
                                    return;
                                }
                                for (auto const& item : group) {
                                    auto const action = item.kind == ContentEntryKind::Asset   ? AssetAction::Move
                                                        : item.kind == ContentEntryKind::Scene ? AssetAction::RelocateScene
                                                                                               : AssetAction::BrowseMove;
                                    send_asset({.action = action,
                                                .asset = item.id,
                                                .property = "folder",
                                                .path = item.path,
                                                .destination = fs::path(value)});
                                }
                            });
                        },
                    .enabled = writable},
                   {.id = "browser.delete",
                    .label = std::format(L"Delete {} items…", count),
                    .choose =
                        [this, group] {
                            auto& prompt = begin_modal();
                            prompt.title = L"Delete project content";
                            prompt.message = std::format(L"Delete {} selected items from the project?", group.size());
                            prompt.confirm_button = L"Delete";
                            prompt.respond = [this, group](unsigned choice) {
                                if (choice != 0U) {
                                    return;
                                }
                                for (auto const& item : group) {
                                    auto const action = item.kind == ContentEntryKind::Asset   ? AssetAction::Delete
                                                        : item.kind == ContentEntryKind::Scene ? AssetAction::DeleteScene
                                                                                               : AssetAction::BrowseDelete;
                                    send_asset({.action = action, .asset = item.id, .path = item.path});
                                }
                            };
                            request();
                        },
                    .enabled = writable && !startup,
                    .tooltip = startup ? L"Change the startup Scene before deleting this selection." : L""},
                   {.id = "browser.clear_selection", .label = L"Clear selection", .choose = [this] {
                        content.reset_selection();
                        request();
                    }}});
        return;
    }
    if (entry.kind == ContentEntryKind::Unavailable) {
        open_content_entry(entry);
        return;
    }
    if (entry.kind != ContentEntryKind::Asset && !(entry.kind == ContentEntryKind::Scene && !content.mount_for(content.folder()))) {
        open_menu("menu.browser", anchor, content_file_actions(entry));
        return;
    }
    if (auto const* record = native_assets().find(entry.id)) {
        open_asset_actions(*record, anchor);
    }
}

std::vector<ui::MenuItem> Workspace::State::content_file_actions(ContentEntry const& entry) {
    auto const open = [this, entry] { open_content_entry(entry); };
    if (!content.mount_for(content.folder())) {
        return {{.id = "browser.open", .label = L"Open", .choose = open}};
    }
    bool const level = entry.kind == ContentEntryKind::Scene;
    auto const prompt = [this, entry](std::wstring title, std::wstring initial, AssetAction action, std::string property = {}) {
        ask_asset_text(std::move(title), std::move(initial), [this, entry, action, property](std::wstring value) {
            send_asset({.action = action, .asset = entry.id, .property = property, .value = std::move(value), .path = entry.path});
        });
    };
    std::vector<MenuItem> actions{{.id = "browser.open", .label = L"Open", .choose = open},
                                  {.id = "browser.rename",
                                   .label = L"Rename…",
                                   .choose =
                                       [prompt, entry, level] {
                                           prompt(L"Rename", level ? entry.path.stem().wstring() : entry.path.filename().wstring(),
                                                  level ? AssetAction::RelocateScene : AssetAction::BrowseRename);
                                       }},
                                  {.id = "browser.move",
                                   .label = L"Move to folder…",
                                   .choose =
                                       [prompt, entry, level] {
                                           prompt(L"Move to folder", entry.path.parent_path().wstring(),
                                                  level ? AssetAction::RelocateScene : AssetAction::BrowseMove, "folder");
                                       }},
                                  {.id = "browser.duplicate", .label = L"Duplicate…", .choose = [prompt, entry, level] {
                                       prompt(L"Duplicate",
                                              entry.path.stem().wstring() + L" Copy" + (level ? L"" : entry.path.extension().wstring()),
                                              level ? AssetAction::DuplicateScene : AssetAction::BrowseDuplicate);
                                   }}};
    if (entry.kind == ContentEntryKind::File && assets::native_import_source_kind(entry.path)) {
        actions.front().label = L"Import…";
        actions.front().enabled = !assets_busy;
        actions.insert(actions.begin() + 1,
                       {.id = "browser.open_externally", .label = L"Open externally", .choose = [this, path = entry.path] {
                            send_asset({.action = AssetAction::BrowseOpen, .path = path});
                        }});
    }
    if (auto const* record = level ? native_assets().find(entry.id) : nullptr) {
        auto const choose = [this, id = entry.id](AssetAction action) { send_asset({.action = action, .asset = id}); };
        actions.push_back({.id = "browser.place_scene",
                           .label = L"Place Linked Instance",
                           .choose = [choose] { choose(AssetAction::Place); },
                           .enabled = static_cast<bool>(active_document(scene::DocumentKind::Scene))});
        actions.push_back(
            {.id = "browser.scene_references", .label = L"Find references", .choose = [choose] { choose(AssetAction::FindReferences); }});
        if (!record->source.empty()) {
            actions.push_back({.id = "browser.scene_reimport",
                               .label = L"Reimport",
                               .choose = [choose] { choose(AssetAction::Reimport); },
                               .enabled = !assets_busy});
            actions.push_back({.id = "browser.scene_relink",
                               .label = L"Reimport from File…",
                               .choose = [choose] { choose(AssetAction::Relink); },
                               .enabled = !assets_busy});
        }
    }
    if (level && entry.id != content.startup() && std::ranges::any_of(content.scenes(), [&](auto const& candidate) {
            return candidate.metadata.id == entry.id && candidate.metadata.revision != 0ULL;
        })) {
        actions.push_back({.id = "browser.set_startup", .label = L"Set as Startup Scene", .choose = [this, id = entry.id] {
                               send_asset({.action = AssetAction::SetStartupScene, .asset = id});
                           }});
    }
    if (level && entry.id == content.startup()) {
        actions.push_back({.id = "browser.clear_startup", .label = L"Start in project overview", .choose = [this, id = entry.id] {
                               send_asset({.action = AssetAction::SetStartupScene, .asset = id, .property = "clear"});
                           }});
    }
    append_content_removal_actions(actions, entry);
    return actions;
}

void Workspace::State::append_content_removal_actions(std::vector<ui::MenuItem>& actions, ContentEntry const& entry) {
    if (entry.kind != ContentEntryKind::Scene || entry.id != content.startup()) {
        actions.push_back({.id = "browser.delete", .label = L"Delete…", .choose = [this, entry] { confirm_content_removal(entry); }});
        return;
    }
    actions.push_back({.id = "browser.delete_clear_startup", .label = L"Delete and start in project overview", .choose = [this, entry] {
                           confirm_content_removal(entry);
                       }});
    for (auto const& other : content.scenes()) {
        if (other.metadata.id == entry.id || other.metadata.revision == 0ULL) {
            continue;
        }
        actions.push_back({.id = "browser.replace_startup." + assets::asset_id_string(other.metadata.id),
                           .label = L"Delete and start in " + wide(other.metadata.name),
                           .choose = [this, entry, id = other.metadata.id] { confirm_content_removal(entry, id); }});
    }
}

void Workspace::State::confirm_content_removal(ContentEntry const& entry, assets::AssetId replacement) {
    auto& prompt = begin_modal();
    prompt.title = L"Delete project content";
    prompt.message = L"Delete \u201C" + entry.name + L"\u201D from the project?";
    prompt.confirm_button = L"Delete";
    prompt.respond = [this, entry, replacement](unsigned choice) {
        if (choice == 0U) {
            send_asset({.action = entry.kind == ContentEntryKind::Scene ? AssetAction::DeleteScene : AssetAction::BrowseDelete,
                        .asset = entry.id,
                        .reference = replacement,
                        .path = entry.path});
        }
    };
    request();
}

void Workspace::State::bind_virtual_content_entries(Item& list, ui::IndexRange range, std::shared_ptr<ContentView const> model,
                                                    std::shared_ptr<std::vector<std::size_t> const> selected) {
    auto const role = list.role == Role::Grid ? Role::GridItem : Role::ListItem;
    ui::bind_virtual_items(
        list, content.collection(), range,
        [id = list.id, model, selected = std::move(selected), role](std::size_t index) {
            auto const&   entry = model->entries[index];
            ui::Semantics capabilities{};
            capabilities.item = ui::ItemSemantics{id, std::ranges::binary_search(*selected, index)};
            return ui::SemanticNode{.id = item_id(entry),
                                    .parent_id = id,
                                    .role = role,
                                    .label = entry.name,
                                    .value = entry.subtitle,
                                    .bounds = {},
                                    .enabled = true,
                                    .focused = false,
                                    .actions = {ui::Action::Activate, ui::Action::Focus, ui::Action::Select, ui::Action::AddToSelection,
                                                ui::Action::RemoveFromSelection, ui::Action::ScrollIntoView},
                                    .capabilities = std::move(capabilities)};
        },
        [this, model](std::size_t index, ui::Action action) {
            auto const& entry = model->entries[index];
            switch (action) {
                case ui::Action::Activate:
                    open_content_entry(entry);
                    return true;
                case ui::Action::Focus:
                    pending_focus = item_id(entry);
                    [[fallthrough]];
                case ui::Action::ScrollIntoView:
                    content.scroll() = content.collection().reveal(index, content.scroll());
                    request();
                    return true;
                case ui::Action::Select:
                case ui::Action::AddToSelection:
                case ui::Action::RemoveFromSelection: {
                    auto const op = action == ui::Action::Select           ? ui::SelectionChange::Replace
                                    : action == ui::Action::AddToSelection ? ui::SelectionChange::Add
                                                                           : ui::SelectionChange::Remove;
                    content.select(model->order[index], model->order, op);
                    request();
                    return true;
                }
                default:
                    return false;
            }
        });
}

void Workspace::State::build_content_entries(Item& dock, Box bounds, Box view, bool grid, std::shared_ptr<ContentView const> snapshot) {
    TAJS_PROFILE_SCOPE_CATEGORY("Content tiles", diagnostics::Category::Editor);
    auto const& entries = snapshot->entries;
    bool const  mounted = content.mount_for(content.folder()) != nullptr;
    bool const  search = !content.search().empty();
    auto const  thumbnail_width = content.thumbnail_width();
    auto&       assets_y = content.scroll();
    auto const  columns = grid ? std::max(1U, static_cast<unsigned>(std::max(0.F, view.width) / thumbnail_width)) : 1U;
    float const row = grid ? thumbnail_width * .72F : 28.0F;
    auto&       model = content.collection();
    if (content_model.lock() != snapshot) {
        std::vector<ui::CollectionItem> items;
        items.reserve(entries.size());
        for (auto const& entry : entries) {
            items.push_back({.id = item_id(entry), .label = entry.name, .parent = {}});
        }
        model.update(std::move(items), columns, row, view.height, assets_y);
        content_model = snapshot;
    } else {
        model.layout(columns, row, view.height, assets_y);
    }
    float const       height = model.extent();
    std::string const list_id = mounted                                     ? "content.entries"
                                : content.filter() == ContentFilter::Scenes ? "content.levels"
                                                                            : "content.native_assets";
    auto&             list =
        scroll(dock, list_id, view, content.browsing_engine() ? L"Engine Content (read-only)" : L"Project content", assets_y, height);
    list.role = grid ? Role::Grid : Role::List;
    list.semantics.selection = ui::SelectionSemantics{.selected = {}, .multiple = true};
    list.on_input = [this, snapshot, scroll_input = std::move(list.on_input)](Item& widget, InputEvent const& event) {
        if (event.type == InputType::KeyDown && event.control && !event.alt && !event.shift && event.key == 'A' &&
            !resolve_shortcut(event, ShortcutScope::Content, keybindings) && !snapshot->order.empty()) {
            content.select(snapshot->order.front(), snapshot->order, ui::SelectionChange::Replace);
            content.select(snapshot->order.back(), snapshot->order, ui::SelectionChange::Extend);
            request();
            return InputReply::Handled;
        }
        if (!content.browsing_engine() && event.type == InputType::PointerDown && event.button == PointerButton::Right) {
            open_content_create({.x = event.position.x, .y = event.position.y});
            return InputReply::Handled;
        }
        return scroll_input(widget, event);
    };
    if (entries.empty()) {
        label(list, "content.empty", {.x = 4.0F, .y = 3.0F, .width = view.width - 8.0F, .height = 24.0F},
              search    ? L"No matching entries"
              : mounted ? L"Folder is empty"
                        : L"Create or import an asset.",
              muted);
    }

    auto const selected_entries = content.selected_indices();
    for (auto const i : *selected_entries) {
        list.semantics.selection->selected.push_back(model.items()[i].id);
    }
    ui::bind_collection_navigation(list, tree, model, [this, snapshot](std::size_t index, InputEvent const& event) {
        auto& current = content.collection();
        content.scroll() = current.reveal(index, content.scroll());
        pending_focus = current.items()[index].id;
        if (!event.control || event.shift) {
            content.select(snapshot->order[index], snapshot->order, event.control, event.shift);
        }
        request();
    });
    auto const range = model.visible(assets_y);
    bind_virtual_content_entries(list, range, snapshot, selected_entries);
    auto const cell = view.width / static_cast<float>(columns);
    for (auto index = range.begin; index < range.end; ++index) {
        auto const& entry = entries[index];
        auto const  open = [this, entry] { open_content_entry(entry); };
        auto        select = [this, entry, snapshot](bool control, bool shift) {
            content.select(entry.selection(), snapshot->order, control, shift);
            request();
        };
        auto const selected_path = std::ranges::binary_search(*selected_entries, index);
        auto&      tile = button(list, item_id(entry),
                                 {.x = static_cast<float>(index % columns) * cell,
                                  .y = static_cast<float>(index / columns) * row - assets_y,
                                  .width = cell - 4.0F,
                                  .height = row - 4.0F},
                                 entry.name, open, true, selected_path, grid ? Role::GridItem : Role::ListItem, entry.subtitle);
        if (entry.kind == ContentEntryKind::Folder) {
            asset_drop_folders.emplace(tile.id, entry.path);
        }
        tooltips[tile.id] = entry.kind == ContentEntryKind::Unavailable ? entry.subtitle
                            : content.browsing_engine()                 ? entry.name + L" · Engine Content (read-only)"
                            : mounted                                   ? entry.path.filename().wstring()
                                                                        : entry.name;
        auto semantic_open = tile.on_action;
        ui::bind_clickable(
            tile, [select](InputEvent const& event) { select(event.control, event.shift); }, {.double_on_press = true, .keyboard = false},
            [open](InputEvent const&) { open(); });
        tile.on_action = std::move(semantic_open);
        tile.tab_stop = false;
        auto click_input = std::move(tile.on_input);
        tile.on_input = [click_input = std::move(click_input), open, select](Item& item, InputEvent const& event) {
            if (event.type == InputType::KeyDown && !event.alt && (event.key == VK_SPACE || event.key == VK_RETURN)) {
                if (!event.repeat) {
                    if (event.key == VK_SPACE) {
                        select(event.control, event.shift);
                    } else {
                        open();
                    }
                }
                return InputReply::Handled;
            }
            return click_input(item, event);
        };
        ui::bind_context(
            tile,
            [this, entry, select](Rect anchor) {
                if (!content.selected(entry.selection())) {
                    select(false, false);
                }
                open_content_item_actions(entry, anchor);
            },
            L"Right-click or press Shift+F10 for item actions.");
        ui::bind_selection_item(
            tile, list.id, selected_path,
            [this, entry, snapshot](ui::Action action) {
                auto const op = action == ui::Action::AddToSelection        ? ui::SelectionChange::Add
                                : action == ui::Action::RemoveFromSelection ? ui::SelectionChange::Remove
                                                                            : ui::SelectionChange::Replace;
                content.select(entry.selection(), snapshot->order, op);
                request();
                return true;
            },
            true);
        if (entry.kind != ContentEntryKind::Unavailable)
            bind_drag(
                tile, content_drag,
                [this, entry](std::optional<Point> point) {
                    if ((entry.kind == ContentEntryKind::Asset ||
                         (entry.kind == ContentEntryKind::Scene && native_assets().find(entry.id))) &&
                        asset_drag_router) {
                        asset_drag_router(entry, point.value_or(Point{}), point ? AssetDragPhase::Hover : AssetDragPhase::Cancel);
                        return;
                    }
                    auto folder = point ? content_folder_target(*point) : fs::path{};
                    if (folder == entry.path) {
                        folder.clear();
                    }
                    if (content_drop != folder) {
                        content_drop = std::move(folder);
                        request();
                    }
                },
                [this, entry](Point point) {
                    if ((entry.kind == ContentEntryKind::Asset ||
                         (entry.kind == ContentEntryKind::Scene && native_assets().find(entry.id))) &&
                        asset_drag_router) {
                        asset_drag_router(entry, point, AssetDragPhase::Drop);
                        return;
                    }
                    if (auto target = content_folder_target(point); !target.empty() && target != entry.path) {
                        auto const action = entry.kind == ContentEntryKind::Asset   ? AssetAction::Move
                                            : entry.kind == ContentEntryKind::Scene ? AssetAction::RelocateScene
                                                                                    : AssetAction::BrowseMove;
                        send_asset({.action = action, .asset = entry.id, .path = entry.path, .destination = std::move(target)});
                    } else if (entry.kind == ContentEntryKind::Scene) {
                        auto const* tabs = tree.find("workspace.documents");
                        if (tabs && tabs->bounds.contains(point)) {
                            open_document(scene::DocumentKind::Scene, entry.id);
                        }
                    }
                });
        auto const icon = entry.kind == ContentEntryKind::Unavailable ? Icon::Link
                          : entry.kind == ContentEntryKind::Folder    ? Icon::Folder
                          : entry.kind == ContentEntryKind::Scene     ? Icon::Log
                          : entry.kind == ContentEntryKind::Asset     ? Icon::Box
                                                                      : Icon::Image;
        auto const path = entry.path;
        auto const asset = entry.kind == ContentEntryKind::Asset ? entry.id : assets::AssetId{};
        auto const label_style = ui_style->role(TextRole::Control);
        auto const meta_style = ui_style->role(TextRole::Caption);
        tile.on_paint = [this, grid, selected_path, icon, asset, path, label_style, meta_style](Item const& item, DrawList& out) {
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
                caption(out, {.x = b.x + 7.0F, .y = thumbnail.bottom(), .width = b.width - 14.0F, .height = 19.0F}, item.label,
                        label_style);
                caption(out, {.x = b.x + 7.0F, .y = b.bottom() - 16.0F, .width = b.width - 14.0F, .height = 14.0F}, item.value, meta_style,
                        muted);
            } else {
                draw_icon(out, {.x = b.x + 3.0F, .y = b.y, .width = 24.0F, .height = b.height}, icon, muted, 15.0F);
                caption(out, {.x = b.x + 31.0F, .y = b.y, .width = b.width * .72F - 31.0F, .height = b.height}, item.label, label_style);
                caption(out, {.x = b.x + b.width * .72F, .y = b.y, .width = b.width * .28F - 4.0F, .height = b.height}, item.value,
                        label_style, muted);
            }
        };
    }
    scrollbar(dock, list_id + ".scroll", {.x = bounds.width - 11.0F, .y = view.y, .width = 9.0F, .height = view.height}, assets_y, height);
}
} // namespace tajs::editor
