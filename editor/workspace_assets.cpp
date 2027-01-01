#include "editor/workspace_internal.h"
#include "engine/assets/engine_content.h"

#include "editor/scene_tools.h"
#include "engine/platform/image.h"
#include "engine/scene/authoring.h"
#include "engine/assets/material_edit.h"
#include "engine/assets/material_properties.h"
#include "engine/core/units.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <format>
#include <span>
#include <utility>
#include <unordered_set>

namespace tajs::editor {
using namespace ui;
using assets::AssetId;
using assets::AssetKind;
using assets::AssetRecord;

namespace {
std::wstring_view kind_label(AssetKind kind) {
    constexpr std::array labels{L"Static mesh",         L"Material", L"Material instance", L"Texture 2D",
                                L"Environment texture", L"Scene",    L"Animation set",     L"Terrain"};
    return labels.at(static_cast<unsigned>(kind));
}

bool material_kind(AssetKind kind) { return kind == AssetKind::Material || kind == AssetKind::MaterialInstance; }

bool placeable_kind(AssetKind kind) { return assets::has_mesh_geometry(kind) || kind == AssetKind::Scene; }

std::array<float, 2> texture_pair(std::wstring_view const text) {
    auto const value = utf8(text);
    auto const comma = value.find(',');
    if (comma == std::string::npos || value.find(',', comma + 1U) != std::string::npos) {
        throw std::invalid_argument("Enter two finite UV values separated by a comma.");
    }
    return {scene::parse_finite_number(std::string_view(value).substr(0U, comma)),
            scene::parse_finite_number(std::string_view(value).substr(comma + 1U))};
}

std::wstring asset_name(assets::AssetDatabase const& database, AssetId id, std::wstring_view const empty) {
    if (auto const* record = database.find(id)) {
        return wide(record->name);
    }
    return id ? L"Missing asset" : std::wstring(empty);
}

constexpr std::array scalar_channels{L"1", L"R", L"G", L"B", L"A"};

std::wstring channel_source(assets::AssetDatabase const& database, AssetId id, assets::RoughnessChannel channel) {
    if (channel == assets::RoughnessChannel::One) {
        return L"1";
    }
    return asset_name(database, id, L"Missing texture") + L" · " + scalar_channels.at(static_cast<unsigned>(channel));
}

std::vector<MenuItem> channel_choices(assets::AssetTextureBinding const& binding, std::function<void(assets::AssetTextureBinding)> apply,
                                      std::function<void(std::function<void(AssetId)>)> choose_source) {
    auto       recipe = binding.metallic_roughness.value_or(assets::MetallicRoughnessExpression{});
    auto const update = [binding, apply](assets::MetallicRoughnessExpression expression) {
        auto value = binding;
        value.metallic_roughness = expression;
        apply(value);
    };
    std::vector<MenuItem> channels;
    for (bool rough : {true, false}) {
        for (unsigned i = 0; i < scalar_channels.size(); ++i) {
            auto       next = recipe;
            auto const channel = static_cast<assets::RoughnessChannel>(i);
            if (rough) {
                next.channels.roughness = channel;
                if (!i)
                    next.channels.invert_roughness = false;
            } else {
                next.channels.metallic = channel;
                if (!i) {
                    next.metallic_texture = {};
                    next.metallic_mapping.reset();
                }
            }
            channels.push_back({.id = std::format("asset.{}.{}", rough ? "roughness" : "metallic", i),
                                .label = std::wstring(rough ? L"Roughness · " : L"Metallic · ") + scalar_channels[i],
                                .choose = [update, next] { update(next); },
                                .enabled = next != recipe && assets::valid_metallic_roughness_channels(next.channels) &&
                                           !(rough && !i && next.metallic_texture)});
        }
    }
    channels.push_back({.id = "asset.roughness.invert",
                        .label = recipe.channels.invert_roughness ? L"Use roughness directly" : L"Invert roughness",
                        .choose =
                            [update, recipe]() mutable {
                                recipe.channels.invert_roughness = !recipe.channels.invert_roughness;
                                update(recipe);
                            },
                        .enabled = recipe.channels.roughness != assets::RoughnessChannel::One});

    channels.push_back({.id = "asset.metallic.source",
                        .label = L"Metallic texture…",
                        .choose =
                            [choose_source, recipe, primary = binding.texture, update] {
                                choose_source([recipe, primary, update](AssetId source) mutable {
                                    recipe.metallic_texture = source == primary && !recipe.metallic_mapping ? AssetId{} : source;
                                    update(recipe);
                                });
                            },
                        .enabled = recipe.channels.roughness != assets::RoughnessChannel::One &&
                                   recipe.channels.metallic != assets::RoughnessChannel::One});
    channels.push_back({.id = "asset.binding.packed",
                        .label = L"Use original packed texture",
                        .choose =
                            [value = binding, apply]() mutable {
                                value.metallic_roughness.reset();
                                apply(value);
                            },
                        .enabled = binding.metallic_roughness.has_value()});
    return channels;
}

std::vector<MenuItem> product_choices(assets::AssetTextureBinding const& binding, std::function<void(assets::AssetTextureBinding)> apply) {
    auto const            recipe = binding.metallic_roughness.value_or(assets::MetallicRoughnessExpression{});
    std::vector<MenuItem> formats_menu;
    using Format = assets::TextureCompression;
    constexpr std::array<std::optional<Format>, 4> formats{std::nullopt, Format::None, Format::BC5MetallicRoughness, Format::BC7};
    constexpr std::array labels{L"Product · Automatic", L"Product · RGBA8", L"Product · BC5 G/B", L"Product · BC7"};
    for (unsigned i = 0; i < formats.size(); ++i) {
        auto next = recipe;
        next.compression = formats[i];
        formats_menu.push_back({.id = std::format("asset.product.{}", i),
                                .label = labels[i],
                                .choose =
                                    [apply, binding, next] {
                                        auto value = binding;
                                        value.metallic_roughness = next;
                                        apply(value);
                                    },
                                .enabled = next != recipe});
    }
    return formats_menu;
}

Color display_color(DirectX::XMFLOAT3 color) {
    auto const channel = [](float value) {
        value = std::clamp(value, 0.F, 1.F);
        return value <= .0031308F ? 12.92F * value : 1.055F * std::pow(value, 1.F / 2.4F) - .055F;
    };
    return {.r = channel(color.x), .g = channel(color.y), .b = channel(color.z), .a = 1.0F};
}

std::wstring preview_value(AssetPreviewStatus const& status, std::uint64_t displayed_revision = 0) {
    switch (status.state) {
        case AssetPreviewState::Loading:
            return L"Loading";
        case AssetPreviewState::Ready:
            return L"Ready";
        case AssetPreviewState::Stale:
            return std::format(L"Last preview {} · {}", displayed_revision, status.diagnostic.empty() ? L"Updating" : L"Update failed");
        case AssetPreviewState::Unavailable:
            return status.diagnostic.empty() ? L"Unavailable" : wide(status.diagnostic);
    }
    return {};
}
} // namespace

void Workspace::State::send_asset(AssetEvent event) {
    if (event.action == AssetAction::AddComponent || event.action == AssetAction::RemoveComponent ||
        event.action == AssetAction::CreateEntity || event.action == AssetAction::Place ||
        event.action == AssetAction::ApplyMaterialVariant || event.action == AssetAction::RevertSceneOverrides ||
        event.action == AssetAction::DetachSceneInstance || event.action == AssetAction::RepairSceneMember) {
        flush_edit();
    }
    event.view = active_view;
    if (command_sink) {
        command_sink(std::move(event));
    }
}

void Workspace::set_project_scenes(std::span<assets::NativeAssetEntry const> levels) {
    state_->content.set_scenes(levels);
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
    s.focus_viewport = false;
    auto next = s.layout;
    next.details_visible = true;
    (next.details_dock == DockSide::Left ? next.left_dock_tab : next.right_dock_tab) = DockPanel::Details;
    s.apply_layout(next);
    s.request();
}

void Workspace::State::build_reference_results(Item& root) {
    if (!reference_asset) {
        return;
    }
    auto const viewport = box(regions_.viewport);
    if (viewport.width < 130.F || viewport.height < 112.F) {
        return;
    }
    constexpr float row_height = 35.F;
    auto const      count = project_references ? project_references->size() : 0U;
    auto const      panel_width = std::min(560.F, viewport.width - 16.F);
    auto const      body_height =
        std::min(6.F * row_height, std::min(viewport.height - 76.F, row_height * static_cast<float>(std::max<std::size_t>(1U, count))));
    auto const panel_height = body_height + 68.F;
    auto& panel = region(root, "reference_results", Role::Panel,
                         {.x = viewport.x + 8.F, .y = viewport.bottom() - panel_height - 8.F, .width = panel_width, .height = panel_height},
                         L"Reference results", header);
    panel.block_input = true;
    label(panel, "references.title", {.x = 9.F, .y = 5.F, .width = panel_width - 46.F, .height = 24.F},
          L"References to " + asset_name(native_assets(), reference_asset, L"asset"), text, true);
    style_button(button(panel, "references.close", {.x = panel_width - 32.F, .y = 5.F, .width = 26.F, .height = 24.F},
                        L"Close reference results",
                        [this] {
                            reference_asset = {};
                            project_references.reset();
                            pending_viewport_focus = true;
                            request();
                        }),
                 Icon::Close, false, true, true);
    Box const area{.x = 6.F, .y = 57.F, .width = panel_width - 17.F, .height = body_height};
    if (count == 0U) {
        label(panel, "references.empty", area, project_references ? L"No authored references found" : L"Reference results unavailable",
              muted);
        return;
    }
    auto const identity = [](scene::ProjectReference const& ref) {
        auto const kind = ref.kind == scene::ProjectReferenceKind::Asset ? "asset" : "level";
        return std::format("references.result.{}.{}.{}.{}", kind, assets::asset_id_string(ref.owner), ref.entity, ref.property);
    };
    auto const owner_label = [](scene::ProjectReference const& ref) {
        return ref.entity ? wide(ref.name) + L" / " + wide(ref.entity_name) : wide(ref.name);
    };
    std::vector<ui::CollectionItem> rows;
    rows.reserve(count);
    for (auto const& ref : *project_references) {
        rows.push_back({identity(ref), owner_label(ref), {}});
    }
    reference_model.update(std::move(rows), 1U, row_height, body_height, reference_results_y);
    float const      extent = reference_model.extent();
    auto&            header_row = panel.add(node("references.headers", Role::Row, {area.x, 33.F, area.width, 22.F}, L"Reference columns"));
    auto&            list = scroll(panel, "references.results", area, L"Reference results", reference_results_y, extent);
    std::array const columns{ui::TableColumn{"references.owner", L"Document / entity", .6F},
                             ui::TableColumn{"references.property", L"Property", .4F}};
    auto const       layout =
        ui::bind_table(list, header_row, columns, static_cast<int>(count), area.width,
                       [heading_style = ui_style->role(TextRole::ControlStrong)](ui::TableColumn const& column, Rect bounds) {
                           auto item = node(column.id, Role::Header, bounds, column.title);
                           item.text_style = heading_style;
                           item.on_paint = [heading_style](Item const& self, DrawList& out) {
                               caption(out, self.bounds, self.label, heading_style, muted);
                           };
                           return item;
                       });
    auto const show = [this](std::size_t index) {
        reference_results_y = reference_model.reveal(index, reference_results_y);
        pending_focus = reference_model.items()[index].id;
        request();
    };
    ui::bind_collection_navigation(list, tree, reference_model, [show](std::size_t index, InputEvent const&) { show(index); });
    auto const range = reference_model.visible(reference_results_y);
    auto const table_id = list.id;
    auto const append_cell = [this, table_id](std::vector<ui::SemanticNode>& out, std::size_t index) {
        auto const& data = reference_model.items()[index];
        auto const& ref = (*project_references)[index];
        out.push_back({.id = data.id,
                       .parent_id = table_id,
                       .role = Role::Row,
                       .label = data.label,
                       .value = wide(ref.property),
                       .bounds = {},
                       .enabled = true,
                       .focused = false,
                       .actions = {ui::Action::Activate, ui::Action::Focus, ui::Action::ScrollIntoView},
                       .capabilities = {}});
        for (int column = 0; column < 2; ++column) {
            ui::Semantics semantics{};
            semantics.cell = ui::CellSemantics{table_id, static_cast<int>(index), column};
            out.push_back({.id = data.id + (column ? ".property" : ".owner"),
                           .parent_id = data.id,
                           .role = Role::Cell,
                           .label = column ? wide(ref.property) : data.label,
                           .value = {},
                           .bounds = {},
                           .enabled = true,
                           .focused = false,
                           .actions = {ui::Action::ScrollIntoView},
                           .capabilities = std::move(semantics)});
        }
    };
    list.append_virtual_semantics = [this, range, append_cell](ui::VirtualItems position, std::vector<ui::SemanticNode>& out) {
        auto const after = position == ui::VirtualItems::AfterRealized;
        auto const count = reference_model.items().size();
        auto const rows = after ? ui::IndexRange{range.end, count} : ui::IndexRange{0, std::min(range.begin, count)};
        for (auto index = rows.begin; index < rows.end; ++index) {
            append_cell(out, index);
        }
    };
    list.on_virtual_action = [this, show](std::string_view id, ui::Action action, std::wstring_view) {
        auto index = reference_model.index(id);
        if (!index && (id.ends_with(".owner") || id.ends_with(".property"))) {
            index = reference_model.index(id.substr(0, id.rfind('.')));
        }
        if (!index) {
            return false;
        }
        if (action == ui::Action::Activate) {
            send_asset({.action = AssetAction::NavigateReference, .project_reference = (*project_references)[*index]});
        } else if (action == ui::Action::Focus || action == ui::Action::ScrollIntoView) {
            show(*index);
        } else {
            return false;
        }
        return true;
    };
    for (std::size_t i = 0; i < count; ++i) {
        list.semantics.grid->row_headers.push_back(reference_model.items()[i].id + ".owner");
    }
    for (std::size_t i = range.begin; i < range.end; ++i) {
        auto const& ref = (*project_references)[i];
        auto const& data = reference_model.items()[i];
        auto const  y = static_cast<float>(i) * row_height - reference_results_y;
        auto&       item = button(
            list, data.id, {0.F, y, area.width, row_height - 2.F}, data.label,
            [this, ref] { send_asset({.action = AssetAction::NavigateReference, .project_reference = ref}); }, true, false, Role::Row,
            wide(ref.property));
        item.on_paint = [](Item const& self, DrawList& out) {
            if (self.hovered || self.focused) {
                surface(out, self.bounds, selected, self.focused);
            }
        };
        item.tab_stop = false;
        for (int column = 0; column < 2; ++column) {
            auto& cell =
                label(item, data.id + (column ? ".property" : ".owner"),
                      layout.cell(static_cast<std::size_t>(column), 0.F, row_height - 2.F), column ? wide(ref.property) : data.label);
            cell.role = Role::Cell;
            cell.semantics.cell = ui::CellSemantics{table_id, static_cast<int>(i), column};
            cell.actions.push_back(ui::Action::ScrollIntoView);
        }
        tooltips[data.id] = ref.path.empty() ? data.label : data.label + L"  " + ref.path.generic_wstring();
    }
    scrollbar(panel, "references.scroll", {.x = panel_width - 10.F, .y = area.y, .width = 9.F, .height = area.height}, reference_results_y,
              extent);
}

assets::AssetDatabase const& Workspace::State::native_assets() const {
    static assets::AssetDatabase const empty;
    return asset_catalog ? *asset_catalog : empty;
}

void Workspace::update_asset_payloads(std::shared_ptr<assets::AssetDatabase const> database) {
    state_->asset_catalog = std::move(database);
    state_->request();
}

void Workspace::set_native_assets(std::shared_ptr<assets::AssetDatabase const> assets, AssetId selected, bool const reset_selection) {
    auto& s = *state_;
    if (reset_selection) {
        s.content.show_engine_content(false);
        s.content.set_filter(ContentFilter::All);
        s.content.reset_selection();
        s.recent_documents.clear();
        s.copied_values.reset();
        s.overview_scroll = 0.F;
        s.tree.cancel();
        s.tree.focus({});
        s.texture_metadata.clear();
        s.reference_asset = {};
        s.project_references.reset();
    }
    if (s.asset_catalog != assets) {
        s.content.invalidate_view();
    }
    s.asset_catalog = std::move(assets);
    auto const& database = s.native_assets();
    std::erase_if(s.texture_metadata, [&](auto const& entry) { return !database.find(entry.first); });
    std::erase_if(s.asset_thumbnails, [&](auto const& entry) {
        if (database.find(entry.first) != nullptr) {
            return false;
        }
        static_cast<void>(s.thumbnail_assets.erase(entry.second));
        return true;
    });
    auto append = [&](auto catalog) {
        for (auto const& record : catalog) {
            if (!s.asset_thumbnails.contains(record.id)) {
                auto const token = s.next_asset_thumbnail++;
                s.asset_thumbnails.emplace(record.id, token);
                s.thumbnail_assets.emplace(token, record.id);
            }
        }
    };
    append(database.records());
    append(assets::engine_content());
    if (auto const* record = selected ? database.find(selected) : nullptr) {
        s.content.show_engine_content(assets::reserved_engine_id(selected));
        // Selection in Content is not an editing session. Never replace the
        // visible document as a side effect of catalog publication.
        auto const kind = record->kind() == assets::AssetKind::Scene ? scene::DocumentKind::Scene : scene::DocumentKind::Asset;
        s.content.select(ContentSelection{scene::DocumentKey{kind, selected}}, {}, false, false);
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
        caption(out, bounds, L"Loading", ui_style->role(TextRole::Control), muted);
    }
    auto const side = std::min(bounds.width, bounds.height);
    Box const  image{
        .x = bounds.x + (bounds.width - side) * .5F, .y = bounds.y + (bounds.height - side) * .5F, .width = side, .height = side};
    out.image(image, token, {.x = 0.F, .y = 0.F, .width = 1.F, .height = 1.F}, {.r = 1.F, .g = 1.F, .b = 1.F, .a = 1.F}, 6.F);
}

void Workspace::State::open_asset_document(AssetId id) {
    if (native_assets().find(id)) {
        open_document(scene::DocumentKind::Asset, id);
    }
}

void Workspace::State::ask_asset_text(std::wstring title, std::wstring initial, std::function<void(std::wstring)> apply) {
    auto& prompt = begin_modal();
    prompt.title = std::move(title);
    prompt.entry = std::move(initial);
    prompt.apply_text = std::move(apply);
    pending_focus = "modal.asset_value";
    request();
}

void Workspace::State::open_asset_choices(std::string popup_id, std::string_view const anchor,
                                          std::function<bool(AssetRecord const&)> const& filter, std::function<void(AssetId)> const& choose,
                                          std::vector<MenuItem> extra) {
    auto append = [&](auto catalog) {
        for (auto const& record : catalog) {
            if (!filter(record)) {
                continue;
            }
            auto const id = record.id;
            auto const kind = record.kind();
            MenuItem   option{
                .id = "asset.choice." + assets::asset_id_string(id), .label = wide(record.name), .choose = [choose, id] { choose(id); }};
            if (assets::has_mesh_geometry(kind) || material_kind(kind)) {
                option.thumbnail = [this, id, icon = assets::has_mesh_geometry(kind) ? Icon::Box : Icon::Material](DrawList& out, Box at) {
                    paint_asset_preview(out, at, id, icon, 22.F);
                };
            }
            if (assets::reserved_engine_id(id)) {
                option.label += L" · Engine";
            }
            extra.push_back(std::move(option));
        }
    };
    append(native_assets().records());
    append(assets::engine_content());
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
    auto const            document_kind = kind == AssetKind::Scene ? scene::DocumentKind::Scene : scene::DocumentKind::Asset;
    items.push_back(
        {.id = "asset.open_document", .label = L"Open", .choose = [this, document_kind, id] { open_document(document_kind, id); }});
    if (placeable_kind(kind)) {
        items.push_back({.id = "asset.place",
                         .label = kind == AssetKind::Scene ? L"Place linked instance" : L"Place in Scene",
                         .choose = [send_intent] { send_intent(AssetAction::Place); },
                         .enabled = command_available(Action::AddMenu) && id != active_document(scene::DocumentKind::Scene)});
    }
    if (kind == AssetKind::Scene) {
        auto const entity = object ? object->id : 0ULL;
        items.push_back(
            {.id = "asset.update_composition",
             .label = L"Update from selected hierarchy",
             .choose = [this, id, entity] { send_asset({.action = AssetAction::UpdateSceneFromSelection, .asset = id, .entity = entity}); },
             .enabled = entity != 0ULL && static_cast<bool>(active_document(scene::DocumentKind::Scene))});
    }
    if (kind == AssetKind::EnvironmentTexture) {
        items.push_back({.id = "asset.environment",
                         .label = L"Use as Scene environment",
                         .choose = [send_intent] { send_intent(AssetAction::SetEnvironment); },
                         .enabled = static_cast<bool>(active_document(scene::DocumentKind::Scene))});
    }
    auto const destination = content.folder();
    if (material_kind(kind)) {
        items.push_back({.id = "asset.instance", .label = L"Create material instance", .choose = [this, id, name, destination] {
                             ask_asset_text(L"Create material instance", name + L" Instance", [this, id, destination](std::wstring value) {
                                 send_asset({.action = AssetAction::Create,
                                             .reference = id,
                                             .kind = AssetKind::MaterialInstance,
                                             .value = std::move(value),
                                             .destination = destination});
                             });
                         }});
    }
    auto const prompt_value = [this, id](AssetAction action, std::wstring title, std::wstring initial) {
        ask_asset_text(std::move(title), std::move(initial),
                       [this, id, action](std::wstring value) { send_asset({.action = action, .asset = id, .value = std::move(value)}); });
    };
    items.push_back({.id = "asset.duplicate", .label = L"Duplicate", .choose = [this, id, name, destination] {
                         ask_asset_text(L"Duplicate asset", name + L" Copy", [this, id, destination](std::wstring value) {
                             send_asset(
                                 {.action = AssetAction::Duplicate, .asset = id, .value = std::move(value), .destination = destination});
                         });
                     }});
    if (assets::reserved_engine_id(id)) {
        items.back().label = L"Duplicate into project…";
        open_menu("menu.asset.actions", at, std::move(items));
        return;
    }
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
                         .label = L"Reimport from File…",
                         .choose = [send_intent] { send_intent(AssetAction::Relink); },
                         .enabled = !assets_busy});
    }
    items.push_back(
        {.id = "asset.references", .label = L"Find references", .choose = [send_intent] { send_intent(AssetAction::FindReferences); }});
    items.push_back({.id = "asset.delete", .label = L"Delete asset", .choose = [this, name, send_intent] {
                         auto& prompt = begin_modal();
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

void Workspace::State::open_content_create(Box anchor) {
    auto const destination = content.folder();
    auto const entity = object ? object->id : 0ULL;
    auto const create = [this, entity, destination](AssetKind kind, std::wstring name, std::string property = {}) {
        auto const title = L"Create " + (property.empty() ? std::wstring(kind_label(kind)) : name);
        ask_asset_text(title, std::move(name), [this, kind, entity, destination, property = std::move(property)](std::wstring value) {
            send_asset({.action = AssetAction::Create,
                        .kind = kind,
                        .property = property,
                        .value = std::move(value),
                        .entity = entity,
                        .destination = destination});
        });
    };
    std::vector<MenuItem> items{
        {.id = "content.asset_new.material", .label = L"New material", .choose = [create] { create(AssetKind::Material, L"Material"); }},
        {.id = "content.asset_new.terrain", .label = L"New terrain", .choose = [create] { create(AssetKind::Terrain, L"Terrain"); }},
        {.id = "content.asset_new.sky",
         .label = L"New shared sky…",
         .choose = [create] { create(AssetKind::EnvironmentTexture, L"Sky", "sky"); }},
        {.id = "content.save_selection_as_scene",
         .label = L"Save Selection as Scene",
         .choose = [create] { create(AssetKind::Scene, L"Scene"); },
         .enabled = entity != 0ULL},
        {.id = "content.import",
         .label = L"Import…",
         .choose = [this, destination] { send_asset({.action = AssetAction::Import, .destination = destination}); },
         .enabled = !assets_busy},
    };
    if (content.mount_for(destination)) {
        items.insert(items.begin(), {.id = "content.new_scene", .label = L"New Scene", .choose = [this, destination] {
                                         send_asset({.action = AssetAction::CreateScene, .destination = destination});
                                     }});
        items.insert(items.begin(),
                     {.id = "content.new_folder", .label = L"New folder…", .choose = [this, destination] {
                          ask_asset_text(L"New folder", L"New Folder", [this, destination](std::wstring value) {
                              send_asset({.action = AssetAction::BrowseCreateFolder, .value = std::move(value), .path = destination});
                          });
                      }});
    }
    open_menu("menu.content.asset_create", anchor, std::move(items));
}

std::vector<Workspace::State::MenuItem> Workspace::State::component_creation_items(scene::EntityId const entity, std::string anchor) {
    if (!object || object->id != entity) {
        return {};
    }
    auto const mesh_asset = [](AssetRecord const& record) { return record.kind() == AssetKind::StaticMesh; };
    bool const have_mesh =
        std::ranges::any_of(assets::engine_content(), mesh_asset) || std::ranges::any_of(native_assets().records(), mesh_asset);
    std::vector<MenuItem> items;
    items.reserve(scene::component_descriptors.size());
    for (auto const& descriptor : scene::component_descriptors) {
        if (!descriptor.show_in_inspector) {
            continue;
        }
        auto const family = descriptor.family;
        bool const attached = scene::has_component(object->components, family);
        bool const geometry_conflict = (family == scene::ComponentFamily::StaticMesh && object->components.terrain) ||
                                       (family == scene::ComponentFamily::Terrain && object->components.static_mesh);
        bool const needs_mesh = family == scene::ComponentFamily::StaticMesh && !have_mesh;
        bool const layer_member = family == scene::ComponentFamily::DataLayer && object->components.layer_membership;
        auto const send = [this, entity, key = descriptor.key](AssetId reference = {}, std::optional<std::wstring> value = std::nullopt) {
            send_asset({.action = AssetAction::AddComponent,
                        .reference = reference,
                        .property = std::string(key),
                        .value = std::move(value),
                        .entity = entity});
        };
        items.push_back({.id = "component.add." + std::string(descriptor.key),
                         .label = wide(descriptor.label),
                         .choose =
                             [this, family, mesh_asset, send, anchor] {
                                 if (family == scene::ComponentFamily::StaticMesh) {
                                     open_asset_choices("menu.entity.mesh_asset", anchor, mesh_asset, [send](AssetId mesh) { send(mesh); });
                                 } else if (family == scene::ComponentFamily::AnimationPlayer) {
                                     open_asset_choices(
                                         "menu.entity.animation_asset", anchor,
                                         [](AssetRecord const& record) { return record.kind() == AssetKind::AnimationSet; },
                                         [send](AssetId animation) { send(animation); });
                                 } else if (family == scene::ComponentFamily::Script) {
                                     ask_asset_text(L"Script source path", {}, [send](std::wstring value) { send({}, std::move(value)); });
                                 } else {
                                     send();
                                 }
                             },
                         .enabled = !attached && !needs_mesh && !geometry_conflict && !layer_member,
                         .tooltip = attached            ? L"This entity already has this component family."
                                    : needs_mesh        ? L"Create or import a Static Mesh asset first."
                                    : geometry_conflict ? L"Remove the existing geometry component first."
                                    : layer_member      ? L"Clear data layer membership first."
                                                        : L""});
    }
    return items;
}

void Workspace::State::build_add_component(Item& parent, Box area, scene::EntityRecord const& selected_object) {
    auto& card = region(parent, "details.components", Role::Group, area, L"Components", header);
    auto& add = button(card, "details.components.add", {.x = 1.F, .y = 2.F, .width = area.width - 2.F, .height = 28.F},
                       L"Add component\u2026", [this, entity = selected_object.id] {
                           auto const* anchor = tree.find("details.components.add");
                           if (anchor) {
                               open_menu("menu.entity.add_component", anchor->bounds, component_creation_items(entity, anchor->id));
                           }
                       });
    style_button(add, Icon::Plus, false, false, true, true);
}

float Workspace::State::build_terrain_properties(Item& list, float w, float y, assets::StaticMeshAsset const* mesh, AssetId id,
                                                 scene::EntityId entity, std::wstring name) {
    constexpr float   row = 28.F;
    auto const&       terrain = *mesh->terrain;
    std::string const base = entity ? "details.terrain" : "asset_inspector.terrain";
    std::string const field_base = entity ? base : "asset_inspector.procedural";
    auto const        procedural_parameter = [&](AssetAction action, std::string property, std::wstring title,
                                                 std::variant<std::wstring, float> value) {
        auto const key = field_base + "." + property;
        label(list, key + ".label", {.x = 3.F, .y = y, .width = w * .5F - 6.F, .height = 25.F}, title);
        Box const bounds{.x = w * .5F, .y = y, .width = w * .5F, .height = 25.F};
        auto      commit = [this, id, entity, action, property = std::move(property)](std::wstring next) {
            send_asset({.action = action, .asset = id, .property = property, .value = std::move(next), .entity = entity});
        };
        if (auto const* meters = std::get_if<float>(&value)) {
            distance_field(list, key, bounds, std::move(title), *meters, std::move(commit));
        } else {
            edit_field(list, key, bounds, std::move(title), std::get<std::wstring>(std::move(value)), std::move(commit));
        }
        y += row;
    };
    auto const readout = [&](std::string const& key, std::wstring title, std::wstring value) {
        label(list, key + ".label", {.x = 3.F, .y = y, .width = w * .5F, .height = 25.F}, std::move(title), muted);
        label(list, key, {.x = w * .5F, .y = y, .width = w * .5F, .height = 25.F}, std::move(value));
        y += row;
    };
    procedural_parameter(AssetAction::SetTerrainParameter, "columns", L"Samples X", std::to_wstring(terrain.columns));
    procedural_parameter(AssetAction::SetTerrainParameter, "rows", L"Samples Z", std::to_wstring(terrain.rows));
    procedural_parameter(AssetAction::SetTerrainParameter, "width_m", L"Width", terrain.width_m);
    procedural_parameter(AssetAction::SetTerrainParameter, "depth_m", L"Depth", terrain.depth_m);
    procedural_parameter(AssetAction::SetTerrainParameter, "height_scale_m", L"Height scale", terrain.height_scale_m);
    procedural_parameter(AssetAction::SetTerrainParameter, "uv_tile_m", L"Texture tile size", terrain.uv_tile_m);
    procedural_parameter(AssetAction::SetTerrainParameter, "chunk_cells", L"Chunk cells", std::to_wstring(terrain.chunk_cells));
    tooltips[field_base + ".chunk_cells"] = L"Cells per chunk edge: a power of two from 8 to 1024.";
    procedural_parameter(AssetAction::SetTerrainParameter, "lod_error_pixels", L"LOD error (px)", number(terrain.lod_error_pixels));
    tooltips[field_base + ".lod_error_pixels"] =
        L"Maximum projected height error. Zero keeps full detail. Collision, picking and Path Reference always use full detail.";
    readout(base + ".chunks", L"Chunks", std::to_wstring(mesh->primitives.size()));
    button(list, base + ".import", {.x = 0.0F, .y = y, .width = w, .height = 25.0F}, L"Import heightmap…",
           [this, id, entity] { send_asset({.action = AssetAction::ImportTerrainHeightmap, .asset = id, .entity = entity}); });
    tooltips[base + ".import"] =
        L"PNG/TIFF retain 16-bit samples; PFM/HDR/EXR/TIFF can retain floating-point heights. Image values are height data.";
    y += row;
    button(list, base + ".export", {.x = 0.F, .y = y, .width = w, .height = 25.F}, L"Export heightmap…",
           [this, id, entity] { send_asset({.action = AssetAction::ExportTerrainHeightmap, .asset = id, .entity = entity}); });
    tooltips[base + ".export"] = L"Save the signed height samples as an OpenEXR image.";
    y += row;
    button(list, base + ".bake", {.x = 0.F, .y = y, .width = w, .height = 25.F}, L"Bake static mesh…", [this, id, entity, name] {
        ask_asset_text(L"Bake terrain to static mesh", name + L" Mesh", [this, id, entity](std::wstring next) {
            send_asset({.action = AssetAction::BakeTerrainMesh, .asset = id, .value = std::move(next), .entity = entity});
        });
    });
    tooltips[base + ".bake"] = L"Create a separate static mesh from the current terrain surface and cutouts.";
    y += row;
    for (unsigned layer = 0U; layer < 2U; ++layer) {
        auto const  layer_material = layer == 0U ? (mesh->paint ? mesh->paint->material : AssetId{})
                                                 : (mesh->paint_layers.empty() ? AssetId{} : mesh->paint_layers.front().material);
        auto const* layer_record = native_assets().find(layer_material);
        auto const  key = base + ".paint_material." + std::to_string(layer);
        auto const  property = std::to_string(layer);
        auto&       paint =
            button(list, key, {.x = 0.F, .y = y, .width = w, .height = 25.F},
                   layer_record ? L"Layer " + std::to_wstring(layer + 1U) + L" · " + wide(layer_record->name)
                                : L"Choose layer " + std::to_wstring(layer + 1U) + L"…",
                   [this, id, entity, key, property, layer_material] {
                       auto const choose = [this, id, entity, property](AssetId material) {
                           send_asset({.action = AssetAction::SetTerrainPaintMaterial,
                                       .asset = id,
                                       .reference = material,
                                       .property = property,
                                       .entity = entity});
                       };
                       std::vector<MenuItem> extra;
                       if (layer_material)
                           extra.push_back(
                               {.id = "asset.terrain.clear_paint", .label = L"Remove paint layer", .choose = [choose] { choose({}); }});
                       open_asset_choices(
                           "menu.terrain.paint_material", key, [](AssetRecord const& material) { return material_kind(material.kind()); },
                           choose, std::move(extra));
                   });
        paint.value = layer_record ? wide(layer_record->name) : L"None";
        y += row;
        if (layer_material) {
            auto const& authored = layer == 0U ? *mesh->paint : mesh->paint_layers.front();
            auto const  prefix = "paint" + property + ".";
            button(list, key + ".slope", {.x = 0.F, .y = y, .width = w, .height = 25.F},
                   authored.slope_enabled ? L"Slope blend · On" : L"Slope blend · Off",
                   [this, id, entity, prefix, enabled = authored.slope_enabled] {
                       send_asset({.action = AssetAction::SetTerrainParameter,
                                   .asset = id,
                                   .property = prefix + "slope_enabled",
                                   .value = enabled ? L"false" : L"true",
                                   .entity = entity});
                   });
            y += row;
            if (authored.slope_enabled) {
                procedural_parameter(AssetAction::SetTerrainParameter, prefix + "slope_low", L"Slope start (deg)",
                                     number(authored.slope_low_degrees));
                procedural_parameter(AssetAction::SetTerrainParameter, prefix + "slope_high", L"Slope end (deg)",
                                     number(authored.slope_high_degrees));
            }
            float const half = (w - 4.F) * .5F;
            button(list, key + ".import", {.x = 0.F, .y = y, .width = half, .height = 25.F}, L"Import weights…",
                   [this, id, entity, property] {
                       send_asset({.action = AssetAction::ImportTerrainPaintWeights, .asset = id, .property = property, .entity = entity});
                   });
            button(list, key + ".export", {.x = half + 4.F, .y = y, .width = half, .height = 25.F}, L"Export weights…",
                   [this, id, entity, property] {
                       send_asset({.action = AssetAction::ExportTerrainPaintWeights, .asset = id, .property = property, .entity = entity});
                   });
            y += row;
        }
    }
    if (mesh->paint && !mesh->paint_layers.empty()) {
        button(list, base + ".paint_swap", {.x = 0.F, .y = y, .width = w, .height = 25.F}, L"Swap layer order", [this, id, entity] {
            send_asset({.action = AssetAction::SetTerrainPaintMaterial, .asset = id, .property = "swap", .entity = entity});
        });
        y += row;
    }
    return y;
}

float Workspace::State::build_mesh_slots(Item& parent, Box area, scene::EntityRecord const& selected_object) {
    auto const& terrain = selected_object.components.terrain;
    auto const& component = terrain ? terrain->surface : *selected_object.components.static_mesh;
    auto const* record = native_assets().find(component.mesh);
    auto const* mesh = terrain && terrain->local ? terrain->local.get() : record ? record->get<assets::StaticMeshAsset>() : nullptr;
    if (!mesh) {
        return 0.0F;
    }
    auto const mesh_id = component.mesh;
    auto const entity = selected_object.id;
    auto& slots = region(parent, "details.mesh_component", Role::Group, area, mesh->terrain ? L"Terrain Surface" : L"Static Mesh", header);
    if (record) {
        style_button(button(
                         slots, "details.mesh_component.open", {.x = 4.0F, .y = 2.0F, .width = area.width - 8.0F, .height = 26.0F},
                         mesh->terrain ? L"Shared · " + wide(record->name) : wide(record->name),
                         [this, mesh_id] { open_asset_document(mesh_id); }, true, false, Role::Button,
                         mesh->terrain ? L"Open shared terrain asset" : L"Open mesh asset"),
                     Icon::Box, false, false, true);
    } else {
        label(slots, "details.terrain.local", {.x = 4.F, .y = 2.F, .width = area.width - 8.F, .height = 26.F}, L"Terrain data · Local",
              muted);
    }
    for (unsigned i = 0U; i < mesh->slots.size(); ++i) {
        auto const& slot = mesh->slots[i];
        auto const  current = std::ranges::find(component.materials, slot.identifier(), &scene::MaterialSlotOverride::slot);
        bool const  inherited = current == component.materials.end();
        auto const  material = inherited ? slot.material : current->material;
        float const y = 29.0F + static_cast<float>(i) * 28.0F;
        auto const  field_id = key("details.mesh_component.material", i);
        auto const  edit = [entity, slot_id = slot.identifier()](AssetId reference) {
            return AssetEvent{
                .action = AssetAction::AssignMaterial, .asset = reference, .reference = reference, .property = slot_id, .entity = entity};
        };
        auto const assign = [this, edit](AssetId reference) { send_asset(edit(reference)); };
        asset_drop_targets.push_back({field_id, L"Preview material · " + wide(slot.name), material_kind, edit});
        label(slots, field_id + ".label", {.x = 6.0F, .y = y, .width = area.width * .42F - 10.0F, .height = 24.0F}, wide(slot.name));
        auto& choose = button(
            slots, field_id, {.x = area.width * .42f, .y = y, .width = area.width * .58f - 6.0F, .height = 24.0F},
            asset_name(native_assets(), material, L"Default material"),
            [this, field_id, entity, material, slot_id = slot.identifier(), assign] {
                open_asset_choices("menu.details.mesh_material", field_id,
                                   [](AssetRecord const& candidate) { return material_kind(candidate.kind()); }, assign,
                                   {{.id = "asset.choice.inspect_material",
                                     .label = L"Open assigned material",
                                     .choose = [this, material] { open_asset_document(material); },
                                     .enabled = static_cast<bool>(material)},
                                    {.id = "asset.choice.create_slot_instance",
                                     .label = L"Create and assign Material Instance",
                                     .choose =
                                         [this, entity, slot_id, material] {
                                             ask_asset_text(L"Create Material Instance",
                                                            asset_name(native_assets(), material, L"Material") + L" Instance",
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
    if (mesh->terrain) {
        auto const name = wide(selected_object.name);
        auto const destination = content.folder();
        button(
            slots, "details.terrain.save_asset", {.x = 4.F, .y = y, .width = area.width - 8.F, .height = 26.F}, L"Save Terrain as Asset…",
            [this, entity, name, destination] {
                ask_asset_text(L"Save Terrain as Asset", name, [this, entity, destination](std::wstring next) {
                    send_asset(
                        {.action = AssetAction::SaveTerrainAsset, .value = std::move(next), .entity = entity, .destination = destination});
                });
            });
        y += 28.F;
        bool const make_local = mesh_id && !component.terrain_region;
        auto const region_button = [&](AssetAction action, std::string key, std::wstring name) {
            button(slots, key, {.x = 4.F, .y = y, .width = area.width - 8.F, .height = 26.F}, name, [this, action, entity, make_local] {
                ask_asset_text(
                    make_local ? L"Make terrain local and add region (X, Z)" : L"Region offset (X, Z)", L"1, 0",
                    [this, entity, action](std::wstring input) {
                        auto const [x, z] = texture_pair(input);
                        if (std::trunc(x) != x || std::trunc(z) != z || std::abs(x) > 65535 || std::abs(z) > 65535) {
                            throw std::invalid_argument("Enter two whole region offsets.");
                        }
                        send_asset(
                            {.action = action, .entity = entity, .region_dx = static_cast<int>(x), .region_dz = static_cast<int>(z)});
                    });
            });
            y += 28.F;
        };
        region_button(AssetAction::AddTerrainRegion, "details.region.add", make_local ? L"Make local and add region…" : L"Add region…");
        if (auto const& cell = component.terrain_region) {
            region_button(AssetAction::MoveTerrainRegion, "details.region.move", std::format(L"Move region ({}, {})…", cell->x, cell->z));
            tooltips["details.region.move"] = L"Move in whole cells. Delete the selected entity to remove this region.";
        }
        y = build_terrain_properties(slots, area.width - 5.F, y, mesh, mesh_id, entity, std::move(name));
    } else {
        button(slots, "details.terrain.anchor", {.x = 4.F, .y = y, .width = area.width - 8.F, .height = 26.F},
               component.anchor_height_m ? L"Detach from terrain" : L"Anchor to terrain…",
               [this, entity, attached = component.anchor_height_m.has_value()] {
                   auto const choose = [this, entity](scene::EntityId target) {
                       send_asset({.action = AssetAction::TerrainAnchor, .entity = entity, .terrain_target = target});
                   };
                   if (attached) {
                       choose(0);
                       return;
                   }
                   std::vector<MenuItem> items;
                   for (auto const& row : outliner) {
                       auto const* placement = row.mesh ? native_assets().find(row.mesh) : nullptr;
                       auto const* surface = placement ? placement->get<assets::StaticMeshAsset>() : nullptr;
                       if ((row.terrain || (surface && surface->terrain)) && row.entity < scene::first_inherited_entity_id) {
                           items.push_back({.id = "anchor." + std::to_string(row.entity),
                                            .label = std::format(L"{} · {}", row.name, row.entity),
                                            .choose = [choose, id = row.entity] { choose(id); }});
                       }
                   }
                   if (items.empty()) {
                       throw std::invalid_argument("Place a terrain in this Scene first.");
                   }
                   if (auto const* anchor = tree.find("details.terrain.anchor")) {
                       open_menu("menu.terrain.anchor", anchor->bounds, std::move(items), true);
                   }
               });
        y += 28.F;
    }
    slots.placement.height = y + 5.0F;
    return slots.placement.height;
}

void Workspace::set_live_asset_preview(LiveAssetPreview preview) {
    if (state_->live_asset_preview != preview) {
        state_->live_asset_preview = std::move(preview);
        state_->request();
    }
}

void Workspace::set_asset_document_input(std::function<bool(ui::InputEvent const&)> input) {
    state_->asset_document_input = std::move(input);
}

ui::Rect Workspace::asset_document_preview_rect() {
    state_->arrange_workspace();
    auto const* item = state_->tree.find("asset_document.preview");
    return item ? item->bounds : ui::Rect{};
}

void Workspace::State::build_asset_document(Item& root, Box b, DocumentTab const& tab) {
    if (tab.document.kind != scene::DocumentKind::Asset) {
        return;
    }
    auto const  asset = tab.document.id;
    auto const* record = native_assets().find(asset);
    if (!record || record->kind() == AssetKind::Scene || b.width <= 0.F || b.height <= 64.F) {
        return;
    }
    auto&       document = region(root, "asset_document", Role::Panel, b, L"Asset editor");
    auto const  body_top = 37.F;
    auto const  body_height = b.height - body_top - 7.F;
    float const side_width = b.width >= 620.F ? std::clamp(b.width * .48F, 255.F, 560.F) : 0.F;
    float const top_height = side_width == 0.F ? std::max(0.F, body_height * .46F) : 0.F;
    Box         preview{.x = 7.F,
                        .y = body_top,
                        .width = (side_width > 0.F ? side_width : b.width) - 14.F,
                        .height = side_width > 0.F ? body_height : top_height};
    bool const  docked_inspector =
        !detached_document && (box(regions_.details).width > 0.F || floating_panels.test(static_cast<unsigned>(DockPanel::Details)));
    if (docked_inspector) {
        preview.width = b.width - 14.F;
        preview.height = body_height;
    }
    if (b.width - 14.F > 72.F) {
        style_button(button(document, "asset_document.frame", {.x = 7.F, .y = 5.F, .width = 67.F, .height = 26.F}, L"Frame",
                            [this] {
                                if (asset_document_input && asset_document_input({.type = ui::InputType::KeyDown, .key = 'F'})) {
                                    request();
                                }
                            }),
                     Icon::None);
    }

    auto item = node("asset_document.preview", Role::Image, preview, L"Asset preview");
    item.value = preview_value(live_asset_preview.status, live_asset_preview.displayed_revision);
    item.clip_children = true;
    if (!live_asset_preview.status.diagnostic.empty()) {
        tooltips[item.id] = wide(live_asset_preview.status.diagnostic);
    }
    item.on_paint = [this, kind = record->kind()](Item const& self, DrawList& out) {
        auto const bounds = self.bounds;
        surface(out, bounds, canvas, true);
        auto const& preview = live_asset_preview;
        if (preview.displayed_revision == 0 || preview.image_extent.width <= 0.F || preview.image_extent.height <= 0.F) {
            auto const icon = material_kind(kind) ? Icon::Material : kind == AssetKind::Texture2D ? Icon::Image : Icon::Box;
            draw_icon(out, bounds, icon, muted, 34.F);
            return;
        }
        auto const scale = std::min(bounds.width / preview.image_extent.width, bounds.height / preview.image_extent.height) * preview.zoom;
        auto const w = preview.image_extent.width * scale;
        auto const h = preview.image_extent.height * scale;
        out.push_clip(bounds);
        out.image({.x = bounds.x + (bounds.width - w) * .5F + preview.pan.x,
                   .y = bounds.y + (bounds.height - h) * .5F + preview.pan.y,
                   .width = w,
                   .height = h},
                  Workspace::asset_document_texture);
        if (preview.status.state == AssetPreviewState::Stale) {
            auto const status =
                Box{.x = bounds.x + 8.F, .y = bounds.y + 8.F, .width = std::min(bounds.width - 16.F, 220.F), .height = 24.F};
            if (status.width > 12.F) {
                surface(out, status, panel, true);
                out.text({.x = status.x + 6.F, .y = status.y, .width = status.width - 12.F, .height = status.height}, self.value,
                         ui_style->role(TextRole::Caption), text);
            }
        }
        out.pop_clip();
    };
    item.on_input = [this](Item&, InputEvent const& event) {
        if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
            asset_preview_drag = AssetPreviewDrag{.previous = event.position};
            return InputReply::Capture;
        }
        if (event.type == InputType::PointerUp || event.type == InputType::PointerCancel) {
            return std::exchange(asset_preview_drag, {}).has_value() ? InputReply::Release : InputReply::Ignored;
        }

        if (!asset_document_input) {
            return InputReply::Ignored;
        }
        if (event.type == InputType::Wheel) {
            if (asset_document_input(event)) {
                request();
                return InputReply::Handled;
            }
        } else if (event.type == InputType::PointerMove && asset_preview_drag) {
            auto delta = event;
            delta.position = {event.position.x - asset_preview_drag->previous.x, event.position.y - asset_preview_drag->previous.y};
            if (!asset_preview_drag->moved && std::abs(delta.position.x) < 3.F && std::abs(delta.position.y) < 3.F) {
                return InputReply::Handled;
            }
            asset_preview_drag->previous = event.position;
            asset_preview_drag->moved = true;
            if (asset_document_input(delta)) {
                request();
                return InputReply::Handled;
            }
        }
        return InputReply::Ignored;
    };
    document.add(std::move(item));
    if (!docked_inspector) {
        build_asset_inspector(
            document,
            {.x = side_width + 6.F, .y = body_top + top_height, .width = b.width - side_width - 12.F, .height = body_height - top_height},
            tab);
    }
}

void Workspace::State::build_asset_inspector(Item& root, Box b, DocumentTab const& tab) {
    auto const* record = native_assets().find(tab.document.id);
    if (!record) {
        return;
    }
    auto const id = record->id;
    auto& dock = region(root, std::format("dock.asset_inspector.{}.{}", tab.view, assets::asset_id_string(id)), Role::Panel, b, L"Details");
    label(dock, "asset_inspector.title", {.x = 11.0F, .y = 4.0F, .width = b.width - 22.0F, .height = 28.0F}, L"Details", text, true);
    style_button(button(dock, "asset_inspector.actions", {.x = b.width - 38.0F, .y = 5.0F, .width = 27.0F, .height = 25.0F},
                        L"Asset actions",
                        [this, id] {
                            auto const* current = native_assets().find(id);
                            auto const* anchor = tree.find("asset_inspector.actions");
                            if (current && anchor) {
                                open_asset_actions(*current, anchor->bounds);
                            }
                        }),
                 Icon::More, false, true, true);

    if (assets::reserved_engine_id(id)) {
        label(dock, "asset_inspector.engine", {11.F, 42.F, b.width - 22.F, 26.F}, L"Engine Content · Read-only", accent);
        label(dock, "asset_inspector.engine.name", {11.F, 72.F, b.width - 22.F, 26.F}, wide(record->name), text, true);
        label(dock, "asset_inspector.engine.kind", {11.F, 99.F, b.width - 22.F, 26.F}, std::wstring(kind_label(record->kind())), muted);
        button(dock, "asset_inspector.engine.duplicate", {11.F, 135.F, b.width - 22.F, 26.F}, L"Duplicate into project…",
               [this, id, name = wide(record->name)] {
                   ask_asset_text(L"Duplicate into project", name + L" Copy", [this, id](std::wstring value) {
                       send_asset(
                           {.action = AssetAction::Duplicate, .asset = id, .value = std::move(value), .destination = content.folder()});
                   });
               });
        return;
    }
    auto const              kind = record->kind();
    bool const              material = material_kind(kind);
    assets::MaterialAsset   authored;
    assets::MaterialSources sources;
    try {
        static_cast<void>(record->payload_data());
        if (material) {
            authored = native_assets().resolve_authored_material(id, &sources);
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
    auto const      record_name = wide(record->name);
    auto const      kind_text = std::wstring(kind_label(record->kind()));
    Box const       area{.x = 9.0F, .y = 37.0F, .width = b.width - 22.0F, .height = std::max(0.f, b.height - 44.0F)};
    constexpr float row = 28.0F;
    auto&           view = *tab.asset_state;
    using MaterialProperty = assets::MaterialProperty;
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
                                            MaterialProperty::DiffuseTransmissionColor,
                                            MaterialProperty::Iridescence,
                                            MaterialProperty::IridescenceThicknessMaximum,
                                            MaterialProperty::Anisotropy,
                                            MaterialProperty::Glossiness,
                                            MaterialProperty::Retroreflection,
                                            MaterialProperty::Scatter,
                                            MaterialProperty::MultiscatterColor,
                                            MaterialProperty::BumpScale};
    static_assert(binding_properties.size() == assets::material_texture_count);
    bool const hair = authored.surface.hair;
    auto const section_for = [hair](unsigned const index) -> std::optional<unsigned> {
        auto const property = static_cast<MaterialProperty>(index);
        if (property == MaterialProperty::DisplacementSteps || property == MaterialProperty::RecessedDisplacement) {
            return hair ? std::nullopt : std::optional{0U};
        }
        if (property >= MaterialProperty::Hair) {
            return hair && property != MaterialProperty::Hair ? std::optional{4U} : std::nullopt;
        }
        if (hair) {
            switch (property) {
                case MaterialProperty::IndexOfRefraction:
                    return 4U;
                case MaterialProperty::Opacity:
                case MaterialProperty::AlphaBlend:
                case MaterialProperty::AlphaCutoff:
                case MaterialProperty::BaseColorTexture:
                case MaterialProperty::DoubleSided:
                case MaterialProperty::Emission:
                case MaterialProperty::EmissiveTexture:
                case MaterialProperty::EmissionStrength:
                case MaterialProperty::NormalScale:
                case MaterialProperty::NormalTexture:
                case MaterialProperty::BumpScale:
                case MaterialProperty::BumpTexture:
                    return 0U;
                default:
                    return std::nullopt;
            }
        }
        if (index <= static_cast<unsigned>(assets::MaterialProperty::DoubleSided) ||
            index == static_cast<unsigned>(assets::MaterialProperty::Unlit) ||
            index == static_cast<unsigned>(assets::MaterialProperty::AlphaBlend) ||
            index == static_cast<unsigned>(assets::MaterialProperty::EmissionStrength) ||
            index == static_cast<unsigned>(assets::MaterialProperty::SpecularGlossiness) ||
            index == static_cast<unsigned>(assets::MaterialProperty::Glossiness) ||
            index == static_cast<unsigned>(assets::MaterialProperty::BumpScale)) {
            return 0U;
        }
        if (index >= static_cast<unsigned>(assets::MaterialProperty::Iridescence) &&
            index <= static_cast<unsigned>(assets::MaterialProperty::IridescenceThicknessMaximum)) {
            return 2U;
        }
        if (index == static_cast<unsigned>(assets::MaterialProperty::Anisotropy) ||
            index == static_cast<unsigned>(assets::MaterialProperty::AnisotropyRotation) ||
            index == static_cast<unsigned>(assets::MaterialProperty::Retroreflection)) {
            return 3U;
        }
        return 1U;
    };
    auto const            dependencies = record->dependencies();
    std::vector<unsigned> material_order;
    if (material) {
        for (unsigned i = 0U; i < assets::material_property_count; ++i) {
            if (i == static_cast<unsigned>(MaterialProperty::AlphaBlend) || assets::is_material_texture(static_cast<MaterialProperty>(i))) {
                continue;
            }
            if (i == static_cast<unsigned>(MaterialProperty::Opacity)) {
                material_order.push_back(static_cast<unsigned>(MaterialProperty::AlphaBlend));
            }
            material_order.push_back(i);
            for (unsigned binding = 0U; binding < binding_properties.size(); ++binding) {
                if (binding_properties[binding] == static_cast<MaterialProperty>(i)) {
                    material_order.push_back(first_binding + binding);
                }
            }
        }
    }
    auto&       list = dock.add(node("asset_inspector.properties", Role::Panel, area, L"Asset properties"));
    float       y = 0.0F;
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
        auto const glyph = material_kind(kind)               ? Icon::Material
                           : assets::has_mesh_geometry(kind) ? Icon::Box
                           : kind == AssetKind::Scene        ? Icon::Hierarchy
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
    if (auto const* animation = record->get<assets::AnimationSetAsset>()) {
        readout("asset_inspector.animation.nodes", L"Nodes", std::to_wstring(animation->nodes.size()));
        readout("asset_inspector.animation.skins", L"Skins", std::to_wstring(animation->skins.size()));
        readout("asset_inspector.animation.clips", L"Clips", std::to_wstring(animation->clips.size()));
        for (std::size_t index = 0; index < animation->clips.size(); ++index) {
            auto const& clip = animation->clips[index];
            readout("asset_inspector.animation.clip." + std::to_string(index), wide(clip.name),
                    number(clip.duration_seconds) + L" s · " + std::to_wstring(clip.tracks.size()) + L" tracks");
        }
    }
    if (!record->source.empty()) {
        readout("asset_inspector.source", L"Import source", record->source.filename().wstring());
        tooltips["asset_inspector.source"] = record->source.wstring();
    }
    style_button(button(list, "asset_inspector.references", {.x = 0.0F, .y = y, .width = w, .height = 25.0F}, L"Find references",
                        [this, id] { send_asset({.action = AssetAction::FindReferences, .asset = id}); }),
                 Icon::Link, false, false, true);
    y += row;

    auto const procedural_parameter = [&](AssetAction action, std::string property, std::wstring title,
                                          std::variant<std::wstring, float> value) {
        auto const key = "asset_inspector.procedural." + property;
        label(list, key + ".label", {.x = 3.0F, .y = y, .width = w * .5F - 6.0F, .height = 25.0F}, title);
        Box const bounds{.x = w * .5F, .y = y, .width = w * .5F, .height = 25.0F};
        auto      commit = [this, id, action, property = std::move(property)](std::wstring next) {
            send_asset({.action = action, .asset = id, .property = property, .value = std::move(next)});
        };
        if (auto const* meters = std::get_if<float>(&value)) {
            distance_field(list, key, bounds, std::move(title), *meters, std::move(commit));
        } else {
            edit_field(list, key, bounds, std::move(title), std::get<std::wstring>(std::move(value)), std::move(commit));
        }
        y += row;
    };
    if (mesh && mesh->terrain) {
        auto const& terrain = *mesh->terrain;
        label(list, "asset_inspector.terrain.title", {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 25.0F}, L"Terrain", text, true);
        y += row;
        y = build_terrain_properties(list, w, y, mesh, id, 0U, wide(record->name));
        label(list, "asset_inspector.terrain.sculpt", {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 25.0F}, L"Sculpt", text, true);
        y += row;
        constexpr std::array modes{L"Raise", L"Lower", L"Smooth", L"Flatten"};
        for (unsigned mode = 0U; mode < modes.size(); ++mode) {
            auto const key = "asset_inspector.terrain.mode." + std::to_string(mode);
            style_button(
                button(
                    list, key, {.x = static_cast<float>(mode) * (w + 3.0F) / 4.0F, .y = y, .width = (w - 9.0F) / 4.0F, .height = 25.0F},
                    modes[mode],
                    [this, state = tab.asset_state, mode] {
                        state->terrain_brush.mode = static_cast<assets::TerrainBrushMode>(mode);
                        request();
                    },
                    true, false, Role::Toggle, view.terrain_brush.mode == static_cast<assets::TerrainBrushMode>(mode) ? L"On" : L"Off"),
                Icon::None, view.terrain_brush.mode == static_cast<assets::TerrainBrushMode>(mode));
        }
        y += row;
        struct BrushField {
            char const*    key;
            wchar_t const* title;
            float assets::TerrainBrush::* member;
        };
        constexpr std::array brush_fields{BrushField{"x", L"Center X", &assets::TerrainBrush::x_m},
                                          BrushField{"z", L"Center Z", &assets::TerrainBrush::z_m},
                                          BrushField{"radius", L"Radius", &assets::TerrainBrush::radius_m},
                                          BrushField{"strength", L"Height per dab", &assets::TerrainBrush::strength_m},
                                          BrushField{"target", L"Flatten height", &assets::TerrainBrush::target_height_m}};
        for (auto const& field : brush_fields) {
            if (field.member == &assets::TerrainBrush::target_height_m && view.terrain_brush.mode != assets::TerrainBrushMode::Flatten) {
                continue;
            }
            auto const key = "asset_inspector.terrain.brush." + std::string(field.key);
            label(list, key + ".label", {.x = 3.0F, .y = y, .width = w * .5F - 6.0F, .height = 25.0F}, field.title);
            distance_field(list, key, {.x = w * .5F, .y = y, .width = w * .5F, .height = 25.0F}, field.title,
                           view.terrain_brush.*field.member, [this, state = tab.asset_state, member = field.member](std::wstring next) {
                               float const value = scene::parse_finite_number(utf8(next));
                               if ((member == &assets::TerrainBrush::radius_m && value <= 0.0F) ||
                                   (member == &assets::TerrainBrush::strength_m && value < 0.0F)) {
                                   throw std::invalid_argument("Brush radius must be positive and height per dab cannot be negative.");
                               }
                               state->terrain_brush.*member = value;
                               request();
                           });
            y += row;
        }
        auto map = node("asset_inspector.terrain.map", Role::Image, {.x = 0.0F, .y = y, .width = w, .height = 180.0F},
                        L"Terrain heightfield — drag to sculpt");
        map.focusable = true;
        tooltips[map.id] =
            L"Drag to preview a stroke. Release to apply it as one undo step; Escape cancels. Brush sizes use terrain-local metres.";
        auto const map_bounds = [](Box const& box, assets::TerrainSource const& source) {
            float const scale = std::min(box.width / source.width_m, box.height / source.depth_m);
            return Box{.x = box.x + (box.width - source.width_m * scale) * .5F,
                       .y = box.y + (box.height - source.depth_m * scale) * .5F,
                       .width = source.width_m * scale,
                       .height = source.depth_m * scale};
        };
        auto source = std::shared_ptr<assets::TerrainSource const>(record->payload_data(), &terrain);
        map.on_paint = [source, state = tab.asset_state, map_bounds](Item const& item, DrawList& out) {
            auto const& preview = state->terrain_stroke ? state->terrain_stroke->preview : *source;
            auto const  box = map_bounds(item.bounds, preview);
            surface(out, item.bounds, canvas, true);
            float minimum = 0.0F, maximum = 0.0F;
            if (!preview.heights.empty()) {
                auto const extent = std::ranges::minmax(preview.heights);
                minimum = extent.min;
                maximum = extent.max;
            }
            constexpr unsigned samples = 32U;
            for (unsigned z = 0U; z < samples; ++z) {
                for (unsigned x = 0U; x < samples; ++x) {
                    auto const  column = x * (preview.columns - 1U) / (samples - 1U);
                    auto const  row = z * (preview.rows - 1U) / (samples - 1U);
                    float const height =
                        preview.heights.empty() ? 0.0F : preview.heights[static_cast<std::size_t>(row) * preview.columns + column];
                    float const value = maximum > minimum ? (height - minimum) / (maximum - minimum) : .5F;
                    out.rectangle({.x = box.x + box.width * static_cast<float>(x) / samples,
                                   .y = box.y + box.height * static_cast<float>(z) / samples,
                                   .width = box.width / samples + .5F,
                                   .height = box.height / samples + .5F},
                                  {.r = .15F + .45F * value, .g = .20F + .5F * value, .b = .17F + .4F * value, .a = 1.0F});
                }
            }
            auto const& brush = state->terrain_brush;
            float const radius = brush.radius_m / preview.width_m * box.width;
            float const x = box.x + (brush.x_m / preview.width_m + .5F) * box.width;
            float const z = box.y + (brush.z_m / preview.depth_m + .5F) * box.height;
            out.push_clip(box);
            out.rectangle({.x = x - radius, .y = z - radius, .width = radius * 2.0F, .height = radius * 2.0F},
                          {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F}, radius, accent);
            out.pop_clip();
        };
        map.on_input = [this, id, source, state = tab.asset_state, map_bounds](Item& item, InputEvent const& event) {
            if (state->terrain_stroke &&
                (event.type == InputType::PointerCancel || (event.type == InputType::KeyDown && event.key == VK_ESCAPE))) {
                state->terrain_stroke.reset();
                request();
                return InputReply::Release;
            }
            auto const& current = state->terrain_stroke ? *state->terrain_stroke->source : *source;
            auto const  box = map_bounds(item.bounds, current);
            bool const  begin = event.type == InputType::PointerDown && event.button == PointerButton::Left && box.contains(event.position);
            bool const  finish = state->terrain_stroke && event.type == InputType::PointerUp && event.button == PointerButton::Left;
            if (begin || finish || (state->terrain_stroke && event.type == InputType::PointerMove)) {
                try {
                    if (begin) {
                        flush_edit();
                        state->terrain_stroke = AssetDocumentViewState::TerrainStroke{
                            .source = source, .preview = *source, .brush = state->terrain_brush, .points = {}};
                    }
                    auto&                            stroke = *state->terrain_stroke;
                    assets::TerrainStrokePoint const point{((event.position.x - box.x) / box.width - .5F) * current.width_m,
                                                           ((event.position.y - box.y) / box.height - .5F) * current.depth_m};
                    state->terrain_brush.x_m = point[0];
                    state->terrain_brush.z_m = point[1];
                    if (stroke.points.empty() || stroke.points.back() != point) {
                        stroke.points.push_back(point);
                        auto preview = *stroke.source;
                        static_cast<void>(assets::sculpt_terrain_stroke(preview, stroke.brush, stroke.points));
                        stroke.preview = std::move(preview);
                    }
                    if (finish) {
                        auto completed = std::move(stroke);
                        state->terrain_stroke.reset();
                        send_asset({.action = AssetAction::SculptTerrain,
                                    .asset = id,
                                    .terrain_brush = completed.brush,
                                    .terrain_stroke = std::move(completed.points),
                                    .terrain_stroke_source = std::move(completed.source)});
                    }
                    request();
                    return finish ? InputReply::Release : begin ? InputReply::Capture : InputReply::Handled;
                } catch (std::exception const& error) {
                    state->terrain_stroke.reset();
                    this->status = wide(error.what());
                    request();
                    return InputReply::Release;
                }
            }
            return InputReply::Ignored;
        };
        list.add(std::move(map));
        y += 187.0F;
        button(list, "asset_inspector.terrain.stroke", {.x = 0.0F, .y = y, .width = w * .6F - 3.0F, .height = 25.0F}, L"Apply brush",
               [this, id, state = tab.asset_state] {
                   send_asset({.action = AssetAction::SculptTerrain, .asset = id, .terrain_brush = state->terrain_brush});
               });
        button(list, "asset_inspector.terrain.clear", {.x = w * .6F, .y = y, .width = w * .4F, .height = 25.0F}, L"Clear heights",
               [this, id] { send_asset({.action = AssetAction::SetTerrainParameter, .asset = id, .property = "clear_heights"}); });
        y += row;
    }
    if (mesh) {
        std::size_t triangles = 0;
        for (auto const& primitive : mesh->primitives) {
            if (primitive.mesh) {
                triangles += primitive.mesh->indices.size() / 3ULL;
            }
        }
        readout("asset_inspector.triangles", L"Triangles", std::to_wstring(triangles));
        static constexpr std::array collision_modes{L"None",        L"Box bounds",           L"Static triangles",    L"Sphere",
                                                    L"Convex hull", L"Convex decomposition", L"Simplified triangles"};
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
                                                           send_asset({.action = AssetAction::SetMeshCollision,
                                                                       .asset = id,
                                                                       .collision = static_cast<assets::SharedCollision>(mode)});
                                                       }});
                                }
                                open_menu("menu.asset.mesh_collision", anchor->bounds, std::move(choices));
                            }),
                     Icon::None, false, false, false, true);
        y += row;
        if (mesh->collision != assets::SharedCollision::None) {
            button(
                list, "asset_inspector.show_collision", {.x = 0.F, .y = y, .width = w * .55F - 3.F, .height = 25.F}, L"Show collision",
                [this, state = tab.asset_state] {
                    state->show_collision = !state->show_collision;
                    request();
                },
                true, false, Role::Toggle, view.show_collision ? L"On" : L"Off");
            button(
                list, "asset_inspector.regenerate_collision", {.x = w * .55F, .y = y, .width = w * .45F, .height = 25.F}, L"Regenerate",
                [this, state = tab.asset_state] {
                    state->show_collision = state->regenerate_collision = true;
                    request();
                },
                !live_asset_preview.collision_pending);
            y += row;
            if (view.show_collision) {
                readout("asset_inspector.collision_status", L"Collision", wide(live_asset_preview.collision_status));
            }
        }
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
            distance_field(list, "asset_inspector.collision_padding", {.x = w * .5f, .y = y, .width = w * .5f, .height = 25.0F},
                           L"Bounds padding", mesh->collision_padding_m, [this, id](std::wstring value) {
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
            auto const  edit = [id, slot_id = slot.identifier()](AssetId reference) {
                return AssetEvent{.action = AssetAction::SetMeshSlotMaterial, .asset = id, .reference = reference, .property = slot_id};
            };
            asset_drop_targets.push_back({widget_id, L"Preview material · " + wide(slot.name), material_kind, edit});
            label(list, widget_id + ".label", {.x = 3.0F, .y = y, .width = w * .40f - 7.0F, .height = 25.0F}, wide(slot.name));
            style_button(button(list, widget_id, {.x = w * .40F, .y = y, .width = w * .60F, .height = 25.0F},
                                asset_name(native_assets(), slot.material, L"None"),
                                [this, edit, widget_id] {
                                    auto const choose = [this, edit](AssetId reference) { send_asset(edit(reference)); };
                                    open_asset_choices(
                                        "menu.asset.mesh_slot", widget_id,
                                        [](AssetRecord const& candidate) { return material_kind(candidate.kind()); }, choose,
                                        {{.id = "asset.choice.clear", .label = L"None", .choose = [choose] { choose({}); }}});
                                }),
                         Icon::None, false, false, false, true);
            y += row;
        }
    }
    if (material) {
        auto const select_mesh = [this, state = tab.asset_state](AssetId selection) {
            state->material_preview.mesh = selection;
            request();
        };
        auto const& preview = view.material_preview;
        style_button(button(list, "asset_inspector.preview_mesh", {0.F, y, w - 98.F, 25.F},
                            L"Preview  " + asset_name(native_assets(), preview.mesh, L"Sphere"),
                            [this, select_mesh] {
                                open_asset_choices(
                                    "menu.material.preview", "asset_inspector.preview_mesh",
                                    [](AssetRecord const& entry) { return entry.kind() == AssetKind::StaticMesh; }, select_mesh,
                                    {{.id = "asset.choice.preview_sphere", .label = L"Preview sphere", .choose = [select_mesh] {
                                          select_mesh({});
                                      }}});
                            }),
                     Icon::None, false, false, false, true);
        button(
            list, "asset_inspector.preview_light", {w - 94.F, y, 94.F, 25.F}, L"Backlight",
            [this, state = tab.asset_state] {
                state->material_preview.backlight = !state->material_preview.backlight;
                request();
            },
            true, preview.backlight, Role::Toggle, preview.backlight ? L"On" : L"Off");
        y += row;
        auto const set_parameter = [this, id](std::string property, std::optional<std::wstring> value) {
            send_asset(
                {.action = AssetAction::SetMaterialParameter, .asset = id, .property = std::move(property), .value = std::move(value)});
        };
        if (instance) {
            style_button(
                button(list, "asset_inspector.parent", {.x = 0.0F, .y = y, .width = w - 80.F, .height = 25.0F},
                       L"Parent  " + asset_name(native_assets(), instance->parent, L"None"),
                       [this, id] {
                           open_asset_choices(
                               "menu.asset.parent", "asset_inspector.parent",
                               [id](AssetRecord const& candidate) { return candidate.id != id && material_kind(candidate.kind()); },
                               [this, id](AssetId reference) {
                                   send_asset({.action = AssetAction::SetMaterialParent, .asset = id, .reference = reference});
                               });
                       }),
                Icon::Link, false, false, false, true);
            button(
                list, "asset_inspector.sources", {.x = w - 76.F, .y = y, .width = 76.F, .height = 25.F}, L"Sources",
                [this, state = tab.asset_state] {
                    state->show_material_sources = !state->show_material_sources;
                    request();
                },
                true, view.show_material_sources, Role::Toggle, view.show_material_sources ? L"On" : L"Off");
            y += row;
            std::wstring chain;
            for (auto const source : sources.chain) {
                if (!chain.empty())
                    chain += L" → ";
                chain += asset_name(native_assets(), source, L"");
            }
            tooltips["asset_inspector.parent"] = chain;
            if (view.show_material_sources) {
                auto const height =
                    std::ceil(ui::measure_text(chain, w - 8.F, ui_style->role(TextRole::Control), TextOverflow::Wrap).height) + 6.F;
                label(list, "asset_inspector.chain", {.x = 4.F, .y = y, .width = w - 8.F, .height = height}, chain, muted, false,
                      TextOverflow::Wrap);
                y += height;
            }
        }
        auto const show_source = [&](std::string const& widget, MaterialProperty property) {
            if (!instance)
                return;
            auto const source = sources.properties.at(static_cast<unsigned>(property));
            auto const description = source == id ? std::wstring(L"Local override") : L"From " + asset_name(native_assets(), source, L"");
            auto&      tip = tooltips[widget];
            tip = tip.empty() ? description : description + L"\n" + tip;
            if (view.show_material_sources) {
                label(list, widget + ".source", {.x = 4.F, .y = y, .width = w - 8.F, .height = 18.F}, description,
                      source == id ? accent : muted);
                y += 20.F;
            }
        };
        std::string const model_id = "asset_inspector.scattering_model";
        bool const        inherited_model = sources.properties[static_cast<unsigned>(MaterialProperty::Hair)] != id;
        float const       model_reset_width = instance && !inherited_model ? 27.F : 0.F;
        auto const        change_model = [set_parameter](std::optional<std::wstring> value) {
            set_parameter(std::string(assets::material_property_metadata(MaterialProperty::Hair).name), std::move(value));
        };
        label(list, model_id + ".title", {.x = 4.F, .y = y, .width = w * .49F - 6.F, .height = 25.F}, L"Scattering model",
              inherited_model ? muted
              : instance      ? accent
                              : text);
        auto& model = button(list, model_id, {.x = w * .49F, .y = y, .width = w * .51F - model_reset_width, .height = 25.F},
                             hair ? L"Hair" : L"Surface", [this, model_id, change_model, hair, inherited_model] {
                                 if (auto const* anchor = tree.find(model_id)) {
                                     open_menu("menu.asset.scattering_model", anchor->bounds,
                                               {{.id = "asset.scattering_model.surface",
                                                 .label = L"Surface",
                                                 .choose = [change_model] { change_model(L"false"); },
                                                 .enabled = hair || inherited_model},
                                                {.id = "asset.scattering_model.hair",
                                                 .label = L"Hair",
                                                 .choose = [change_model] { change_model(L"true"); },
                                                 .enabled = !hair || inherited_model}});
                                 }
                             });
        style_button(model, Icon::None, false, false, false, true);
        if (model_reset_width > 0.F) {
            style_button(button(list, model_id + ".reset", {.x = w - 25.F, .y = y, .width = 25.F, .height = 25.F},
                                L"Reset scattering model to parent", [change_model] { change_model(std::nullopt); }),
                         Icon::Reset, false, true, true);
        }
        y += row;
        show_source(model_id, MaterialProperty::Hair);
        constexpr std::array            section_names{L"Surface", L"Optics", L"Thin film", L"Reflection", L"Hair"};
        constexpr std::array            surface_groups{0U, 1U, 2U, 3U};
        constexpr std::array            hair_groups{4U, 0U};
        std::span<unsigned const> const groups = hair ? std::span<unsigned const>{hair_groups} : surface_groups;
        for (auto const group : groups) {
            bool const open = view.sections[group];
            auto&      section = button(
                list, key("asset_inspector.section", group), {.x = 0.0F, .y = y, .width = w, .height = 25.0F}, section_names[group],
                [this, group, state = tab.asset_state] {
                    state->sections[group] = !state->sections[group];
                    request();
                },
                true, false, Role::Toggle, open ? L"Expanded" : L"Collapsed");
            style_button(section, open ? Icon::ChevronDown : Icon::ChevronRight);
            y += row;
            if (!open) {
                continue;
            }
            for (auto const i : material_order) {
                bool const is_binding = assets::is_material_texture(static_cast<MaterialProperty>(i));
                auto const owner = is_binding && !hair ? static_cast<unsigned>(binding_properties[i - first_binding]) : i;
                if (section_for(owner) != group) {
                    continue;
                }
                auto const  property_id = static_cast<assets::MaterialProperty>(i);
                auto const& metadata = assets::material_properties[i];
                auto const  property = std::string(metadata.name);
                auto const  widget_id = "asset_inspector.material." + property;
                bool const  inherited = sources.properties[i] != id;
                bool const  editable =
                    property_id != MaterialProperty::Opacity || authored.surface.alpha_blend || authored.surface.alpha_cutoff > 0.F;
                auto const value_color = !editable || inherited ? muted : instance ? accent : text;
                auto const title =
                    hair && property_id == MaterialProperty::BaseColorTexture
                        ? L"Coverage map (alpha)"
                        : std::wstring(metadata.label) + (metadata.unit == assets::MaterialPropertyUnit::Luminance       ? L" (cd/m\u00b2)"
                                                          : metadata.unit == assets::MaterialPropertyUnit::InverseMeters ? L" (m⁻¹)"
                                                          : metadata.unit == assets::MaterialPropertyUnit::Degrees       ? L" (°)"
                                                                                                                         : L"");
                if (is_binding) {
                    auto const binding = authored.textures.at(i - first_binding);
                    auto const edit = [id, property](assets::AssetTextureBinding value) {
                        return AssetEvent{.action = AssetAction::SetMaterialTexture,
                                          .asset = id,
                                          .reference = value.texture,
                                          .property = property,
                                          .value = std::wstring{},
                                          .texture_binding = value};
                    };
                    auto const apply = [this, edit](assets::AssetTextureBinding value) { send_asset(edit(value)); };
                    auto const drop = [edit, binding](AssetId reference) {
                        auto value = binding;
                        value.texture = reference;
                        // A new slot assignment replaces every input of an imported recipe.
                        value.metallic_roughness.reset();
                        return edit(value);
                    };
                    auto const assign = [this, drop](AssetId reference) { send_asset(drop(reference)); };
                    auto const texture_kind = [](AssetKind kind) { return kind == AssetKind::Texture2D; };
                    asset_drop_targets.push_back({widget_id, L"Preview texture · " + title, texture_kind, drop});
                    label(list, widget_id + ".title", {.x = 4.0F, .y = y, .width = w - 4.0F, .height = 15.0F}, title, value_color);
                    auto& select =
                        button(list, widget_id, {.x = 0.0F, .y = y + 16.0F, .width = w - 66.0F, .height = 22.0F},
                               asset_name(native_assets(), binding.texture, L"Choose texture…"),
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
                    if (auto const& recipe = binding.metallic_roughness) {
                        auto const& channels = recipe->channels;
                        auto const  metal = recipe->metallic_texture ? recipe->metallic_texture : binding.texture;
                        tooltips[widget_id] =
                            std::format(L"Roughness · {}{}\nMetallic · {}\nLinear channels · {}", channels.invert_roughness ? L"1 − " : L"",
                                        channel_source(native_assets(), binding.texture, channels.roughness),
                                        channel_source(native_assets(), metal, channels.metallic),
                                        recipe->metallic_mapping ? L"Independent metallic mapping" : L"Shared UV and sampler");
                    }
                    auto const options_id = widget_id + ".sampling";
                    auto&      options = button(
                        list, options_id, {.x = w - 62.0F, .y = y + 16.0F, .width = 62.0F, .height = 22.0F},
                        L"UV " + std::to_wstring(binding.texcoord) + (binding.transform == assets::TextureTransform{} ? L"" : L" *"),
                        [this, options_id, binding, apply, property_id] {
                            auto const* anchor = tree.find(options_id);
                            if (!anchor) {
                                return;
                            }
                            std::vector<MenuItem> settings;
                            if (property_id == MaterialProperty::MetallicRoughnessTexture) {
                                settings.push_back(
                                    {.id = "asset.binding.channels",
                                     .label = L"Texture channels…",
                                     .choose = [this, options_id, binding, apply] {
                                         auto const* target = tree.find(options_id);
                                         if (!target)
                                             return;
                                         auto channels = channel_choices(binding, apply, [this, options_id](auto choose) {
                                             open_asset_choices(
                                                 "menu.asset.metallic_source", options_id,
                                                 [](AssetRecord const& record) { return record.kind() == AssetKind::Texture2D; },
                                                 std::move(choose));
                                         });
                                         open_menu("menu.asset.channels", target->bounds, std::move(channels));
                                     }});
                                settings.push_back({.id = "asset.binding.product",
                                                    .label = L"Product compression…",
                                                    .choose = [this, options_id, binding, apply] {
                                                        if (auto const* target = tree.find(options_id))
                                                            open_menu("menu.asset.product", target->bounds,
                                                                      product_choices(binding, apply));
                                                    }});
                            }
                            auto const add_mapping = [this](std::vector<MenuItem>& items, auto mapping, auto commit) {
                                for (unsigned channel = 0U; channel < 2U; ++channel) {
                                    auto value = mapping;
                                    value.texcoord = channel;
                                    items.push_back({.id = key("asset.binding.uv", channel),
                                                     .label = L"UV channel " + std::to_wstring(channel),
                                                     .choose = [commit, value] { commit(value); },
                                                     .enabled = mapping.texcoord != channel});
                                }
                                constexpr std::array address_modes{L"Repeat", L"Clamp", L"Mirror"};
                                for (unsigned mode = 0U; mode < address_modes.size(); ++mode) {
                                    auto const address = static_cast<assets::TextureAddress>(mode);
                                    auto       u = mapping;
                                    u.address_u = address;
                                    auto v = mapping;
                                    v.address_v = address;
                                    items.push_back({.id = key("asset.binding.u", mode),
                                                     .label = std::wstring(L"U wrap · ") + address_modes[mode],
                                                     .choose = [commit, u] { commit(u); },
                                                     .enabled = address != mapping.address_u});
                                    items.push_back({.id = key("asset.binding.v", mode),
                                                     .label = std::wstring(L"V wrap · ") + address_modes[mode],
                                                     .choose = [commit, v] { commit(v); },
                                                     .enabled = address != mapping.address_v});
                                }
                                constexpr std::array filters{L"Linear", L"Nearest"};
                                for (unsigned mode = 0U; mode < filters.size(); ++mode) {
                                    auto const filter = static_cast<assets::TextureFilter>(mode);
                                    auto       minification = mapping;
                                    minification.sampling.minification = filter;
                                    auto magnification = mapping;
                                    magnification.sampling.magnification = filter;
                                    items.push_back({.id = key("asset.binding.minification", mode),
                                                     .label = std::wstring(L"Minification · ") + filters[mode],
                                                     .choose = [commit, minification] { commit(minification); },
                                                     .enabled = filter != mapping.sampling.minification});
                                    items.push_back({.id = key("asset.binding.magnification", mode),
                                                     .label = std::wstring(L"Magnification · ") + filters[mode],
                                                     .choose = [commit, magnification] { commit(magnification); },
                                                     .enabled = filter != mapping.sampling.magnification});
                                }
                                constexpr std::array mip_filters{L"Linear", L"Nearest", L"None"};
                                for (unsigned mode = 0U; mode < mip_filters.size(); ++mode) {
                                    auto value = mapping;
                                    value.sampling.mipmaps = static_cast<assets::TextureMipFilter>(mode);
                                    items.push_back({.id = key("asset.binding.mipmaps", mode),
                                                     .label = std::wstring(L"Mip filtering · ") + mip_filters[mode],
                                                     .choose = [commit, value] { commit(value); },
                                                     .enabled = value.sampling.mipmaps != mapping.sampling.mipmaps});
                                }
                                items.push_back({.id = "asset.binding.offset",
                                                 .label = std::format(L"Offset · {:.3g}, {:.3g}…", mapping.transform.offset[0],
                                                                      mapping.transform.offset[1]),
                                                 .choose = [this, mapping, commit] {
                                                     ask_asset_text(L"UV offset (U, V)",
                                                                    std::format(L"{:.9g}, {:.9g}", mapping.transform.offset[0],
                                                                                mapping.transform.offset[1]),
                                                                    [value = mapping, commit](std::wstring text_value) mutable {
                                                                        value.transform.offset = texture_pair(text_value);
                                                                        commit(value);
                                                                    });
                                                 }});
                                items.push_back({.id = "asset.binding.scale",
                                                 .label = std::format(L"Scale · {:.3g}, {:.3g}…", mapping.transform.scale[0],
                                                                      mapping.transform.scale[1]),
                                                 .choose = [this, mapping, commit] {
                                                     ask_asset_text(L"UV scale (U, V)",
                                                                    std::format(L"{:.9g}, {:.9g}", mapping.transform.scale[0],
                                                                                mapping.transform.scale[1]),
                                                                    [value = mapping, commit](std::wstring text_value) mutable {
                                                                        value.transform.scale = texture_pair(text_value);
                                                                        commit(value);
                                                                    });
                                                 }});
                                items.push_back(
                                    {.id = "asset.binding.rotation",
                                     .label = std::format(L"Rotation · {:.3g}°…", DirectX::XMConvertToDegrees(mapping.transform.rotation)),
                                     .choose = [this, mapping, commit] {
                                         ask_asset_text(L"UV rotation (degrees)",
                                                        std::format(L"{:.9g}", DirectX::XMConvertToDegrees(mapping.transform.rotation)),
                                                        [value = mapping, commit](std::wstring text_value) mutable {
                                                            value.transform.rotation =
                                                                DirectX::XMConvertToRadians(scene::parse_finite_number(utf8(text_value)));
                                                            commit(value);
                                                        });
                                     }});
                                items.push_back({.id = "asset.binding.transform_reset",
                                                 .label = L"Reset UV transform",
                                                 .choose =
                                                     [value = mapping, commit]() mutable {
                                                         value.transform = {};
                                                         commit(value);
                                                     },
                                                 .enabled = mapping.transform != assets::TextureTransform{}});
                            };
                            if (property_id == MaterialProperty::MetallicRoughnessTexture) {
                                auto recipe = binding.metallic_roughness.value_or(assets::MetallicRoughnessExpression{});
                                settings.push_back(
                                    {.id = "asset.binding.metallic_mapping",
                                     .label = recipe.metallic_mapping ? L"Metallic mapping · Independent…" : L"Metallic mapping · Shared…",
                                     .choose =
                                         [this, options_id, binding, recipe, apply, add_mapping] {
                                             auto const* target = tree.find(options_id);
                                             if (!target)
                                                 return;
                                             std::vector<MenuItem> choices;
                                             choices.push_back({.id = "asset.metallic.share",
                                                                .label = L"Use roughness mapping",
                                                                .choose =
                                                                    [value = binding, apply]() mutable {
                                                                        auto& expression = *value.metallic_roughness;
                                                                        expression.metallic_mapping.reset();
                                                                        if (expression.metallic_texture == value.texture)
                                                                            expression.metallic_texture = {};
                                                                        apply(value);
                                                                    },
                                                                .enabled = recipe.metallic_mapping.has_value()});
                                             add_mapping(choices, recipe.metallic_mapping.value_or(assets::texture_mapping(binding)),
                                                         [binding, recipe, apply](assets::TextureMapping mapping) {
                                                             auto  value = binding;
                                                             auto& expression = value.metallic_roughness.emplace(recipe);
                                                             if (!expression.metallic_texture)
                                                                 expression.metallic_texture = value.texture;
                                                             expression.metallic_mapping = mapping;
                                                             apply(value);
                                                         });
                                             open_menu("menu.asset.metallic_mapping", target->bounds, std::move(choices));
                                         },
                                     .enabled = recipe.channels.roughness != assets::RoughnessChannel::One &&
                                                recipe.channels.metallic != assets::RoughnessChannel::One});
                            }
                            add_mapping(settings, binding, apply);
                            open_menu("menu.asset.texture_sampling", anchor->bounds, std::move(settings));
                        },
                        static_cast<bool>(binding.texture));
                    style_button(options, Icon::None, false, false, false, true);
                    y += 39.0F;
                    show_source(widget_id, property_id);
                    continue;
                }
                auto const change = [set_parameter, property](std::optional<std::wstring> value) {
                    set_parameter(property, std::move(value));
                };
                auto const  value = assets::material_property_value(authored.surface, property_id);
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
                    if (metadata.unit == assets::MaterialPropertyUnit::InverseStrandRadii) {
                        edit_field(list, widget_id, row_field, title, rgb_text,
                                   [change](std::wstring result) { change(std::move(result)); });
                    } else {
                        auto& pick = button(
                            list, widget_id, row_field, title,
                            [this, change, rgb_text, title] {
                                ask_asset_text(title + L" (linear RGB)", rgb_text,
                                               [change](std::wstring result) { change(std::move(result)); });
                            },
                            true, false, Role::Button, inherited ? L"Inherited: " + rgb_text : rgb_text);
                        pick.on_paint = [fill = display_color(*color), rgb_text,
                                         control_style = ui_style->role(TextRole::Control)](Item const& item, DrawList& out) {
                            auto const b = item.bounds;
                            surface(out, b, item.hovered ? selected : State::field, item.focused);
                            out.rectangle({.x = b.x + 4.0F, .y = b.y + 4.0F, .width = 20.0F, .height = b.height - 8.0F}, fill, 4.0F,
                                          border);
                            caption(out, {.x = b.x + 29.0F, .y = b.y, .width = b.width - 34.0F, .height = b.height}, rgb_text,
                                    control_style);
                        };
                    }
                } else if (auto const* numeric = std::get_if<float>(&value)) {
                    label(list, widget_id + ".title", {.x = 4.0F, .y = y, .width = label_width, .height = 25.0F}, title, value_color);
                    auto const commit = [change](std::wstring result) { change(std::move(result)); };
                    if (metadata.unit == assets::MaterialPropertyUnit::Meters) {
                        distance_field(list, widget_id, row_field, title, *numeric, commit, editable);
                    } else {
                        edit_field(list, widget_id, row_field, title, number(*numeric), commit, editable);
                    }
                }
                std::wstring_view coverage_hint;
                if (property_id == MaterialProperty::AlphaBlend) {
                    coverage_hint = L"Blend opacity and base-color alpha with surfaces behind this material.";
                } else if (property_id == MaterialProperty::AlphaCutoff) {
                    coverage_hint = L"Discard pixels below this alpha; 0 disables masking.";
                } else if (property_id == MaterialProperty::Opacity) {
                    coverage_hint = editable ? L"Multiplies base-color alpha for blending or masking."
                                             : L"Enable Alpha blending or set a Mask cutoff to use opacity.";
                } else if (property_id == MaterialProperty::DisplacementSteps) {
                    coverage_hint = L"Subdivide static triangles and move them using Height map and Bump height. "
                                    L"Use 0 for bump shading or 1–6 steps. Oversized meshes keep bump shading.";
                } else if (property_id == MaterialProperty::RecessedDisplacement) {
                    coverage_hint = L"With subdivision, keep the top of the 0–1 height range on the mesh and recess lower values. "
                                    L"Negative Bump height reverses the map.";
                } else if (property_id == MaterialProperty::InterfaceIor) {
                    coverage_hint =
                        L"Inside IOR divided by outside IOR. The outward geometric normal points outside. Zero uses the standard material optics.";
                } else if (property_id == MaterialProperty::NullInterface) {
                    coverage_hint =
                        L"Pass through the surface without reflection or a scattering bounce. Explicit media change at the boundary in path transport.";
                } else if (property_id == MaterialProperty::MediumInterface) {
                    coverage_hint =
                        L"Use the authored inside and outside medium coefficients at this boundary. Coefficients are linear RGB per metre.";
                } else if (property_id == MaterialProperty::HairAbsorption) {
                    coverage_hint = L"Linear RGB absorption coefficients in inverse strand radii. Larger values absorb more light.";
                } else if (property_id == MaterialProperty::HairBetaM) {
                    coverage_hint = L"Controls highlights along the strand. Range 0.01 to 1.";
                } else if (property_id == MaterialProperty::HairBetaN) {
                    coverage_hint = L"Controls highlights around the strand. Range 0.01 to 1.";
                } else if (property_id == MaterialProperty::HairAlphaDegrees) {
                    coverage_hint = L"Cuticle tilt shifts the positions of highlights along the strand.";
                } else if (hair && property_id == MaterialProperty::IndexOfRefraction) {
                    coverage_hint = L"Index of refraction of the strand. Range 1 to 3.";
                }
                if (!coverage_hint.empty()) {
                    tooltips[widget_id] = coverage_hint;
                }
                if (reset_width > 0) {
                    style_button(button(list, widget_id + ".reset", {.x = w - 25.0F, .y = y, .width = 25.0F, .height = 25.0F},
                                        L"Reset " + title, [change] { change(std::nullopt); }),
                                 Icon::Reset, false, true, true);
                }
                y += row;
                show_source(widget_id, property_id);
            }
        }
    }
    if (image) {
        auto& cache = texture_metadata[id];
        if (cache.image_source.lock() != image->image || cache.image_dimensions.empty()) {
            cache.image_source = image->image;
            cache.image_dimensions = L"Unavailable";
            cache.image_width = cache.image_height = 0;
            if (image->extent.width) {
                cache.image_width = image->extent.width;
                cache.image_height = image->extent.height;
                cache.image_dimensions = std::format(L"{} \u00d7 {}", cache.image_width, cache.image_height);
            } else if (image->image) {
                try {
                    auto const dimensions = platform::texture_image_dimensions(image->image->bytes());
                    cache.image_width = dimensions.width;
                    cache.image_height = dimensions.height;
                    cache.image_dimensions = std::format(L"{} \u00d7 {}", dimensions.width, dimensions.height);
                } catch (std::exception const&) {
                    // Keep other import settings inspectable even if the preview cannot be decoded.
                }
            }
        }
        readout("asset_inspector.image_dimensions", L"Resolution", cache.image_dimensions);
        readout("asset_inspector.texture_size", L"Encoded size",
                image->image ? std::to_wstring(image->image->bytes().size()) + L" bytes" : L"No image");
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
        constexpr std::array groups{
            L"Unassigned",     L"Color",   L"Normal", L"Masks", L"Color with alpha", L"Occlusion", L"Metallic and roughness",
            L"Mixed channels", L"Preserve"};
        readout("asset_inspector.texture_group", L"Import group", groups.at(static_cast<unsigned>(image->group)));
        constexpr std::array limits{0U, 256U, 512U, 1024U, 2048U, 4096U, 8192U};
        auto const           index = std::ranges::find(limits, image->max_dimension);
        texture_setting("asset_inspector.max_dimension", L"Max dimension",
                        std::array{L"Source", L"256", L"512", L"1024", L"2048", L"4096", L"8192"},
                        std::array{L"0", L"256", L"512", L"1024", L"2048", L"4096", L"8192"},
                        index == limits.end() ? 0U : static_cast<unsigned>(index - limits.begin()), AssetAction::SetTextureLimit);
        auto const codec = wide(assets::texture_compression_label(image->compression));
        label(list, "asset_inspector.compression.label", {.x = 4.0F, .y = y, .width = w * .40f - 8.0F, .height = 25.0F}, L"Compression");
        style_button(
            button(list, "asset_inspector.compression", {.x = w * .40F, .y = y, .width = w * .60F, .height = 25.0F},
                   image->normal_selection       ? L"Auto · normal error"
                   : image->compression_override ? codec
                                                 : L"Auto (" + codec + L")",
                   [this, id, texture = *image] {
                       auto const* anchor = tree.find("asset_inspector.compression");
                       if (!anchor)
                           return;
                       std::vector<MenuItem> choices;
                       for (auto const& choice : assets::texture_compression_choices(texture)) {
                           choices.push_back(
                               {.id = "asset.compression." + choice.value,
                                .label = wide(choice.label),
                                .choose =
                                    [this, id, value = wide(choice.value)] {
                                        send_asset({.action = AssetAction::SetTextureCompression, .asset = id, .value = value});
                                    },
                                .enabled = choice.value == "automatic" || choice.value != assets::texture_compression_value(texture),
                                .tooltip = choice.value == "normal_error"
                                               ? L"Compare BC5 and BC7 with uncompressed XYZ on import. Starts at a 5° sampled limit."
                                               : L""});
                       }
                       open_menu("menu.asset.texture_compression", anchor->bounds, std::move(choices));
                   }),
            Icon::None, false, false, false, true);
        y += row;
        if (image->normal_selection) {
            auto const&    selection = *image->normal_selection;
            constexpr auto key = "asset_inspector.normal_limit";
            label(list, "asset_inspector.normal_limit.title", {4.F, y, w * .43F - 8.F, 25.F}, L"Angle limit (°)");
            edit_field(list, key, {w * .43F, y, w * .57F - 4.F, 25.F}, L"Sampled angle limit",
                       std::format(L"{:g}", selection.limit_degrees), [this, id](std::wstring next) {
                           send_asset({.action = AssetAction::SetTextureCompression,
                                       .asset = id,
                                       .property = "texture.normal_limit",
                                       .value = std::move(next)});
                       });
            tooltips[key] =
                L"Experimental, 0–180°. Compares cooked directions with linear RGBA8 XYZ before shading. Every mip center and one displaced trilinear sample per texel between levels.";
            y += row;
            auto const score = [&](assets::NormalProductError const& result) {
                if (result.sign_changes)
                    return std::format(L"{:.3f}° · {} Z sign changes", result.worst_degrees, result.sign_changes);
                return std::format(L"{:.3f}° · {}", result.worst_degrees,
                                   result.worst_degrees <= selection.limit_degrees ? L"Pass" : L"Over limit");
            };
            readout("asset_inspector.bc5_error", L"BC5 sampled", selection.negative_source ? L"Negative source Z" : score(selection.bc5));
            readout("asset_inspector.bc7_error", L"BC7 sampled", score(selection.bc7));
            readout("asset_inspector.normal_product", L"Selected", codec);
            bool const raw = image->compression == assets::TextureCompression::None;
            readout("asset_inspector.normal_cost", L"Mip payload", std::format(L"{} B", raw ? selection.xyz_bytes : selection.block_bytes));
            readout("asset_inspector.normal_saving", L"Saved vs XYZ",
                    std::format(L"{} B", raw ? 0 : selection.xyz_bytes - selection.block_bytes));
            tooltips["asset_inspector.normal_product"] =
                L"Smallest passing payload, then lowest sampled angle. A Z sign change disqualifies a format. Uncompressed XYZ wins if neither qualifies or saves space.";
        }
        if (image->compression == assets::TextureCompression::BC5)
            readout("asset_inspector.normal_encoding", L"Normal Z", L"Positive only (Z discarded)");
        button(
            list, "asset_inspector.mipmaps", {.x = 0.0F, .y = y, .width = w, .height = 25.0F}, L"Generate mipmaps",
            [this, id, next = !image->generate_mips] {
                send_asset({.action = AssetAction::SetTextureMipmaps, .asset = id, .value = std::wstring(next ? L"true" : L"false")});
            },
            true, false, Role::Toggle, image->generate_mips ? L"On" : L"Off");
        y += row;
    }
    if (environment_asset) {
        if (environment_asset->sky) {
            auto const& sky = *environment_asset->sky;
            label(list, "asset_inspector.sky.title", {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 25.0F}, L"Atmosphere", text, true);
            y += row;
            readout("asset_inspector.sky.sun", L"Illumination", L"Environment sun and moon");
            procedural_parameter(AssetAction::SetSkyParameter, "rayleigh_density", L"Air density",
                                 std::format(L"{:.6g}", sky.rayleigh_density));
            procedural_parameter(AssetAction::SetSkyParameter, "mie_density", L"Haze (Mie density)",
                                 std::format(L"{:.6g}", sky.mie_density));
            procedural_parameter(AssetAction::SetSkyParameter, "mie_anisotropy", L"Aerosol directionality",
                                 std::format(L"{:.6g}", sky.mie_anisotropy));
            procedural_parameter(AssetAction::SetSkyParameter, "ozone_density", L"Ozone density",
                                 std::format(L"{:.6g}", sky.ozone_density));
            button(
                list, "asset_inspector.sky.multiple_scattering", {.x = 0.0F, .y = y, .width = w, .height = 25.0F}, L"Multiple scattering",
                [this, id, next = !sky.multiple_scattering] {
                    send_asset({.action = AssetAction::SetSkyParameter,
                                .asset = id,
                                .property = "multiple_scattering",
                                .value = std::wstring(next ? L"true" : L"false")});
                },
                true, false, Role::Toggle, sky.multiple_scattering ? L"On" : L"Off");
            tooltips["asset_inspector.sky.multiple_scattering"] =
                L"Approximate higher-order scattering with an isotropic atmosphere model.";
            y += row;
            procedural_parameter(AssetAction::SetSkyParameter, "observer_altitude_m", L"Observer altitude", sky.observer_altitude_m);
            constexpr std::array channels{"ground.r", "ground.g", "ground.b"};
            constexpr std::array labels{L"Ground red", L"Ground green", L"Ground blue"};
            for (unsigned channel = 0U; channel < 3U; ++channel) {
                procedural_parameter(AssetAction::SetSkyParameter, channels[channel], labels[channel],
                                     std::format(L"{:.6g}", sky.ground_albedo[channel]));
            }
            procedural_parameter(AssetAction::SetSkyParameter, "cloud_coverage", L"Cloud cover (0–1)",
                                 std::format(L"{:.6g}", sky.cloud_coverage));
            procedural_parameter(AssetAction::SetSkyParameter, "cloud_height_m", L"Cloud altitude", sky.cloud_height_m);
            procedural_parameter(AssetAction::SetSkyParameter, "cloud_drift_mps", L"Wind speed (m/s)",
                                 std::format(L"{:.6g}", sky.cloud_drift_mps));
            procedural_parameter(AssetAction::SetSkyParameter, "star_strength", L"Star intensity",
                                 std::format(L"{:.6g}", sky.star_strength));
            procedural_parameter(AssetAction::SetSkyParameter, "night_exposure_ev", L"Night exposure (EV)",
                                 std::format(L"{:.6g}", sky.night_exposure_ev));
        } else {
            readout("asset_inspector.environment_bytes", L"HDR data", std::to_wstring(environment_asset->encoded.size()) + L" bytes");
        }
    }
    if (!dependencies.empty()) {
        label(list, "asset_inspector.dependencies", {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 25.0F}, L"Dependencies", text, true);
        y += row;
        for (auto const dependency : dependencies) {
            style_button(button(list, "asset_inspector.dep." + assets::asset_id_string(dependency),
                                {.x = 0.0F, .y = y, .width = w, .height = 25.0F}, asset_name(native_assets(), dependency, L"Missing asset"),
                                [this, dependency] { open_asset_document(dependency); }),
                         Icon::Link, false, false, true);
            y += row;
        }
    }
    controls.layout_scroll_content(list, view.y, y);
    scrollbar(dock, "asset_inspector.scroll", {.x = b.width - 11.0F, .y = area.y, .width = 9.0F, .height = area.height}, view.y, y);
}
} // namespace tajs::editor
