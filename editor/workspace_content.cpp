#include "editor/workspace_internal.h"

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

void Workspace::set_asset_drop_preview(std::function<std::optional<AssetDropIntent>(assets::AssetId, Point, Rect)> viewport_target,
                                       std::function<void(std::optional<AssetEvent>)>                              preview) {
    state_->viewport_asset_target = std::move(viewport_target);
    state_->asset_hover = std::move(preview);
}

AssetDropResult Workspace::asset_drop(assets::AssetId id, Point point, AssetDragPhase phase) {
    auto& s = *state_;
    if (s.drag_card) {
        s.drag_card.reset();
        s.request(false);
    }
    std::optional<AssetDropIntent> intent;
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
            auto const target = std::ranges::find(s.asset_drop_targets, widget->id, &State::AssetDropTarget::widget);
            if (target != s.asset_drop_targets.end()) {
                targeted = true;
                destination = widget->bounds;
                if (target->accepts(asset->kind())) {
                    intent = AssetDropIntent{target->edit(id), target->label};
                }
            } else if (s.viewport_asset_target && (widget->id == "viewport.image" || widget->id == "asset_document.preview")) {
                targeted = true;
                intent = s.viewport_asset_target(id, point, widget->bounds);
            }
        }
        if (phase == AssetDragPhase::Hover) {
            s.drag_card = State::DragCard{.point = point,
                                          .title = wide(asset->name),
                                          .action = intent     ? intent->label
                                                    : targeted ? L"No compatible target"
                                                               : L"Drag to a compatible target",
                                          .destination = destination,
                                          .asset = id,
                                          .color = intent     ? State::live
                                                   : targeted ? State::warning
                                                              : State::accent};
            s.request(false);
        }
    }
    if (s.asset_hover) {
        if (intent && phase == AssetDragPhase::Hover) {
            intent->edit.view = s.active_view;
            s.asset_hover(intent->edit);
        } else {
            s.asset_hover(std::nullopt);
        }
    }
    if (intent && phase == AssetDragPhase::Drop) {
        s.send_asset(std::move(intent->edit));
    }
    return intent ? AssetDropResult::Accepted : targeted ? AssetDropResult::Rejected : AssetDropResult::None;
}

void Workspace::State::navigate_content(fs::path path) {
    if (content.navigate(std::move(path))) {
        request();
    }
}

void Workspace::State::build_native_assets(Item& root, Box b) {
    auto&       dock = region(root, "dock.content", Role::Panel, b, L"Content");
    bool const  bottom = layout.content_dock == DockSide::Bottom;
    bool const  grid = content.grid(bottom);
    float const toolbar_y = bottom ? 7.F : 35.F;
    if (!bottom) {
        label(dock, "content.title", {.x = 9.F, .y = 3.F, .width = b.width - 20.F, .height = 28.F}, L"Project assets", text, true);
    }

    constexpr float options_width = 26.F;
    constexpr float actions_width = 60.F;
    constexpr float folder_gap = 7.F;
    constexpr float field_gap = 5.F;
    constexpr float mounted_search_share = .44F;
    constexpr float minimum_search_with_sidebar = 92.F;
    auto const      options_x = b.width - options_width - 8.F;
    auto const      actions_x = options_x - actions_width - field_gap;
    auto const*     mount = content.mount_for(content.folder());
    float           start = 8.F;
    auto const      sidebar_width = std::clamp(b.width * .26F, 94.F, 170.F);
    auto const      sidebar_end = start + sidebar_width + folder_gap;
    if (mount && (actions_x - sidebar_end - field_gap) * mounted_search_share >= minimum_search_with_sidebar) {
        build_content_folders(dock,
                              {.x = start, .y = toolbar_y, .width = sidebar_width, .height = std::max(0.F, b.height - toolbar_y - 7.F)});
        start = sidebar_end;
    }
    auto const entries = content.entries(native_assets());
    auto const selected_entry = content.single_selection();
    auto const action_entry =
        selected_entry
            ? std::ranges::find_if(entries, [&selected_entry](ContentEntry const& entry) { return entry.selection() == *selected_entry; })
            : entries.end();
    auto const search_width = std::min(244.F, std::max(0.F, actions_x - start - field_gap) * (mount ? mounted_search_share : 1.F));
    auto const search_x = actions_x - search_width - field_gap;
    if (mount) {
        build_content_navigation(dock, {.x = start, .y = toolbar_y, .width = std::max(0.F, search_x - start - 5.F), .height = 25.F},
                                 *mount);
    }
    edit_field(
        dock, "content.asset_search", {.x = search_x, .y = toolbar_y, .width = search_width, .height = 25.F}, L"Search project assets",
        content.search(),
        [this](std::wstring value) {
            content.set_search(std::move(value));
            request();
        },
        true, true);
    auto& actions = button(
        dock, "content.actions", {.x = actions_x, .y = toolbar_y, .width = actions_width, .height = 25.F}, L"Actions",
        [this, entry = action_entry != entries.end() ? std::optional{*action_entry} : std::nullopt] {
            auto const* anchor = tree.find("content.actions");
            if (entry && anchor) {
                open_content_item_actions(*entry, anchor->bounds);
            }
        },
        action_entry != entries.end());
    style_button(actions, Icon::None);
    tooltips[actions.id] = L"Actions for the selected item. On an item, press Shift+F10 or Menu.";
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
        entries);
}

