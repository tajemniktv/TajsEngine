#include "editor/workspace_internal.h"

#include "editor/scene_tools.h"
#include "engine/platform/image.h"
#include "engine/scene/authoring.h"
#include "engine/scene/material_edit.h"
#include "engine/scene/material_properties.h"
#include "engine/scene/units.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <format>
#include <utility>

namespace tajs::editor {
using namespace ui;
using assets::AssetId;
using assets::AssetKind;
using assets::AssetRecord;

namespace {
std::wstring_view kind_label(AssetKind kind) {
    constexpr std::array labels{L"Static mesh", L"Material", L"Material instance", L"Texture 2D", L"Environment texture", L"Composition"};
    return labels.at(static_cast<unsigned>(kind));
}

bool material_kind(AssetKind kind) { return kind == AssetKind::Material || kind == AssetKind::MaterialInstance; }

bool placeable_kind(AssetKind kind) { return kind == AssetKind::StaticMesh || kind == AssetKind::Composition; }

std::wstring asset_name(assets::AssetDatabase const& database, AssetId id, std::wstring_view const empty) {
    if (auto const* record = database.find(id)) {
        return wide(record->name);
    }
    return id ? L"Missing asset" : std::wstring(empty);
}

Color display_color(DirectX::XMFLOAT3 color) {
    auto const channel = [](float value) {
        value = std::clamp(value, 0.F, 1.F);
        return value <= .0031308F ? 12.92F * value : 1.055F * std::pow(value, 1.F / 2.4F) - .055F;
    };
    return {.r = channel(color.x), .g = channel(color.y), .b = channel(color.z), .a = 1.0F};
}

std::wstring preview_value(AssetPreviewStatus const& status) {
    switch (status.state) {
        case AssetPreviewState::Loading:
            return L"Loading";
        case AssetPreviewState::Ready:
            return L"Ready";
        case AssetPreviewState::Unavailable:
            return status.diagnostic.empty() ? L"Unavailable" : wide(status.diagnostic);
    }
    return {};
}
} // namespace

std::vector<AssetEvent> Workspace::take_asset_events() { return std::exchange(state_->asset_events, {}); }

void Workspace::State::send_asset(AssetEvent event) {
    event.scene_session = session;
    asset_events.push_back(std::move(event));
}

void Workspace::set_project_levels(std::span<scene::NativeLevelEntry const> levels) {
    state_->project_levels.assign(levels.begin(), levels.end());
    state_->request();
}

AssetId Workspace::reference_target() const { return state_->reference_asset; }

void Workspace::set_project_references(AssetId target, std::optional<std::vector<scene::ProjectReference>> references, bool const show) {
    auto& s = *state_;
    if (show) {
        s.reference_asset = target;
        s.reference_results_y = 0.F;
        s.pending_focus = "references.close";
    }
    if (s.reference_asset == target) {
        s.project_references = std::move(references);
        s.request();
    }
}

void Workspace::show_reference_entity() {
    auto& s = *state_;
    s.active_asset_document = {};
    s.page = Panel::Inspector;
    s.focus_viewport = false;
    auto next = s.layout;
    next.details_visible = true;
    (next.details_dock == DockSide::Left ? next.left_dock_tab : next.right_dock_tab) = DockPanel::Details;
    s.apply_layout(next);
    s.request();
}

void Workspace::open_asset_document(AssetId asset) {
    auto& s = *state_;
    if (!s.native_assets.find(asset)) {
        return;
    }
    if (!std::ranges::contains(s.asset_documents, asset)) {
        s.asset_documents.push_back(asset);
    }
    s.active_asset_document = asset;
    s.commit_edit(false);
    s.tree.focus({});
    s.request();
}

void Workspace::close_asset_document(AssetId asset) {
    auto& s = *state_;
    static_cast<void>(std::erase(s.asset_documents, asset));
    if (s.active_asset_document == asset) {
        s.active_asset_document = s.asset_documents.empty() ? AssetId{} : s.asset_documents.back();
    }
    s.request();
}

void Workspace::show_level_document() {
    auto& s = *state_;
    if (std::exchange(s.active_asset_document, {})) {
        s.commit_edit(false);
        s.tree.focus({});
        s.request();
    }
}

void Workspace::show_asset_tool(AssetId asset) {
    auto& s = *state_;
    s.asset_tool = asset;
    s.request();
}

AssetDocumentViewState Workspace::asset_document_view(AssetId asset) const {
    auto const& views = state_->asset_views;
    if (auto const view = views.find(asset); view != views.end()) {
        return {view->second.y, view->second.sections, view->second.selected_composition_entity};
    }
    return {};
}

void Workspace::restore_asset_document_view(AssetId asset, AssetDocumentViewState view) {
    auto& host = state_->asset_views[asset];
    host.y = view.y;
    host.sections = view.sections;
    host.selected_composition_entity = view.composition_entity;
    state_->request();
}

bool Workspace::editing_asset_document() const { return state_->active_asset_document || state_->asset_tool; }

void Workspace::State::build_reference_results(Item& root) {
    if (!reference_asset) {
        return;
    }
    auto const viewport = box(regions_.viewport);
    if (viewport.width < 130.F || viewport.height < 90.F) {
        return;
    }
    constexpr float row_height = 35.F;
    auto const      count = project_references ? project_references->size() : 0U;
    auto const      panel_width = std::min(560.F, viewport.width - 16.F);
    auto const      body_height =
        std::min(6.F * row_height, std::min(viewport.height - 53.F, row_height * static_cast<float>(std::max<std::size_t>(1U, count))));
    auto const panel_height = body_height + 43.F;
    auto& panel = region(root, "reference_results", Role::Panel,
                         {.x = viewport.x + 8.F, .y = viewport.bottom() - panel_height - 8.F, .width = panel_width, .height = panel_height},
                         L"Reference results", header);
    panel.block_input = true;
    label(panel, "references.title", {.x = 9.F, .y = 5.F, .width = panel_width - 46.F, .height = 24.F},
          L"References to " + asset_name(native_assets, reference_asset, L"asset"), text, true);
    style_button(button(panel, "references.close", {.x = panel_width - 32.F, .y = 5.F, .width = 26.F, .height = 24.F},
                        L"Close reference results",
                        [this] {
                            reference_asset = {};
                            project_references.reset();
                            pending_viewport_focus = true;
                            request();
                        }),
                 Icon::Close, false, true, true);
    Box const area{.x = 6.F, .y = 34.F, .width = panel_width - 17.F, .height = body_height};
    if (count == 0U) {
        label(panel, "references.empty", area, project_references ? L"No authored references found" : L"Reference results unavailable",
              muted);
        return;
    }
    float const extent = static_cast<float>(count) * row_height;
    auto&       list = scroll(panel, "references.results", area, L"Reference results", reference_results_y, extent);
    auto const  range = visible_items(count, row_height, reference_results_y, body_height);
    for (std::size_t i = range.begin; i < range.end; ++i) {
        auto const& ref = (*project_references)[i];
        auto const  kind = ref.kind == scene::ProjectReferenceKind::Asset ? "asset" : "level";
        auto const  identity =
            std::format("references.result.{}.{}.{}.{}", kind, assets::asset_id_string(ref.owner), ref.entity, ref.property);
        auto const title =
            (ref.entity ? wide(ref.name) + L" / " + wide(ref.entity_name) : wide(ref.name)) + L"  \u00b7  " + wide(ref.property);
        auto& item = button(
            list, identity,
            {.x = 0.F, .y = static_cast<float>(i) * row_height - reference_results_y, .width = area.width, .height = row_height - 2.F},
            title, [this, ref] { send_asset({.action = AssetAction::NavigateReference, .project_reference = ref}); }, true, false,
            Role::Button, wide(ref.property));
        style_button(item, ref.entity ? Icon::Hierarchy : Icon::Box, false, false, true);
        tooltips[identity] = ref.path.empty() ? title : title + L"  " + ref.path.generic_wstring();
    }
    scrollbar(panel, "references.scroll", {.x = panel_width - 10.F, .y = area.y, .width = 9.F, .height = area.height}, reference_results_y,
              extent);
}

void Workspace::set_native_assets(assets::AssetDatabase const& database, AssetId selected, bool const reset_selection) {
    auto& s = *state_;
    if (reset_selection) {
        s.native_asset_filter = State::AssetFilter::All;
        s.active_asset = {};
        s.assets_y = 0.0F;
        s.asset_documents.clear();
        s.active_asset_document = {};
        s.tree.cancel();
        s.tree.focus({});
        s.asset_views.clear();
        s.reference_asset = {};
        s.project_references.reset();
        if (s.page == Panel::AssetInspector) {
            s.page = Panel::Inspector;
        }
    }
    s.native_assets = database;
    static_cast<void>(std::erase_if(s.asset_documents, [&](AssetId id) { return !database.find(id); }));
    if (!database.find(s.active_asset_document)) {
        s.active_asset_document = {};
    }
    std::erase_if(s.asset_thumbnails, [&](auto const& entry) {
        if (database.find(entry.first) != nullptr) {
            return false;
        }
        static_cast<void>(s.thumbnail_assets.erase(entry.second));
        return true;
    });
    for (auto const& record : database.records()) {
        if (!s.asset_thumbnails.contains(record.id)) {
            auto const token = s.next_asset_thumbnail++;
            s.asset_thumbnails.emplace(record.id, token);
            s.thumbnail_assets.emplace(token, record.id);
        }
    }
    if (!database.find(s.active_asset)) {
        s.active_asset = {};
        if (s.page == Panel::AssetInspector) {
            s.page = Panel::Inspector;
        }
    }
    if (selected && database.find(selected)) {
        if (s.active_asset != selected) {
            s.native_asset_filter = State::AssetFilter::All;
            s.asset_search.clear();
            s.inspect_asset(selected);
        }
    }
    s.request();
}

TextureId Workspace::State::asset_thumbnail(AssetId id) const {
    auto const token = asset_thumbnails.find(id);
    return token != asset_thumbnails.end() ? token->second : 0ULL;
}

TextureId Workspace::native_asset_thumbnail(AssetId id) const { return state_->asset_thumbnail(id); }

AssetId Workspace::native_asset_for_thumbnail(TextureId token) const {
    auto const found = state_->thumbnail_assets.find(token);
    return found == state_->thumbnail_assets.end() ? AssetId{} : found->second;
}

void Workspace::set_asset_preview_lookup(std::function<AssetPreviewStatus(AssetId)> lookup) {
    state_->preview_lookup = std::move(lookup);
    state_->request();
}

void Workspace::refresh_asset_previews() { state_->request(); }

AssetPreviewStatus Workspace::State::asset_preview(AssetId id) const {
    return preview_lookup ? preview_lookup(id) : AssetPreviewStatus{AssetPreviewState::Unavailable, {}};
}

void Workspace::State::paint_asset_preview(DrawList& out, Box bounds, AssetId asset, Icon icon, float icon_size) const {
    auto const preview = asset_preview(asset);
    auto const token = asset_thumbnail(asset);
    if (token == 0U || preview.state == AssetPreviewState::Unavailable) {
        draw_icon(out, bounds, icon, muted, icon_size);
        return;
    }
    if (preview.state == AssetPreviewState::Loading) {
        caption(out, bounds, L"Loading", muted);
    }
    auto const side = std::min(bounds.width, bounds.height);
    Box const  image{
        .x = bounds.x + (bounds.width - side) * .5F, .y = bounds.y + (bounds.height - side) * .5F, .width = side, .height = side};
    out.image(image, token, {.x = 0.F, .y = 0.F, .width = 1.F, .height = 1.F}, {.r = 1.F, .g = 1.F, .b = 1.F, .a = 1.F}, 6.F);
}

void Workspace::State::inspect_asset(AssetId id) {
    if (!native_assets.find(id)) {
        return;
    }
    if (asset_tool) {
        if (id != asset_tool) {
            send_asset({.action = AssetAction::OpenAssetDocument, .asset = id});
        }
        return;
    }
    active_asset = id;
    focus_viewport = false;
    auto next = layout;
    next.details_visible = true;
    if (next.details_dock == DockSide::Left) {
        next.left_dock_tab = DockPanel::Details;
    } else {
        next.right_dock_tab = DockPanel::Details;
    }
    apply_layout(next);
    page = Panel::AssetInspector;
    request();
}

void Workspace::State::ask_asset_text(std::wstring title, std::wstring initial, std::function<void(std::wstring)> apply) {
    commit_edit(false);
    tree.cancel();
    tree.focus({});
    close_menu();
    auto& prompt = modal.emplace();
    prompt.title = std::move(title);
    prompt.entry = std::move(initial);
    prompt.apply_text = std::move(apply);
    pending_focus = "modal.asset_value";
    request();
}

void Workspace::State::open_asset_choices(std::string popup_id, std::string_view const anchor,
                                          std::function<bool(AssetRecord const&)> const& filter, std::function<void(AssetId)> const& choose,
                                          std::vector<MenuItem> extra) {
    for (auto const& record : native_assets.records()) {
        if (!filter(record)) {
            continue;
        }
        extra.push_back({.id = "asset.choice." + assets::asset_id_string(record.id),
                         .label = wide(record.name),
                         .choose = [choose, id = record.id] { choose(id); }});
    }
    if (extra.empty()) {
        extra.push_back({.id = "asset.choice.empty", .label = L"No compatible assets", .choose = {}, .enabled = false});
    }
    auto const* item = tree.find(anchor);
    open_menu(std::move(popup_id), item ? item->bounds : Box{.x = width * .5F, .y = height * .25F, .width = 0.0F, .height = 0.0F},
              std::move(extra), true);
}

void Workspace::State::open_asset_actions(AssetRecord const& record, Box at) {
    auto const            id = record.id;
    auto const            name = wide(record.name);
    auto const            folder = record.folder.generic_wstring();
    auto const            kind = record.kind();
    auto const            send_intent = [this, id](AssetAction action) { send_asset({.action = action, .asset = id}); };
    std::vector<MenuItem> items;
    items.push_back({.id = "asset.open_document", .label = L"Open asset editor", .choose = [send_intent] {
                         send_intent(AssetAction::OpenAssetDocument);
                     }});
    if (placeable_kind(kind)) {
        items.push_back({.id = "asset.place",
                         .label = kind == AssetKind::Composition ? L"Place editable copy" : L"Place in level",
                         .choose = [send_intent] { send_intent(AssetAction::Place); }});
    }
    if (kind == AssetKind::Composition) {
        auto const entity = object ? object->id : 0ULL;
        items.push_back(
            {.id = "asset.update_composition",
             .label = L"Update from selected hierarchy",
             .choose = [this, id, entity] { send_asset({.action = AssetAction::UpdateComposition, .asset = id, .entity = entity}); },
             .enabled = entity != 0ULL});
    }
    if (kind == AssetKind::EnvironmentTexture) {
        items.push_back({.id = "asset.environment", .label = L"Use as level environment", .choose = [send_intent] {
                             send_intent(AssetAction::SetEnvironment);
                         }});
    }
    if (material_kind(kind)) {
        items.push_back(
            {.id = "asset.instance", .label = L"Create material instance", .choose = [this, id, name] {
                 ask_asset_text(L"Create material instance", name + L" Instance", [this, id](std::wstring value) {
                     send_asset(
                         {.action = AssetAction::Create, .reference = id, .kind = AssetKind::MaterialInstance, .value = std::move(value)});
                 });
             }});
    }
    auto const prompt_value = [this, id](AssetAction action, std::wstring title, std::wstring initial) {
        ask_asset_text(std::move(title), std::move(initial),
                       [this, id, action](std::wstring value) { send_asset({.action = action, .asset = id, .value = std::move(value)}); });
    };
    items.push_back({.id = "asset.duplicate", .label = L"Duplicate", .choose = [prompt_value, name] {
                         prompt_value(AssetAction::Duplicate, L"Duplicate asset", name + L" Copy");
                     }});
    items.push_back({.id = "asset.rename", .label = L"Rename", .choose = [prompt_value, name] {
                         prompt_value(AssetAction::Rename, L"Rename asset", name);
                     }});
    items.push_back({.id = "asset.move", .label = L"Move to folder", .choose = [prompt_value, folder] {
                         prompt_value(AssetAction::Move, L"Project folder (blank for root)", folder);
                     }});
    if (!record.source.empty()) {
        items.push_back({.id = "asset.reimport",
                         .label = L"Reimport",
                         .choose = [send_intent] { send_intent(AssetAction::Reimport); },
                         .enabled = !assets_busy});
        items.push_back({.id = "asset.relink",
                         .label = L"Relink source",
                         .choose = [send_intent] { send_intent(AssetAction::Relink); },
                         .enabled = !assets_busy});
    }
    items.push_back(
        {.id = "asset.references", .label = L"Find references", .choose = [send_intent] { send_intent(AssetAction::FindReferences); }});
    items.push_back({.id = "asset.delete", .label = L"Delete asset", .choose = [this, name, send_intent] {
                         auto& prompt = modal.emplace();
                         prompt.title = L"Delete asset";
                         prompt.message = std::format(L"Delete \"{}\" from the project?", name);
                         prompt.confirm_button = L"Delete";
                         prompt.respond = [send_intent](unsigned const choice) {
                             if (!choice) {
                                 send_intent(AssetAction::Delete);
                             }
                         };
                         request();
                     }});
    open_menu("menu.asset.actions", at, std::move(items));
}

void Workspace::State::build_native_assets(Item& root, Box b) {
    auto&                dock = region(root, "dock.content", Role::Panel, b, L"Content");
    bool const           docked_below = layout.content_dock == DockSide::Bottom;
    bool const           grid = asset_grid.value_or(docked_below);
    float const          toolbar_y = docked_below ? 7.F : 35.F;
    bool const           sidebar = b.width >= 560.0F && b.height - toolbar_y >= 155.0F;
    float const          sidebar_width = sidebar ? 130.F : 0.0F;
    float const          start = sidebar_width + 9.0F;
    constexpr std::array categories{L"All files", L"Meshes", L"Materials", L"Textures", L"Compositions", L"Levels"};
    constexpr std::array category_icons{Icon::Folder, Icon::Box, Icon::Material, Icon::Image, Icon::Hierarchy, Icon::Log};
    auto const           select_category = [this](unsigned index) {
        native_asset_filter = static_cast<AssetFilter>(index);
        assets_y = 0.0F;
        request();
    };
    if (!docked_below) {
        label(dock, "content.title", {.x = 9.0F, .y = 3.0F, .width = b.width - 20.0F, .height = 28.0F}, L"Project assets", text, true);
    }

    float      search_y = toolbar_y;
    auto const current_filter = static_cast<unsigned>(native_asset_filter);
    if (sidebar) {
        auto& groups = region(dock, "content.asset_categories", Role::TabList,
                              {.x = 7.0F, .y = toolbar_y, .width = sidebar_width - 6.0F, .height = b.height - toolbar_y - 7.0F},
                              L"Asset types", header);
        for (unsigned i = 0U; i < categories.size(); ++i) {
            auto& tab = button(
                groups, key("content.asset_type", i),
                {.x = 4.0F, .y = 3.0F + static_cast<float>(i * 21U), .width = sidebar_width - 14.0F, .height = 21.0F}, categories[i],
                [select_category, i] { select_category(i); }, true, current_filter == i, Role::Tab);
            style_button(tab, category_icons[i], current_filter == i, false, true);
        }
    } else {
        style_button(
            button(dock, "content.asset_types", {.x = start, .y = toolbar_y, .width = b.width - start - 10.0F, .height = 25.0F},
                   categories[current_filter],
                   [this, b, toolbar_y, select_category, categories] {
                       std::vector<MenuItem> items;
                       for (unsigned i = 0U; i < categories.size(); ++i) {
                           items.push_back({.id = key("content.asset_type", i), .label = categories[i], .choose = [select_category, i] {
                                                select_category(i);
                                            }});
                       }
                       open_menu("menu.content.asset_types",
                                 {.x = b.x + 9.0F, .y = b.y + toolbar_y, .width = b.width - 19.0F, .height = 25.0F}, std::move(items));
                   }),
            Icon::Folder, false, false, true, true);
        search_y += 31.0F;
    }
    constexpr float control_width = 28.0F;
    float const     controls_x = b.width - 10.0F - control_width * 4.0F;
    edit_field(
        dock, "content.asset_search", {.x = start, .y = search_y, .width = controls_x - start - 5.0F, .height = 25.0F},
        L"Search project assets", asset_search,
        [this](std::wstring value) {
            asset_search = std::move(value);
            assets_y = 0.0F;
            request();
        },
        true, true);
    auto const tool = [&](std::string id, std::wstring name, unsigned const index, Icon icon, std::function<void()> act,
                          bool const active = false) {
        auto& widget = button(dock, std::move(id),
                              {.x = controls_x + static_cast<float>(index) * control_width, .y = search_y, .width = 26.0F, .height = 25.0F},
                              std::move(name), std::move(act), true, active);
        style_button(widget, icon, active, true, true);
    };
    tool("content.asset_create", L"Create or import asset", 0U, Icon::Plus, [this, b, controls_x, search_y] {
        auto const entity = object ? object->id : 0ULL;
        auto const create = [this, entity](AssetKind kind, std::wstring name) {
            ask_asset_text(L"Create " + std::wstring(kind_label(kind)), std::move(name), [this, kind, entity](std::wstring value) {
                send_asset({.action = AssetAction::Create, .kind = kind, .value = std::move(value), .entity = entity});
            });
        };
        std::vector<MenuItem> items{
            {.id = "content.asset_new.material",
             .label = L"New material",
             .choose = [create] { create(AssetKind::Material, L"Material"); }},
            {.id = "content.asset_new.composition",
             .label = L"Composition from selected hierarchy",
             .choose = [create] { create(AssetKind::Composition, L"Composition"); },
             .enabled = entity != 0ULL},
            {.id = "content.import",
             .label = L"Import asset",
             .enabled = !assets_busy,
             .children = {{.id = "content.asset_import.mesh",
                           .label = L"glTF / GLB",
                           .choose = [this] { send_asset({.action = AssetAction::Import}); }},
                          {.id = "content.asset_import.image",
                           .label = L"Texture",
                           .choose = [this] { send_asset({.action = AssetAction::Import, .kind = AssetKind::Texture2D}); }},
                          {.id = "content.asset_import.hdr",
                           .label = L"Environment map",
                           .choose = [this] { send_asset({.action = AssetAction::Import, .kind = AssetKind::EnvironmentTexture}); }}}},
            {.id = "content.import_managed",
             .label = L"Import with managed source",
             .enabled = project_open && !assets_busy,
             .children =
                 {{.id = "content.asset_import.managed_mesh",
                   .label = L"glTF / GLB",
                   .choose = [this] { send_asset({.action = AssetAction::Import, .managed_source = true}); }},
                  {.id = "content.asset_import.managed_image",
                   .label = L"Texture",
                   .choose = [this] { send_asset({.action = AssetAction::Import, .kind = AssetKind::Texture2D, .managed_source = true}); }},
                  {.id = "content.asset_import.managed_hdr",
                   .label = L"Environment map",
                   .choose =
                       [this] {
                           send_asset({.action = AssetAction::Import, .kind = AssetKind::EnvironmentTexture, .managed_source = true});
                       }}}},
        };
        open_menu("menu.content.asset_create", {.x = b.x + controls_x, .y = b.y + search_y, .width = 26.0F, .height = 25.0F},
                  std::move(items));
    });
    tool("content.asset_save", L"Save project assets", 1U, Icon::Save, [this] { send_asset({.action = AssetAction::Save}); });
    tool(
        "content.asset_grid", L"Grid view", 2U, Icon::Grid,
        [this] {
            asset_grid = true;
            assets_y = 0.0F;
            request();
        },
        grid);
    tool(
        "content.asset_list", L"List view", 3U, Icon::List,
        [this] {
            asset_grid = false;
            assets_y = 0.0F;
            request();
        },
        !grid);

    if (!content_mounts.empty()) {
        build_content_entries(
            dock, b,
            {.x = start, .y = search_y + 31.0F, .width = b.width - start - 15.0F, .height = std::max(0.0F, b.height - search_y - 38.0F)},
            grid);
        return;
    }

    if (native_asset_filter == AssetFilter::Levels) {
        Box const area{
            .x = start, .y = search_y + 31.0F, .width = b.width - start - 15.0F, .height = std::max(0.F, b.height - search_y - 38.0F)};
        std::vector<scene::NativeLevelEntry const*> matching;
        for (auto const& entry : project_levels) {
            if (matches(wide(entry.metadata.name), asset_search)) {
                matching.push_back(&entry);
            }
        }
        constexpr float row = 28.0F;
        auto const      content_height = static_cast<float>(matching.size()) * row;
        auto&           list = scroll(dock, "content.levels", area, L"Project levels", assets_y, content_height);
        if (matching.empty()) {
            label(list, "content.levels.empty", {.x = 4.0F, .y = 0.0F, .width = area.width - 8.0F, .height = row}, L"No matching levels",
                  muted);
        }
        for (std::size_t i = 0ULL; i < matching.size(); ++i) {
            auto const& entry = *matching[i];
            auto&       open = button(
                list, "content.level." + assets::asset_id_string(entry.metadata.id),
                {.x = 0.0F, .y = static_cast<float>(i) * row - assets_y, .width = area.width - 5.0F, .height = row - 2.0F},
                wide(entry.metadata.name), [this, id = entry.metadata.id] { send_asset({.action = AssetAction::OpenLevel, .asset = id}); },
                true, entry.path == active_scene);
            style_button(open, Icon::Log, entry.path == active_scene, false, true);
        }
        return;
    }

    auto const fits_filter = [&](AssetKind kind) {
        switch (native_asset_filter) {
            case AssetFilter::All:
                return true;
            case AssetFilter::Meshes:
                return kind == AssetKind::StaticMesh;
            case AssetFilter::Materials:
                return material_kind(kind);
            case AssetFilter::Textures:
                return kind == AssetKind::Texture2D || kind == AssetKind::EnvironmentTexture;
            case AssetFilter::Compositions:
                return kind == AssetKind::Composition;
            case AssetFilter::Levels:
                return false;
        }
        return false;
    };
    std::vector<AssetRecord const*> matching;
    for (auto const& record : native_assets.records()) {
        if (fits_filter(record.kind()) &&
            (matches(wide(record.name), asset_search) || matches(record.folder.generic_wstring(), asset_search) ||
             matches(kind_label(record.kind()), asset_search))) {
            matching.push_back(&record);
        }
    }
    std::ranges::sort(matching, [](AssetRecord const* left, AssetRecord const* right) {
        if (left->folder != right->folder) {
            return left->folder < right->folder;
        }
        return left->name < right->name;
    });
    Box const area{
        .x = start, .y = search_y + 31.0F, .width = b.width - start - 15.0F, .height = std::max(0.F, b.height - search_y - 38.0F)};
    auto const  columns = grid ? std::max(1U, static_cast<unsigned>(std::max(0.F, area.width) / 132.0F)) : 1U;
    float const row = grid ? 89.F : 28.F;
    auto const  rows = (matching.size() + columns - 1ULL) / columns;
    auto const  extent = static_cast<float>(rows) * row;
    auto&       list = scroll(dock, "content.native_assets", area, L"Project assets", assets_y, extent);
    list.role = grid ? Role::Grid : Role::Tree;
    if (matching.empty()) {
        label(list, "content.native_assets.empty", {.x = 4.0F, .y = 3.0F, .width = area.width - 8.0F, .height = 28.0F},
              native_assets.records().empty() ? L"Create or import an asset." : L"No matching assets", muted);
    }
    auto const  range = visible_items(rows, row, assets_y, area.height);
    float const cell = area.width / static_cast<float>(columns);
    for (std::size_t i = range.begin * columns; i < std::min(matching.size(), range.end * columns); ++i) {
        auto const& record = *matching[i];
        auto const  id = record.id;
        auto const  kind = record.kind();
        bool const  selected_asset = id == active_asset;
        auto const  column = i % columns;
        auto const  line = i / columns;
        Box const   tile{.x = static_cast<float>(column) * cell,
                         .y = static_cast<float>(line) * row - assets_y,
                         .width = cell - 5.0F,
                         .height = row - 5.0F};
        auto&       widget = button(
            list, "content.asset." + assets::asset_id_string(id), tile, wide(record.name), [this, id] { inspect_asset(id); }, true,
            selected_asset, grid ? Role::GridItem : Role::TreeItem);
        widget.value = std::wstring(kind_label(record.kind()));
        auto original = widget.on_input;
        widget.on_input = [this, id, kind, original = std::move(original)](Item& self, InputEvent const& event) {
            if (event.type == InputType::PointerDown && event.button == PointerButton::Right) {
                inspect_asset(id);
                if (auto const* current = native_assets.find(id)) {
                    open_asset_actions(*current, self.bounds);
                }
                return InputReply::Handled;
            }
            if (event.type == InputType::PointerDown && event.button == PointerButton::Left && event.clicks > 1U) {
                if (placeable_kind(kind)) {
                    send_asset({.action = AssetAction::Place, .asset = id});
                }
            }
            return original(self, event);
        };
        if (auto const preview = asset_preview(id); grid && !preview.diagnostic.empty()) {
            tooltips[widget.id] = wide(preview.diagnostic);
        }
        auto const icon = material_kind(kind)              ? Icon::Material
                          : kind == AssetKind::StaticMesh  ? Icon::Box
                          : kind == AssetKind::Composition ? Icon::Hierarchy
                                                           : Icon::Image;
        widget.on_paint = [this, grid, selected_asset, icon, id](Item const& item, DrawList& out) {
            auto const tile = item.bounds;
            if (grid || selected_asset || item.hovered || item.focused) {
                out.rectangle(tile, selected_asset || item.hovered ? selected : header, 7.0F,
                              selected_asset || item.focused ? accent : border);
            }
            if (grid) {
                Box const thumb{.x = tile.x + tile.width * .5F - 24.0F, .y = tile.y + 5.0F, .width = 48.0F, .height = 44.0F};
                paint_asset_preview(out, thumb, id, icon, 24.F);
                caption(out, {.x = tile.x + 8.0F, .y = tile.y + 47.0F, .width = tile.width - 16.0F, .height = 20.0F}, item.label);
                caption(out, {.x = tile.x + 8.0F, .y = tile.y + 65.0F, .width = tile.width - 16.0F, .height = 16.0F}, item.value, muted);
            } else {
                draw_icon(out, {.x = tile.x + 4.0F, .y = tile.y, .width = 24.0F, .height = tile.height}, icon, muted, 15.0F);
                caption(out, {.x = tile.x + 35.0F, .y = tile.y, .width = tile.width * .65F - 40.0F, .height = tile.height}, item.label);
                caption(out, {.x = tile.x + tile.width * .65F, .y = tile.y, .width = tile.width * .35F - 7.0F, .height = tile.height},
                        item.value, muted);
            }
        };
    }
    scrollbar(dock, "content.native_assets.scroll", {.x = b.width - 11.0F, .y = area.y, .width = 9.0F, .height = area.height}, assets_y,
              extent);
}

void Workspace::State::build_add_component(Item& parent, Box area, scene::SceneObject const& selected_object) {
    auto&       card = region(parent, "details.components", Role::Group, area, L"Add component", header);
    auto const  entity = selected_object.id;
    auto const& components = selected_object.components;
    label(card, "details.components.title", {.x = 7.0F, .y = 2.0F, .width = area.width - 43.0F, .height = 26.0F}, L"Add component", text,
          true);
    style_button(button(card, "details.components.add", {.x = area.width - 32.0F, .y = 2.0F, .width = 26.0F, .height = 26.0F},
                        L"Add component",
                        [this, entity, components] {
                            auto const* anchor = tree.find("details.components.add");
                            if (!anchor) {
                                return;
                            }
                            auto const mesh_asset = [](AssetRecord const& record) { return record.kind() == AssetKind::StaticMesh; };
                            bool const have_mesh = std::ranges::any_of(native_assets.records(), mesh_asset);
                            std::vector<MenuItem> items;
                            items.reserve(scene::component_descriptors.size());
                            for (auto const& descriptor : scene::component_descriptors) {
                                auto const family = descriptor.family;
                                auto const send = [this, entity, key = descriptor.key](AssetId                     reference = {},
                                                                                       std::optional<std::wstring> value = std::nullopt) {
                                    send_asset({.action = AssetAction::AddComponent,
                                                .reference = reference,
                                                .property = std::string(key),
                                                .value = std::move(value),
                                                .entity = entity});
                                };
                                items.push_back({.id = "component.add." + std::string(descriptor.key),
                                                 .label = wide(descriptor.label),
                                                 .choose =
                                                     [this, family, mesh_asset, send] {
                                                         if (family == scene::ComponentFamily::StaticMesh) {
                                                             open_asset_choices("menu.entity.mesh_asset", "details.components.add",
                                                                                mesh_asset, [send](AssetId mesh) { send(mesh); });
                                                         } else if (family == scene::ComponentFamily::Script) {
                                                             ask_asset_text(L"Script source path", {},
                                                                            [send](std::wstring value) { send({}, std::move(value)); });
                                                         } else {
                                                             send();
                                                         }
                                                     },
                                                 .enabled = !scene::has_component(components, family) &&
                                                            (family != scene::ComponentFamily::StaticMesh || have_mesh)});
                            }
                            open_menu("menu.entity.add_component", anchor->bounds, std::move(items));
                        }),
                 Icon::Plus, false, true, true);
}

void Workspace::State::build_mesh_slots(Item& parent, Box area, scene::SceneObject const& selected_object) {
    auto const& component = *selected_object.components.static_mesh;
    auto const* record = native_assets.find(component.mesh);
    if (!record) {
        return;
    }
    auto const* mesh = record->get<assets::StaticMeshAsset>();
    if (!mesh) {
        return;
    }
    auto const mesh_id = component.mesh;
    auto const entity = selected_object.id;
    auto&      slots = region(parent, "details.mesh_component", Role::Group, area, L"Static Mesh Component", header);
    style_button(button(
                     slots, "details.mesh_component.open", {.x = 4.0F, .y = 2.0F, .width = area.width - 8.0F, .height = 26.0F},
                     wide(record->name), [this, mesh_id] { inspect_asset(mesh_id); }, true, false, Role::Button, L"Inspect mesh asset"),
                 Icon::Box, false, false, true);
    for (unsigned i = 0U; i < mesh->slots.size(); ++i) {
        auto const& slot = mesh->slots[i];
        auto const  current = std::ranges::find(component.materials, slot.identifier(), &scene::MaterialSlotOverride::slot);
        bool const  inherited = current == component.materials.end();
        auto const  material = inherited ? slot.material : current->material;
        float const y = 29.0F + static_cast<float>(i) * 28.0F;
        auto const  field_id = key("details.mesh_component.material", i);
        auto const  assign = [this, i, entity, slot_id = slot.identifier()](AssetId reference) {
            send_asset({.action = AssetAction::AssignMaterial,
                        .asset = reference,
                        .reference = reference,
                        .property = slot_id,
                        .slot = i,
                        .entity = entity});
        };
        asset_drop_targets.push_back({field_id, material_kind, assign});
        label(slots, field_id + ".label", {.x = 6.0F, .y = y, .width = area.width * .42F - 10.0F, .height = 24.0F}, wide(slot.name));
        auto& choose = button(
            slots, field_id, {.x = area.width * .42f, .y = y, .width = area.width * .58f - 6.0F, .height = 24.0F},
            asset_name(native_assets, material, L"Default material"),
            [this, field_id, entity, material, slot_id = slot.identifier(), assign] {
                open_asset_choices("menu.details.mesh_material", field_id,
                                   [](AssetRecord const& candidate) { return material_kind(candidate.kind()); }, assign,
                                   {{.id = "asset.choice.inspect_material",
                                     .label = L"Open assigned material",
                                     .choose = [this, material] { inspect_asset(material); },
                                     .enabled = static_cast<bool>(material)},
                                    {.id = "asset.choice.create_slot_instance",
                                     .label = L"Create and assign Material Instance",
                                     .choose =
                                         [this, entity, slot_id, material] {
                                             ask_asset_text(L"Create Material Instance",
                                                            asset_name(native_assets, material, L"Material") + L" Instance",
                                                            [this, entity, slot_id, material](std::wstring name) {
                                                                send_asset({.action = AssetAction::CreateSlotInstance,
                                                                            .asset = material,
                                                                            .property = slot_id,
                                                                            .value = std::move(name),
                                                                            .entity = entity});
                                                            });
                                         },
                                     .enabled = static_cast<bool>(material)},
                                    {.id = "asset.choice.mesh_default", .label = L"Use mesh default", .choose = [assign] { assign({}); }}});
            },
            true, false, Role::Button, inherited ? L"Inherits slot material from the mesh" : L"Entity material override");
        style_button(choose, Icon::None, false, false, false, true);
    }
    float y = 29.0F + static_cast<float>(mesh->slots.size()) * 28.0F;
    for (auto const& property : scene::static_mesh_properties) {
        bool const current = component.*property.field;
        style_button(button(
                         slots, "details." + std::string(property.key), {.x = 4.0F, .y = y, .width = area.width - 8.0F, .height = 26.0F},
                         wide(property.label),
                         [this, entity, key = property.key, current] {
                             send_asset({.action = AssetAction::SetEntityProperty,
                                         .property = std::string(key),
                                         .value = current ? L"false" : L"true",
                                         .entity = entity});
                         },
                         true, current, Role::Toggle, current ? L"On" : L"Off"),
                     Icon::Check, current, false, true);
        y += 28.0F;
    }
}

void Workspace::State::build_asset_document_tabs(Item& root, Box b) {
    auto& tabs = region(root, "asset_documents.tabs", Role::TabList, b, L"Asset documents", header);
    style_button(button(
                     tabs, "asset_documents.level", {.x = 4.F, .y = 3.F, .width = 76.F, .height = 26.F}, L"Level",
                     [this] {
                         active_asset_document = {};
                         commit_edit(false);
                         pending_viewport_focus = true;
                         request();
                     },
                     true, !active_asset_document, Role::Tab),
                 Icon::Hierarchy, !active_asset_document, false, true);
    float      x = 86.F;
    auto const cell_width = std::clamp((b.width - x - 34.F) / static_cast<float>(asset_documents.size()), 74.F, 170.F);
    for (auto const id : asset_documents) {
        if (x + cell_width > b.width - 31.F) {
            break;
        }
        auto const name = asset_name(native_assets, id, L"Asset");
        auto const key = "asset_document." + assets::asset_id_string(id);
        bool const selected = active_asset_document == id;
        style_button(button(
                         tabs, key, {.x = x, .y = 3.F, .width = cell_width - 22.F, .height = 26.F}, name,
                         [this, id] {
                             commit_edit(false);
                             active_asset_document = id;
                             request();
                         },
                         true, selected, Role::Tab),
                     Icon::None, selected, false, true);
        style_button(button(tabs, key + ".close", {.x = x + cell_width - 21.F, .y = 3.F, .width = 20.F, .height = 26.F},
                            L"Close " + name + L" tab",
                            [this, id] {
                                commit_edit(false);
                                static_cast<void>(std::erase(asset_documents, id));
                                if (active_asset_document == id) {
                                    active_asset_document = asset_documents.empty() ? AssetId{} : asset_documents.back();
                                }
                                request();
                            }),
                     Icon::Close, false, true, true);
        x += cell_width;
    }
    style_button(button(tabs, "asset_documents.choose", {.x = b.width - 29.F, .y = 3.F, .width = 25.F, .height = 26.F},
                        L"Open asset documents",
                        [this] {
                            auto const* anchor = tree.find("asset_documents.choose");
                            if (!anchor) {
                                return;
                            }
                            std::vector<MenuItem> choices;
                            for (auto const id : asset_documents) {
                                choices.push_back({.id = "asset_documents.choose." + assets::asset_id_string(id),
                                                   .label = asset_name(native_assets, id, L"Asset"),
                                                   .choose = [this, id] {
                                                       active_asset_document = id;
                                                       request();
                                                   }});
                            }
                            open_menu("menu.asset_documents", anchor->bounds, std::move(choices), true);
                        }),
                 Icon::More, false, true, true);
}

void Workspace::State::build_asset_document(Item& root, Box b, AssetId asset, bool const detached) {
    auto const* record = native_assets.find(asset);
    if (!record || b.width <= 0.F || b.height <= 64.F) {
        return;
    }
    auto&      document = region(root, "asset_document", Role::Panel, b, L"Asset editor");
    auto const right_controls = b.width - 127.F;
    style_button(button(document, "asset_document.host", {.x = right_controls, .y = 5.F, .width = 120.F, .height = 26.F},
                        detached ? L"Dock in workspace" : L"Detach to window",
                        [this, asset, detached] {
                            commit_edit(false);
                            send_asset(
                                {.action = detached ? AssetAction::DockAssetDocument : AssetAction::DetachAssetDocument, .asset = asset});
                        }),
                 Icon::Layout, false, false, true);
    style_button(button(document, "asset_document.save", {.x = 7.F, .y = 5.F, .width = 75.F, .height = 26.F}, L"Save",
                        [this] { send_asset({.action = AssetAction::Save}); }),
                 Icon::Save);
    style_button(button(
                     document, "asset_document.undo", {.x = 85.F, .y = 5.F, .width = 29.F, .height = 26.F}, L"Undo",
                     [this] { send({.action = Action::Undo}); }, can_undo),
                 Icon::Undo, false, true, true);
    style_button(button(
                     document, "asset_document.redo", {.x = 115.F, .y = 5.F, .width = 29.F, .height = 26.F}, L"Redo",
                     [this] { send({.action = Action::Redo}); }, can_redo),
                 Icon::Redo, false, true, true);
    auto const body_top = 37.F;
    auto const status_height = detached && !status.empty() ? 25.F : 0.F;
    auto const body_height = b.height - body_top - 7.F - status_height;
    auto const preview_width = b.width >= 620.F ? std::clamp(b.width * .48F, 255.F, 560.F) : 0.F;
    if (preview_width > 0.F) {
        auto       item = node("asset_document.preview", Role::Image,
                               {.x = 7.F, .y = body_top, .width = preview_width - 14.F, .height = body_height}, L"Asset preview");
        auto const status = asset_preview(asset);
        item.value = preview_value(status);
        if (!status.diagnostic.empty()) {
            tooltips[item.id] = item.value;
        }
        item.on_paint = [this, asset, kind = record->kind()](Item const& self, DrawList& out) {
            auto const bounds = self.bounds;
            surface(out, bounds, canvas, true);
            auto const icon = material_kind(kind) ? Icon::Material : kind == AssetKind::Texture2D ? Icon::Image : Icon::Box;
            paint_asset_preview(out, {.x = bounds.x + 4.F, .y = bounds.y + 4.F, .width = bounds.width - 8.F, .height = bounds.height - 8.F},
                                asset, icon, 34.F);
        };
        document.add(std::move(item));
    }
    if (status_height > 0.F) {
        label(document, "asset_document.status",
              {.x = 8.F, .y = b.height - status_height, .width = b.width - 16.F, .height = status_height}, status, muted);
    }
    build_asset_inspector(
        document, {.x = preview_width + 6.F, .y = body_top, .width = b.width - preview_width - 12.F, .height = body_height}, asset, true);
}

void Workspace::State::build_asset_inspector(Item& root, Box b) { build_asset_inspector(root, b, active_asset, false); }

void Workspace::State::build_asset_inspector(Item& root, Box b, AssetId asset, bool const document) {
    auto const* record = native_assets.find(asset);
    if (!record) {
        return;
    }
    auto const id = record->id;
    auto&      dock = region(root, "dock.asset_inspector", Role::Panel, b, L"Asset inspector");
    label(dock, "asset_inspector.title", {.x = 11.0F, .y = 4.0F, .width = b.width - 141.0F, .height = 28.0F}, L"Asset", text, true);
    if (!document) {
        style_button(button(dock, "asset_inspector.entity", {.x = b.width - 153.0F, .y = 5.0F, .width = 25.0F, .height = 25.0F}, L"Entity",
                            [this] {
                                page = Panel::Inspector;
                                request();
                            }),
                     Icon::Hierarchy, false, true, true);
        style_button(button(dock, "asset_inspector.open", {.x = b.width - 122.0F, .y = 5.0F, .width = 80.0F, .height = 25.0F}, L"Open",
                            [this, id] { send_asset({.action = AssetAction::OpenAssetDocument, .asset = id}); }),
                     Icon::List, false, false, true);
    }
    style_button(button(dock, "asset_inspector.actions", {.x = b.width - 38.0F, .y = 5.0F, .width = 27.0F, .height = 25.0F},
                        L"Asset actions",
                        [this, id] {
                            auto const* current = native_assets.find(id);
                            auto const* anchor = tree.find("asset_inspector.actions");
                            if (current && anchor) {
                                open_asset_actions(*current, anchor->bounds);
                            }
                        }),
                 Icon::More, false, true, true);

    auto const            kind = record->kind();
    bool const            material = material_kind(kind);
    assets::MaterialAsset authored;
    try {
        static_cast<void>(record->payload_data());
        if (material) {
            authored = native_assets.resolve_authored_material(id);
        }
    } catch (std::exception const& error) {
        auto const detail = wide(error.what());
        label(dock, "asset_inspector.unavailable", {.x = 11.0F, .y = 42.0F, .width = b.width - 22.0F, .height = 24.0F},
              L"Asset payload unavailable", warning, true);
        label(dock, "asset_inspector.load_error", {.x = 11.0F, .y = 72.0F, .width = b.width - 22.0F, .height = 24.0F}, detail, muted);
        tooltips["asset_inspector.load_error"] = detail;
        return;
    }
    auto const*     mesh = record->get<assets::StaticMeshAsset>();
    auto const*     instance = record->get<assets::MaterialInstanceAsset>();
    auto const*     image = record->get<assets::Texture2DAsset>();
    auto const*     environment_asset = record->get<assets::EnvironmentTextureAsset>();
    auto const*     composition = record->get<assets::CompositionAsset>();
    auto const      record_name = wide(record->name);
    auto const      kind_text = std::wstring(kind_label(record->kind()));
    Box const       area{.x = 9.0F, .y = 37.0F, .width = b.width - 22.0F, .height = std::max(0.f, b.height - 44.0F)};
    constexpr float row = 28.0F;
    auto&           view = asset_views[id];
    using MaterialProperty = scene::MaterialProperty;
    constexpr auto       first_binding = static_cast<unsigned>(MaterialProperty::BaseColorTexture);
    constexpr std::array binding_properties{MaterialProperty::BaseColor,
                                            MaterialProperty::Metallic,
                                            MaterialProperty::NormalScale,
                                            MaterialProperty::OcclusionStrength,
                                            MaterialProperty::Emission,
                                            MaterialProperty::SpecularFactor,
                                            MaterialProperty::SpecularColor,
                                            MaterialProperty::Coat,
                                            MaterialProperty::CoatRoughness,
                                            MaterialProperty::CoatNormalScale,
                                            MaterialProperty::SheenColor,
                                            MaterialProperty::SheenRoughness,
                                            MaterialProperty::Transmission,
                                            MaterialProperty::Thickness,
                                            MaterialProperty::DiffuseTransmission,
                                            MaterialProperty::DiffuseTransmissionColor};
    static_assert(binding_properties.size() == scene::material_texture_count);
    auto const section_for = [](unsigned const index) {
        if (index <= static_cast<unsigned>(scene::MaterialProperty::DoubleSided) ||
            index == static_cast<unsigned>(scene::MaterialProperty::Unlit)) {
            return 0U;
        }
        return 1U;
    };
    auto const            dependencies = record->dependencies();
    bool const            can_act = placeable_kind(kind) || environment_asset;
    float                 extent = 71.0F + row * (2.f + (!record->source.empty() ? 1.f : 0.f) + (can_act ? 1.f : 0.f));
    std::vector<unsigned> material_order;
    if (mesh) {
        extent += row * (4.f + (mesh->collision == assets::SharedCollision::Bounds ? 1.f : 0.f) + static_cast<float>(mesh->slots.size()));
    }
    if (material) {
        extent += row * (3.f + (instance ? 1.f : 0.f));
        for (unsigned i = 0U; i < first_binding; ++i) {
            material_order.push_back(i);
            if (view.sections[section_for(i)]) {
                extent += row;
            }
            for (unsigned binding = 0U; binding < binding_properties.size(); ++binding) {
                if (binding_properties[binding] == static_cast<MaterialProperty>(i)) {
                    material_order.push_back(first_binding + binding);
                    if (view.sections[section_for(i)]) {
                        extent += 39.0F;
                    }
                }
            }
        }
    }
    if (image) {
        extent += row * 5;
    }
    if (environment_asset || composition) {
        extent += row;
    }
    if (document && composition) {
        auto const& payload = record->payload_data();
        if (!view.composition_graph || view.composition_source.lock() != payload) {
            view.composition_graph = scene::decode_native_graph(composition->graph);
            view.composition_source = payload;
        }
        if (!view.composition_graph->objects.empty()) {
            extent += row * 5.F;
        }
    }
    if (!dependencies.empty()) {
        extent += row * static_cast<float>(dependencies.size() + 1ULL);
    }

    auto&       list = scroll(dock, "asset_inspector.properties", area, L"Asset properties", view.y, extent);
    float       y = -view.y;
    float const w = area.width - 7;
    auto&       card =
        region(list, "asset_inspector.identity", Role::Group, {.x = 0.0F, .y = y, .width = w, .height = 64.0F}, record_name, header);
    auto visual =
        node("asset_inspector.preview", Role::Image, {.x = 6.0F, .y = 6.0F, .width = 51.0F, .height = 51.0F}, kind_text + L" preview");
    auto const status = asset_preview(id);
    visual.value = preview_value(status);
    if (!status.diagnostic.empty()) {
        tooltips[visual.id] = visual.value;
    }
    visual.on_paint = [this, id, kind](Item const& item, DrawList& out) {
        auto const b = item.bounds;
        auto const glyph = material_kind(kind)              ? Icon::Material
                           : kind == AssetKind::StaticMesh  ? Icon::Box
                           : kind == AssetKind::Composition ? Icon::Hierarchy
                                                            : Icon::Image;
        surface(out, b, panel, true);
        paint_asset_preview(out, b, id, glyph, 25.F);
    };
    card.add(std::move(visual));
    label(card, "asset_inspector.name", {.x = 65.0F, .y = 7.0F, .width = w - 73.0F, .height = 26.0F}, record_name, text, true);
    label(card, "asset_inspector.kind", {.x = 65.0F, .y = 35.0F, .width = w - 73.0F, .height = 21.0F}, kind_text, muted);
    y += 71.0F;
    auto const readout = [&](std::string key, std::wstring title, std::wstring value) {
        label(list, key + ".title", {.x = 5.0F, .y = y, .width = w * .43f - 8.0F, .height = 25.0F}, std::move(title));
        auto const& entry =
            label(list, std::move(key), {.x = w * .43f, .y = y, .width = w * .57f - 4.0F, .height = 25.0F}, std::move(value), muted);
        tooltips[entry.id] = entry.label;
        y += row;
    };
    readout("asset_inspector.folder", L"Folder", record->folder.empty() ? L"Project root" : record->folder.generic_wstring());
    if (!record->source.empty()) {
        readout("asset_inspector.source", L"Import source", record->source.filename().wstring());
        tooltips["asset_inspector.source"] = record->source.wstring();
    }
    if (can_act) {
        auto const action = environment_asset ? AssetAction::SetEnvironment : AssetAction::Place;
        style_button(button(list, "asset_inspector.primary", {.x = 0.0F, .y = y, .width = w, .height = 25.0F},
                            environment_asset ? L"Use as level environment"
                            : composition     ? L"Place editable copy"
                                              : L"Place in level",
                            [this, action, id] { send_asset({.action = action, .asset = id}); }),
                     Icon::Plus);
        y += row;
    }
    style_button(button(list, "asset_inspector.references", {.x = 0.0F, .y = y, .width = w, .height = 25.0F}, L"Find references",
                        [this, id] { send_asset({.action = AssetAction::FindReferences, .asset = id}); }),
                 Icon::Link, false, false, true);
    y += row;

    if (mesh) {
        std::size_t triangles = 0;
        for (auto const& primitive : mesh->primitives) {
            if (primitive.mesh) {
                triangles += primitive.mesh->indices.size() / 3ULL;
            }
        }
        readout("asset_inspector.triangles", L"Triangles", std::to_wstring(triangles));
        static constexpr std::array collision_modes{L"None", L"Mesh bounds", L"Mesh triangles"};
        label(list, "asset_inspector.collision.label", {.x = 4.0F, .y = y, .width = w * .40f - 8.0F, .height = 25.0F}, L"Shared collision");
        style_button(button(list, "asset_inspector.collision", {.x = w * .40F, .y = y, .width = w * .60F, .height = 25.0F},
                            collision_modes.at(static_cast<unsigned>(mesh->collision)),
                            [this, id] {
                                auto const* anchor = tree.find("asset_inspector.collision");
                                if (!anchor) {
                                    return;
                                }
                                std::vector<MenuItem> choices;
                                for (unsigned mode = 0U; mode < collision_modes.size(); ++mode) {
                                    choices.push_back({.id = key("asset.mesh.collision", mode),
                                                       .label = collision_modes[mode],
                                                       .choose = [this, id, mode] {
                                                           send_asset({.action = AssetAction::SetMeshCollision, .asset = id, .slot = mode});
                                                       }});
                                }
                                open_menu("menu.asset.mesh_collision", anchor->bounds, std::move(choices));
                            }),
                     Icon::None, false, false, false, true);
        y += row;
        button(
            list, "asset_inspector.weld_vertices", {.x = 0.0F, .y = y, .width = w, .height = 25.0F}, L"Weld identical vertices on reimport",
            [this, id, weld = mesh->weld_vertices] {
                send_asset({.action = AssetAction::SetMeshBuildSetting,
                            .asset = id,
                            .property = "geometry.weld_vertices",
                            .value = weld ? L"false" : L"true"});
            },
            !record->source.empty(), false, Role::Toggle, mesh->weld_vertices ? L"On" : L"Off");
        y += row;
        if (mesh->collision == assets::SharedCollision::Bounds) {
            label(list, "asset_inspector.collision_padding.label", {.x = 3.0F, .y = y, .width = w * .5f - 6.0F, .height = 25.0F},
                  L"Bounds padding");
            edit_field(list, "asset_inspector.collision_padding", {.x = w * .5f, .y = y, .width = w * .5f, .height = 25.0F},
                       L"Bounds padding", scene::format_distance_meters(mesh->collision_padding_m, meters), [this, id](std::wstring value) {
                           send_asset({.action = AssetAction::SetMeshBuildSetting,
                                       .asset = id,
                                       .property = "collision.bounds_padding_m",
                                       .value = std::move(value)});
                       });
            y += row;
        }
        label(list, "asset_inspector.slots", {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 25.0F}, L"Default materials", text, true);
        y += row;
        for (unsigned i = 0U; i < mesh->slots.size(); ++i) {
            auto const& slot = mesh->slots[i];
            auto const  widget_id = key("asset_inspector.slot", i);
            label(list, widget_id + ".label", {.x = 3.0F, .y = y, .width = w * .40f - 7.0F, .height = 25.0F}, wide(slot.name));
            style_button(
                button(list, widget_id, {.x = w * .40F, .y = y, .width = w * .60F, .height = 25.0F},
                       asset_name(native_assets, slot.material, L"None"),
                       [this, id, i, widget_id] {
                           auto const choose = [this, id, i](AssetId reference) {
                               send_asset({.action = AssetAction::SetMeshSlotMaterial, .asset = id, .reference = reference, .slot = i});
                           };
                           open_asset_choices("menu.asset.mesh_slot", widget_id,
                                              [](AssetRecord const& candidate) { return material_kind(candidate.kind()); }, choose,
                                              {{.id = "asset.choice.clear", .label = L"None", .choose = [choose] { choose({}); }}});
                       }),
                Icon::None, false, false, false, true);
            y += row;
        }
    }
    if (material) {
        readout("asset_inspector.shading", L"Shading model", authored.surface.unlit ? L"Unlit" : L"Standard PBR");
        if (instance) {
            style_button(
                button(list, "asset_inspector.parent", {.x = 0.0F, .y = y, .width = w, .height = 25.0F},
                       L"Parent  " + asset_name(native_assets, instance->parent, L"None"),
                       [this, id] {
                           open_asset_choices(
                               "menu.asset.parent", "asset_inspector.parent",
                               [id](AssetRecord const& candidate) { return candidate.id != id && material_kind(candidate.kind()); },
                               [this, id](AssetId reference) {
                                   send_asset({.action = AssetAction::SetMaterialParent, .asset = id, .reference = reference});
                               });
                       }),
                Icon::Link, false, false, false, true);
            y += row;
        }
        constexpr std::array section_names{L"Surface", L"Optics"};
        for (unsigned group = 0U; group < section_names.size(); ++group) {
            bool const open = view.sections[group];
            auto&      section = button(
                list, key("asset_inspector.section", group), {.x = 0.0F, .y = y, .width = w, .height = 25.0F}, section_names[group],
                [this, id, group] {
                    auto& sections = asset_views.at(id).sections;
                    sections[group] = !sections[group];
                    request();
                },
                true, false, Role::Toggle, open ? L"Expanded" : L"Collapsed");
            style_button(section, open ? Icon::ChevronDown : Icon::ChevronRight);
            y += row;
            if (!open) {
                continue;
            }
            for (auto const i : material_order) {
                bool const is_binding = i >= first_binding;
                auto const owner = is_binding ? static_cast<unsigned>(binding_properties[i - first_binding]) : i;
                if (section_for(owner) != group) {
                    continue;
                }
                auto const  property_id = static_cast<scene::MaterialProperty>(i);
                auto const& metadata = scene::material_properties[i];
                auto const  property = std::string(metadata.name);
                auto const  widget_id = "asset_inspector.material." + property;
                bool const  inherited = instance && !instance->overridden.test(i);
                auto const  value_color = inherited ? muted : instance ? accent : text;
                auto const  title =
                    std::wstring(metadata.label) + (metadata.unit == scene::MaterialPropertyUnit::Luminance ? L" (cd/m\u00b2)" : L"");
                if (is_binding) {
                    auto const binding = authored.textures.at(i - first_binding);
                    auto const apply = [this, id, property](assets::AssetTextureBinding value) {
                        send_asset({.action = AssetAction::SetMaterialTexture,
                                    .asset = id,
                                    .reference = value.texture,
                                    .property = property,
                                    .value = std::wstring{},
                                    .texture_binding = value});
                    };
                    auto const assign = [apply, binding](AssetId reference) {
                        auto value = binding;
                        value.texture = reference;
                        apply(value);
                    };
                    auto const texture_kind = [](AssetKind kind) { return kind == AssetKind::Texture2D; };
                    asset_drop_targets.push_back({widget_id, texture_kind, assign});
                    label(list, widget_id + ".title", {.x = 4.0F, .y = y, .width = w - 4.0F, .height = 15.0F}, title, value_color);
                    auto& select =
                        button(list, widget_id, {.x = 0.0F, .y = y + 16.0F, .width = w - 66.0F, .height = 22.0F},
                               asset_name(native_assets, binding.texture, L"Choose texture…"),
                               [this, widget_id, id, property, inherited, binding, apply, assign, texture_kind] {
                                   open_asset_choices(
                                       "menu.asset.texture", widget_id,
                                       [texture_kind](AssetRecord const& record) { return texture_kind(record.kind()); }, assign,
                                       {{.id = "asset.binding.clear",
                                         .label = L"Clear texture",
                                         .choose = [apply] { apply({}); },
                                         .enabled = static_cast<bool>(binding.texture)},
                                        {.id = "asset.binding.reset",
                                         .label = L"Reset texture binding",
                                         .choose =
                                             [this, id, property] {
                                                 send_asset({.action = AssetAction::SetMaterialTexture, .asset = id, .property = property});
                                             },
                                         .enabled = !inherited}});
                               });
                    style_button(select, Icon::Image, false, false, false, true);
                    auto const options_id = widget_id + ".sampling";
                    auto&      options = button(
                        list, options_id, {.x = w - 62.0F, .y = y + 16.0F, .width = 62.0F, .height = 22.0F},
                        L"UV " + std::to_wstring(binding.texcoord),
                        [this, options_id, binding, apply] {
                            auto const* anchor = tree.find(options_id);
                            if (!anchor) {
                                return;
                            }
                            std::vector<MenuItem> settings;
                            for (unsigned channel = 0U; channel < 2U; ++channel) {
                                auto value = binding;
                                value.texcoord = channel;
                                settings.push_back({.id = key("asset.binding.uv", channel),
                                                    .label = L"UV channel " + std::to_wstring(channel),
                                                    .choose = [apply, value] { apply(value); },
                                                    .enabled = binding.texcoord != channel});
                            }
                            constexpr std::array address_modes{L"Repeat", L"Clamp", L"Mirror"};
                            for (unsigned mode = 0U; mode < address_modes.size(); ++mode) {
                                auto const address = static_cast<assets::TextureAddress>(mode);
                                auto       u = binding;
                                u.address_u = address;
                                auto v = binding;
                                v.address_v = address;
                                settings.push_back({.id = key("asset.binding.u", mode),
                                                    .label = std::wstring(L"U wrap · ") + address_modes[mode],
                                                    .choose = [apply, u] { apply(u); },
                                                    .enabled = address != binding.address_u});
                                settings.push_back({.id = key("asset.binding.v", mode),
                                                    .label = std::wstring(L"V wrap · ") + address_modes[mode],
                                                    .choose = [apply, v] { apply(v); },
                                                    .enabled = address != binding.address_v});
                            }
                            open_menu("menu.asset.texture_sampling", anchor->bounds, std::move(settings));
                        },
                        static_cast<bool>(binding.texture));
                    style_button(options, Icon::None, false, false, false, true);
                    y += 39.0F;
                    continue;
                }
                auto const change = [this, id, property](std::optional<std::wstring> value) {
                    send_asset({.action = AssetAction::SetMaterialParameter, .asset = id, .property = property, .value = std::move(value)});
                };
                auto const  value = scene::material_property_value(authored.surface, property_id);
                float const reset_width = instance && !inherited ? 27.F : 0.f;
                float const label_width = w * .49F - 6.0F;
                Box const   row_field{.x = w * .49F, .y = y, .width = w * .51F - reset_width, .height = 25.0F};
                if (auto const* enabled = std::get_if<bool>(&value)) {
                    button(
                        list, widget_id, {.x = 0.0F, .y = y, .width = w - reset_width, .height = 25.0F}, title,
                        [change, enabled_value = *enabled] {
                            change(enabled_value ? std::optional<std::wstring>{L"false"} : std::optional<std::wstring>{L"true"});
                        },
                        true, false, Role::Toggle, *enabled ? L"On" : L"Off");
                } else if (auto const* color = std::get_if<DirectX::XMFLOAT3>(&value)) {
                    label(list, widget_id + ".title", {.x = 4.0F, .y = y, .width = label_width, .height = 25.0F}, title, value_color);
                    auto const rgb_text = std::format(L"{:.6g}, {:.6g}, {:.6g}", color->x, color->y, color->z);
                    auto&      pick = button(
                        list, widget_id, row_field, title,
                        [this, change, rgb_text, title] {
                            ask_asset_text(title + L" (linear RGB)", rgb_text,
                                           [change](std::wstring result) { change(std::move(result)); });
                        },
                        true, false, Role::Button, inherited ? L"Inherited: " + rgb_text : rgb_text);
                    pick.on_paint = [fill = display_color(*color), rgb_text](Item const& item, DrawList& out) {
                        auto const b = item.bounds;
                        surface(out, b, item.hovered ? selected : State::field, item.focused);
                        out.rectangle({.x = b.x + 4.0F, .y = b.y + 4.0F, .width = 20.0F, .height = b.height - 8.0F}, fill, 4.0F, border);
                        caption(out, {.x = b.x + 29.0F, .y = b.y, .width = b.width - 34.0F, .height = b.height}, rgb_text);
                    };
                } else if (auto const* numeric = std::get_if<float>(&value)) {
                    label(list, widget_id + ".title", {.x = 4.0F, .y = y, .width = label_width, .height = 25.0F}, title, value_color);
                    auto const value_text = metadata.unit == scene::MaterialPropertyUnit::Meters
                                                ? scene::format_distance_meters(*numeric, meters)
                                                : number(*numeric);
                    edit_field(list, widget_id, row_field, title, value_text, [change](std::wstring result) { change(std::move(result)); });
                    if (inherited) {
                        tooltips[widget_id] = L"Inherited from the parent material";
                    }
                }
                if (reset_width > 0) {
                    style_button(button(list, widget_id + ".reset", {.x = w - 25.0F, .y = y, .width = 25.0F, .height = 25.0F},
                                        L"Reset " + title, [change] { change(std::nullopt); }),
                                 Icon::Reset, false, true, true);
                }
                y += row;
            }
        }
    }
    if (image) {
        if (view.image_source.lock() != image->image || view.image_dimensions.empty()) {
            view.image_source = image->image;
            view.image_dimensions = L"Unavailable";
            view.image_width = view.image_height = 0;
            if (image->extent.width) {
                view.image_width = image->extent.width;
                view.image_height = image->extent.height;
                view.image_dimensions = std::format(L"{} \u00d7 {}", view.image_width, view.image_height);
            } else if (image->image) {
                try {
                    auto const dimensions = platform::texture_image_dimensions(image->image->encoded);
                    view.image_width = dimensions.width;
                    view.image_height = dimensions.height;
                    view.image_dimensions = std::format(L"{} \u00d7 {}", dimensions.width, dimensions.height);
                } catch (std::exception const&) {
                    // Keep other import settings inspectable even if the preview cannot be decoded.
                }
            }
        }
        readout("asset_inspector.image_dimensions", L"Resolution", view.image_dimensions);
        readout("asset_inspector.texture_size", L"Encoded size",
                image->image ? std::to_wstring(image->image->encoded.size()) + L" bytes" : L"No image");
        auto const texture_setting = [&](std::string const& key, std::wstring label_text, auto names, auto values, unsigned setting,
                                         AssetAction action) {
            label(list, key + ".label", {.x = 4.0F, .y = y, .width = w * .40f - 8.0F, .height = 25.0F}, std::move(label_text));
            style_button(button(list, key, {w * .40F, y, w * .60F, 25.0F}, names.at(setting),
                                [this, key, names, values, action, id] {
                                    std::vector<MenuItem> items;
                                    for (unsigned i = 0U; i < names.size(); ++i) {
                                        items.push_back(
                                            {State::key("asset.texture.option", i), names[i], [this, id, action, value = values[i]] {
                                                 send_asset({.action = action, .asset = id, .value = std::wstring(value)});
                                             }});
                                    }
                                    if (auto const* anchor = tree.find(key)) {
                                        open_menu("menu.asset.texture_setting", anchor->bounds, std::move(items));
                                    }
                                }),
                         Icon::None, false, false, false, true);
            y += row;
        };
        texture_setting("asset_inspector.color_space", L"Color space", std::array{L"Automatic", L"sRGB", L"Linear"},
                        std::array{L"automatic", L"srgb", L"linear"}, static_cast<unsigned>(image->color_space),
                        AssetAction::SetTextureColorSpace);
        constexpr std::array compressions{L"None (RGBA8)", L"BC1", L"BC3", L"BC5", L"BC7"};
        auto const           supports_blocks =
            view.image_width > 0U && view.image_height > 0U && view.image_width % 4U == 0U && view.image_height % 4U == 0U;
        label(list, "asset_inspector.compression.label", {.x = 4.0F, .y = y, .width = w * .40f - 8.0F, .height = 25.0F}, L"Compression");
        style_button(button(list, "asset_inspector.compression", {.x = w * .40F, .y = y, .width = w * .60F, .height = 25.0F},
                            compressions.at(static_cast<unsigned>(image->compression)),
                            [this, id, supports_blocks, color_space = image->color_space] {
                                auto const set_compression = [this, id](std::wstring value) {
                                    send_asset({.action = AssetAction::SetTextureCompression, .asset = id, .value = std::move(value)});
                                };
                                auto const* anchor = tree.find("asset_inspector.compression");
                                if (!anchor) {
                                    return;
                                }
                                bool const linear = color_space == assets::TextureColorSpace::Linear;
                                open_menu("menu.asset.texture_compression", anchor->bounds,
                                          {
                                              {.id = "asset.compression.none",
                                               .label = L"None (RGBA8)",
                                               .choose = [set_compression] { set_compression(L"none"); }},
                                              {.id = "asset.compression.bc1",
                                               .label = L"BC1",
                                               .choose = [set_compression] { set_compression(L"bc1"); },
                                               .enabled = supports_blocks,
                                               .keywords = {},
                                               .tooltip = L"Requires dimensions that are multiples of four"},
                                              {.id = "asset.compression.bc3",
                                               .label = L"BC3",
                                               .choose = [set_compression] { set_compression(L"bc3"); },
                                               .enabled = supports_blocks,
                                               .keywords = {},
                                               .tooltip = L"Requires dimensions that are multiples of four"},
                                              {.id = "asset.compression.bc5",
                                               .label = L"BC5 (linear normal maps)",
                                               .choose = [set_compression] { set_compression(L"bc5"); },
                                               .enabled = supports_blocks && linear,
                                               .keywords = {},
                                               .tooltip = L"Requires linear color space and dimensions that are multiples of four"},
                                              {.id = "asset.compression.bc7",
                                               .label = L"BC7",
                                               .choose = [set_compression] { set_compression(L"bc7"); },
                                               .enabled = supports_blocks,
                                               .keywords = {},
                                               .tooltip = L"Requires dimensions that are multiples of four"},
                                          });
                            }),
                     Icon::None, false, false, false, true);
        y += row;
        button(
            list, "asset_inspector.mipmaps", {.x = 0.0F, .y = y, .width = w, .height = 25.0F}, L"Generate mipmaps",
            [this, id, next = !image->generate_mips] {
                send_asset({.action = AssetAction::SetTextureMipmaps, .asset = id, .value = std::wstring(next ? L"true" : L"false")});
            },
            true, false, Role::Toggle, image->generate_mips ? L"On" : L"Off");
        y += row;
    }
    if (environment_asset) {
        readout("asset_inspector.environment_bytes", L"HDR data", std::to_wstring(environment_asset->encoded.size()) + L" bytes");
    }
    if (composition) {
        readout("asset_inspector.composition_refs", L"Asset references", std::to_wstring(composition->references.size()));
        if (document && view.composition_graph && !view.composition_graph->objects.empty()) {
            auto const& objects = view.composition_graph->objects;
            auto        selected_entity = std::ranges::find(objects, view.selected_composition_entity, &scene::SceneObject::id);
            if (selected_entity == objects.end()) {
                selected_entity = objects.begin();
                view.selected_composition_entity = selected_entity->id;
            }
            constexpr std::string_view selector = "asset_inspector.composition_entity";
            style_button(button(list, std::string(selector), {.x = 0.F, .y = y, .width = w, .height = row - 2.F},
                                L"Entity  " + wide(selected_entity->name),
                                [this, id, selector] {
                                    auto const* anchor = tree.find(selector);
                                    if (!anchor) {
                                        return;
                                    }
                                    auto const&           graph = *asset_views.at(id).composition_graph;
                                    std::vector<MenuItem> entities;
                                    for (auto const& entity : graph.objects) {
                                        auto const parent = std::ranges::find(graph.objects, entity.parent, &scene::SceneObject::id);
                                        auto       title = parent == graph.objects.end() ? wide(entity.name)
                                                                                         : wide(parent->name) + L" / " + wide(entity.name);
                                        entities.push_back({.id = key("asset_inspector.composition_entity", entity.id),
                                                            .label = std::move(title),
                                                            .choose = [this, id, entity = entity.id] {
                                                                asset_views.at(id).selected_composition_entity = entity;
                                                                request();
                                                            }});
                                    }
                                    open_menu("menu.composition_entities", anchor->bounds, std::move(entities), true);
                                }),
                         Icon::Hierarchy, false, false, true, true);
            y += row;
            auto const field = [&](std::string property, std::wstring title, std::wstring value) {
                auto const widget_id = "asset_inspector.composition." + property;
                label(list, widget_id + ".title", {.x = 5.F, .y = y, .width = w * .43F - 8.F, .height = row - 2.F}, title);
                edit_field(list, widget_id, {.x = w * .43F, .y = y, .width = w * .57F, .height = row - 2.F}, std::move(title),
                           std::move(value), [this, id, entity = selected_entity->id, property = std::move(property)](std::wstring text) {
                               send_asset({.action = AssetAction::SetCompositionProperty,
                                           .asset = id,
                                           .property = property,
                                           .value = std::move(text),
                                           .entity = entity});
                           });
                y += row;
            };
            field("name", L"Name", wide(selected_entity->name));
            auto const& position = selected_entity->position;
            auto const  values = std::array{position.x, position.y, position.z};
            for (unsigned i = 0; i < values.size(); ++i) {
                field(std::string(scene::local_position_properties[i]), std::wstring(L"Position ") + L"XYZ"[i],
                      scene::format_distance_meters(values[i], meters));
            }
        }
    }
    if (!dependencies.empty()) {
        label(list, "asset_inspector.dependencies", {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 25.0F}, L"Dependencies", text, true);
        y += row;
        for (auto const dependency : dependencies) {
            style_button(button(list, "asset_inspector.dep." + assets::asset_id_string(dependency),
                                {.x = 0.0F, .y = y, .width = w, .height = 25.0F}, asset_name(native_assets, dependency, L"Missing asset"),
                                [this, dependency] { inspect_asset(dependency); }),
                         Icon::Link, false, false, true);
            y += row;
        }
    }
    scrollbar(dock, "asset_inspector.scroll", {.x = b.width - 11.0F, .y = area.y, .width = 9.0F, .height = area.height}, view.y, extent);
}
} // namespace tajs::editor