void Workspace::State::open_content_options(Box anchor, bool grid) {
    auto const checked = [](bool active, std::wstring_view title) { return active ? L"✓ " + std::wstring(title) : std::wstring(title); };
    constexpr std::array  categories{L"All files", L"Meshes", L"Materials", L"Textures", L"Compositions", L"Levels"};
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
        {{.id = "content.filter", .label = L"Filter", .children = std::move(filters)},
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
    constexpr float row_height = 23.F;
    auto const      extent = static_cast<float>(rows.size()) * row_height;
    auto&           offset = content.folder_scroll();
    auto&           panel = region(dock, "content.folder_panel", Role::Panel, view, L"Folders", header);
    auto&           list =
        scroll(panel, "content.folders", {.x = 3.F, .y = 3.F, .width = view.width - 13.F, .height = std::max(0.F, view.height - 6.F)},
               L"Folders", offset, extent);
    list.role = Role::Tree;
    auto const range = visible_items(rows.size(), row_height, offset, list.placement.height);
    for (auto i = range.begin; i < range.end; ++i) {
        auto const& [path, depth] = rows[i];
        auto const id = "content.folder." + utf8(path.generic_wstring());
        auto const y = static_cast<float>(i) * row_height - offset;
        auto const indent = std::min(static_cast<float>(depth) * 12.F, list.placement.width * .3F);
        bool const open = content.expanded(path);
        bool const active = path == content.folder();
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
            bind_disclosure(folder, expand);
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
        auto const  size = std::min(maximum, TextLine(name, 13.F).width() + 33.F);
        auto&       crumb = button(
            dock, "content.crumb." + utf8(path.generic_wstring()), {.x = x, .y = view.y, .width = size, .height = view.height}, name,
            [this, path] { navigate_content(path); }, true, path == folder);
        crumb.on_paint = [has_next = path != folder](Item const& self, DrawList& out) {
            auto const area = self.bounds;
            auto const trailing = has_next ? std::min(16.F, area.width * .25F) : 0.F;
            if (self.hovered || self.focused) {
                surface(out, area, selected, self.focused);
            }
            caption(out, {.x = area.x + 3.F, .y = area.y, .width = std::max(0.F, area.width - trailing - 6.F), .height = area.height},
                    self.label, has_next ? muted : text);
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
    if (entry.kind == ContentEntryKind::Folder) {
        navigate_content(entry.path);
    } else if (entry.kind == ContentEntryKind::Level) {
        open_document(scene::DocumentKind::Level, entry.id);
    } else if (entry.kind == ContentEntryKind::Asset) {
        open_document(scene::DocumentKind::Asset, entry.id);
    } else {
        send_asset({.action = AssetAction::BrowseOpen, .path = entry.path});
    }
}

void Workspace::State::open_content_item_actions(ContentEntry const& entry, Box anchor) {
    if (entry.kind != ContentEntryKind::Asset) {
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
    bool const level = entry.kind == ContentEntryKind::Level;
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
                                       prompt(L"Duplicate",
                                              entry.path.stem().wstring() + L" Copy" + (level ? L"" : entry.path.extension().wstring()),
                                              level ? AssetAction::DuplicateLevel : AssetAction::BrowseDuplicate);
                                   }}};
    append_content_removal_actions(actions, entry);
    return actions;
}

void Workspace::State::append_content_removal_actions(std::vector<ui::MenuItem>& actions, ContentEntry const& entry) {
    if (entry.kind != ContentEntryKind::Level || entry.id != content.startup()) {
        actions.push_back({.id = "browser.delete", .label = L"Delete…", .choose = [this, entry] { confirm_content_removal(entry); }});
        return;
    }
    for (auto const& other : content.levels()) {
        if (other.metadata.id == entry.id || other.metadata.revision == 0ULL) {
            continue;
        }
        actions.push_back({.id = "browser.replace_startup." + assets::asset_id_string(other.metadata.id),
                           .label = L"Delete and start in " + wide(other.metadata.name),
                           .choose = [this, entry, id = other.metadata.id] { confirm_content_removal(entry, id); }});
    }
}

void Workspace::State::confirm_content_removal(ContentEntry const& entry, assets::AssetId replacement) {
    auto& prompt = modal.emplace();
    prompt.title = L"Delete project content";
    prompt.message = L"Delete \u201C" + entry.name + L"\u201D from the project?";
    prompt.confirm_button = L"Delete";
    prompt.respond = [this, entry, replacement](unsigned choice) {
        if (choice == 0U) {
            send_asset({.action = entry.kind == ContentEntryKind::Level ? AssetAction::DeleteLevel : AssetAction::BrowseDelete,
                        .asset = entry.id,
                        .reference = replacement,
                        .path = entry.path});
        }
    };
    request();
}

void Workspace::State::build_content_entries(Item& dock, Box bounds, Box view, bool grid, std::span<ContentEntry const> entries) {
    bool const        mounted = content.mount_for(content.folder()) != nullptr;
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
    list.on_input = [this, scroll_input = std::move(list.on_input)](Item& widget, InputEvent const& event) {
        if (event.type == InputType::PointerDown && event.button == PointerButton::Right) {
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
        auto const  open = [this, entry] { open_content_entry(entry); };
        auto        select = [this, entry, path_order](bool control, bool shift) {
            content.select(entry.selection(), *path_order, control, shift);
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
        tile.on_input = [this, entry, open, select](Item& item, InputEvent const& event) {
            bool const keyboard_actions = event.type == InputType::KeyDown && !event.control && !event.alt &&
                                          ((event.key == VK_APPS && !event.shift) || (event.key == VK_F10 && event.shift));
            if (keyboard_actions || (event.type == InputType::PointerDown && event.button == PointerButton::Right)) {
                select(false, false);
                open_content_item_actions(entry, item.bounds);
                return InputReply::Handled;
            }
            if (event.type == InputType::KeyDown && event.key == VK_SPACE && !event.control && !event.alt && !event.shift) {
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
                if (level && entry.id != content.startup() && std::ranges::any_of(content.levels(), [&](auto const& candidate) {
                        return candidate.metadata.id == entry.id && candidate.metadata.revision != 0ULL;
                    })) {
                    actions.push_back({.id = "browser.set_startup", .label = L"Set as Startup Level", .choose = [this, id = entry.id] {
                                           send_asset({.action = AssetAction::SetStartupLevel, .asset = id});
                                       }});
                }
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
                auto folder = point && !routed ? folder_target(*point) : fs::path{};
                if (folder == entry.path) {
                    folder.clear();
                }
                if (content_drop != folder) {
                    content_drop = std::move(folder);
                    request();
                }
                if (!content_drop.empty() && drag_card) {
                    drag_card->action = L"Move to " + content_drop.filename().wstring();
                    drag_card->color = live;
                }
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
