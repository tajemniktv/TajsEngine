#include "engine/assets/catalog.h"
#include "engine/assets/import_review.h"
#include "engine/core/tasks.h"
#include "editor/workspace_internal.h"
#include "editor/editor_shortcuts.h"
#include "engine/ui/controls/interactions.h"
#include "engine/ui/controls/collection.h"

#include "engine/platform/clipboard.h"
#include "engine/renderer/frame/settings_report.h"

#include "editor/scene_tools.h"
#include "engine/scene/authoring.h"
#include "engine/scene/component_edit.h"
#include "engine/scene/scene_instances.h"
#include "engine/assets/material_properties.h"
#include "engine/core/units.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <format>
#include <numeric>
#include <type_traits>

namespace tajs::editor {
using namespace ui;
using assets::MaterialPropertyRange;

namespace {
constexpr std::uint64_t mebibyte = 1024ULL * 1024ULL;
constexpr std::uint64_t gibibyte = 1024ULL * mebibyte;
constexpr auto          simulation_visibility_hint = L"Stop Simulate to change viewport visibility.";

std::wstring budget_value(std::uint64_t const bytes) {
    return std::format(L"{:.9g}", static_cast<double>(bytes) / static_cast<double>(gibibyte));
}

std::wstring cache_size(std::uint64_t const bytes) {
    if (!bytes) {
        return L"0 MiB";
    }
    if (bytes < mebibyte) {
        return std::format(L"{:.1f} KiB", static_cast<double>(bytes) / 1024.0);
    }
    if (bytes < gibibyte) {
        return std::format(L"{:.1f} MiB", static_cast<double>(bytes) / static_cast<double>(mebibyte));
    }
    return std::format(L"{:.2f} GiB", static_cast<double>(bytes) / static_cast<double>(gibibyte));
}

std::uint64_t read_budget(std::wstring_view const value, std::uint64_t const original) {
    if (value == budget_value(original)) {
        return original;
    }
    std::wstring const text(value);
    wchar_t*           end = nullptr;
    auto const         bytes = std::wcstold(text.c_str(), &end) * static_cast<long double>(gibibyte);
    if (end == text.c_str() || *end || !std::isfinite(bytes) || bytes < 1.0L || bytes >= std::ldexp(1.0L, 64)) {
        throw std::invalid_argument("Enter a positive cache budget in GiB.");
    }
    return static_cast<std::uint64_t>(bytes);
}

scene::LightProperties const* light_properties(scene::EntityRecord const& object) {
    return object.components.light ? &object.components.light->properties : nullptr;
}

std::optional<scene::LightKind> light_kind(scene::EntityRecord const& object) {
    return object.components.light ? std::optional(object.components.light->kind) : std::nullopt;
}

using RenderGroup = scene::RenderSettingGroup;
struct RenderCategory {
    RenderGroup    group;
    wchar_t const* name;
};
// Preserve group IDs when changing the display order.
constexpr std::array render_categories{
    RenderCategory{RenderGroup::Quality, L"Quality and limits"},
    RenderCategory{RenderGroup::Geometry, L"Geometry"},
    RenderCategory{RenderGroup::Lighting, L"Lighting"},
    RenderCategory{RenderGroup::Shadows, L"Shadows"},
    RenderCategory{RenderGroup::GlobalIllumination, L"Diffuse indirect"},
    RenderCategory{RenderGroup::Reflections, L"Specular indirect"},
    RenderCategory{RenderGroup::AmbientOcclusion, L"Ambient visibility"},
    RenderCategory{RenderGroup::PathTransport, L"Path transport"},
    RenderCategory{RenderGroup::PathReference, L"Path Reference"},
    RenderCategory{RenderGroup::Reconstruction, L"Reconstruction"},
    RenderCategory{RenderGroup::Presentation, L"Presentation"},
    RenderCategory{RenderGroup::Display, L"Display"},
    RenderCategory{RenderGroup::Implementation, L"Advanced"},
    RenderCategory{RenderGroup::Camera, L"Camera"},
};
static_assert(render_categories.size() == static_cast<std::size_t>(RenderGroup::PathReference) + 1U);

constexpr float      modified_filter_width = 114.F;
constexpr std::array field_names{L"Name",      L"X",       L"Y",           L"Z",           L"Red",        L"Green",      L"Blue",
                                 L"Intensity", L"Range",   L"Inner angle", L"Outer angle", L"Rotation X", L"Rotation Y", L"Rotation Z",
                                 L"Scale X",   L"Scale Y", L"Scale Z",     L"Width",       L"Height"};
constexpr std::array<std::string_view, static_cast<unsigned>(Field::Count)> field_properties{"name",
                                                                                             scene::local_position_properties[0ULL],
                                                                                             scene::local_position_properties[1ULL],
                                                                                             scene::local_position_properties[2ULL],
                                                                                             scene::light_color_properties[0ULL],
                                                                                             scene::light_color_properties[1ULL],
                                                                                             scene::light_color_properties[2ULL],
                                                                                             "light.intensity",
                                                                                             "light.range",
                                                                                             "light.inner_angle",
                                                                                             "light.outer_angle",
                                                                                             scene::local_rotation_properties[0ULL],
                                                                                             scene::local_rotation_properties[1ULL],
                                                                                             scene::local_rotation_properties[2ULL],
                                                                                             scene::local_scale_properties[0ULL],
                                                                                             scene::local_scale_properties[1ULL],
                                                                                             scene::local_scale_properties[2ULL],
                                                                                             "light.width",
                                                                                             "light.height"};

std::wstring color_code(DirectX::XMFLOAT3 color) {
    auto const convert = [](float linear) {
        linear = std::clamp(linear, 0.0F, 1.0F);
        auto const display = linear > .0031308F ? (1.055F * std::pow(linear, 1.0F / 2.4F) - .055F) : (linear * 12.92F);
        return static_cast<unsigned>(std::lround(display * 255.0F));
    };
    return std::format(L"#{:02X}{:02X}{:02X}", convert(color.x), convert(color.y), convert(color.z));
}

std::wstring level_label(core::LogLevel level) {
    constexpr std::array labels{L"Debug", L"Info", L"Warning", L"Error", L"Off"};
    return labels[static_cast<unsigned>(level)];
}

std::wstring log_line(core::LogRecord const& record) {
    auto const minutes = std::chrono::floor<std::chrono::seconds>(record.time);
    auto       contents = wide(record.message);
    std::ranges::replace_if(contents, [](wchar_t c) { return c == L'\r' || c == L'\n' || c == L'\t'; }, L' ');
    return std::format(L"{:%T}   {:7}   {:12}   {}", minutes, level_label(record.level), wide(record.subsystem), contents);
}
} // namespace

void Workspace::State::refresh_outliner() {
    visible_objects.clear();
    std::optional<unsigned> collapsed_depth;
    for (std::size_t i = 0ULL; i < outliner.size(); ++i) {
        auto const& row = outliner[i];
        if (scene_view().outliner_search.empty()) {
            if (collapsed_depth && row.depth > *collapsed_depth) {
                continue;
            }
            collapsed_depth.reset();
            if (row.expandable && scene_view().collapsed_entities.contains(row.entity)) {
                collapsed_depth = row.depth;
            }
        }
        if (scene_view().outliner_filter == OutlinerFilter::Visible && row.hidden) {
            continue;
        }
        if (scene_view().outliner_filter == OutlinerFilter::Hidden && !row.hidden) {
            continue;
        }
        if (matches(row.name, scene_view().outliner_search)) {
            visible_objects.push_back(i);
        }
    }
    request();
}

void Workspace::set_scene(scene::SceneDocument const& document, std::span<std::uint8_t const> hidden) {
    state_->active_camera_entity = document.active_camera;
    state_->active_environment_entity = document.active_environment;
    set_graph(document, hidden);
}

void Workspace::set_navigation(scene::NavigationSettings const* settings, std::wstring status, bool preview, bool busy) {
    if (settings) {
        state_->navigation_settings = scene::NavigationSettings{.bounds = settings->bounds,
                                                                .cell_m = settings->cell_m,
                                                                .agent_height_m = settings->agent_height_m,
                                                                .agent_radius_m = settings->agent_radius_m,
                                                                .step_m = settings->step_m,
                                                                .slope_degrees = settings->slope_degrees,
                                                                .exclusions = settings->exclusions};
    } else {
        state_->navigation_settings.reset();
    }
    state_->navigation_status = std::move(status);
    state_->navigation_preview = preview;
    state_->navigation_busy = busy;
    state_->request();
}

namespace {
std::wstring edit_source_in_context_label(assets::AssetDatabase const& catalog, assets::AssetId member_source,
                                          assets::AssetId placement_source) {
    // Direct editing opens a nested member's own Scene. In context we mount
    // the outer placement, whose source will own edits to that member.
    if (member_source != placement_source) {
        if (auto const* owner = catalog.find(placement_source))
            return L"Edit " + wide(owner->name) + L" in Context";
    }
    return L"Edit Source in Context";
}

std::wstring linked_change_label(scene::ScenePropertyOverride const& change) {
    auto const&                property = change.property;
    constexpr std::string_view prefix = "/components/";
    if (property.starts_with(prefix)) {
        auto const   end = property.find('/', prefix.size());
        auto const   component = std::string_view(property).substr(prefix.size(), end - prefix.size());
        std::wstring name;
        scene::for_each_authored_component([&](auto d) {
            if (component == d.field)
                name = wide(d.label);
        });
        if (end == std::string::npos)
            return (change.value ? L"Remove local " : L"Restore ") + name;
        auto field = wide(property.substr(end + 1));
        std::ranges::replace(field, L'_', L' ');
        return L"Revert " + name + L" · " + field;
    }
    if (property == "/basis")
        return L"Revert rotation and scale";
    if (property.starts_with("/position/") && property.back() >= '0' && property.back() <= '2')
        return std::wstring(L"Revert position ") + L"XYZ"[property.back() - '0'];
    return L"Revert " + wide(property.substr(1));
}
} // namespace

void Workspace::set_scene_instance_context(scene::EntityWorld const& authored, scene::ResolvedSceneGraph const& resolved,
                                           scene::EntityId source_placement) {
    auto& contexts = state_->scene_instance_context;
    contexts.clear();
    state_->local_source_entities.clear();
    authored.each<scene::LinkedSceneInstance, scene::NameComponent>([&](scene::EntityId id, scene::LinkedSceneInstance const& link,
                                                                        scene::NameComponent const& name) {
        std::size_t overrides = 0;
        for (auto const& entry : link.overrides) {
            overrides += entry.properties.size();
        }
        overrides += std::ranges::count_if(authored.bindings,
                                           [id](auto const& binding) { return binding.owner.entity == id && !binding.owner.path.empty(); });
        contexts.emplace(id, State::SceneInstanceContext{
                                 .source = link.source, .instance = id, .overrides = overrides, .instance_name = wide(name.value)});
    });
    for (auto const& address : resolved.unresolved) {
        if (auto owner = contexts.find(address.entity); owner != contexts.end())
            owner->second.unresolved.push_back(address);
    }
    for (auto const& origin : resolved.origins) {
        if (source_placement && origin.instance == source_placement && origin.path.size() == 1) {
            state_->local_source_entities.insert(origin.entity);
        }
        if (origin.entity == origin.instance) {
            continue;
        }
        auto const* instance = authored.try_get<scene::LinkedSceneInstance>(origin.instance);
        if (!instance) {
            continue;
        }
        auto const&                 link = *instance;
        State::SceneInstanceContext context{.source = origin.path.empty() ? link.source : origin.path.back().composition,
                                            .instance = origin.instance,
                                            .instance_name = contexts.at(origin.instance).instance_name,
                                            .source_member = origin.instance == source_placement};
        for (auto const& entry : link.overrides) {
            if (entry.path == origin.path) {
                for (auto const& change : entry.properties) {
                    if ((change.property == "/scale" || change.property == "/rotation_degrees") &&
                        std::ranges::contains(entry.properties, "/basis", &scene::ScenePropertyOverride::property))
                        continue;
                    context.changes.emplace_back(change.property, linked_change_label(change));
                }
            }
        }
        for (auto const& binding : authored.bindings) {
            if (binding.owner.entity == origin.instance && binding.owner.path == origin.path)
                context.changes.emplace_back(binding.field, linked_change_label({.property = binding.field}));
        }
        context.overrides = context.changes.size();
        contexts.emplace(origin.entity, std::move(context));
    }
}

void Workspace::clear_scene_instance_context() {
    state_->scene_instance_context.clear();
    state_->local_source_entities.clear();
}

void Workspace::set_source_edit_name(std::wstring name) {
    if (state_->source_edit_name != name) {
        state_->source_edit_name = std::move(name);
        state_->request();
    }
}

void Workspace::set_graph(scene::EntityWorld const& document, std::span<std::uint8_t const> hidden) {
    auto& s = *state_;
    s.outliner.clear();
    s.scene_cameras.clear();
    s.outliner.reserve(document.size());
    s.entity_parents.clear();
    s.entity_parents.reserve(document.size());
    std::unordered_set<scene::EntityId> parents;
    document.each<scene::ParentComponent>([&](scene::EntityId id, scene::ParentComponent const& parent) {
        s.entity_parents.emplace(id, parent.entity);
        if (parent.entity) {
            parents.insert(parent.entity);
        }
    });
    for (auto const& entry : scene_outliner(document)) {
        auto const object = document.record_at(entry.object);
        auto       title = object.name.empty() ? L"Entity " + std::to_wstring(object.id) : wide(object.name);
        if (object.components.camera) {
            s.scene_cameras.emplace_back(object.id, title);
        }
        auto glyph = State::Icon::Group;
        if (object.components.static_mesh || object.components.terrain) {
            glyph = State::Icon::Mesh;
        } else if (auto const kind = light_kind(object)) {
            glyph = *kind == scene::LightKind::Directional ? State::Icon::Sun
                    : *kind == scene::LightKind::Spot      ? State::Icon::Spot
                                                           : State::Icon::Light;
        } else if (object.components.camera) {
            glyph = State::Icon::Camera;
        } else if (object.components.environment) {
            glyph = State::Icon::Globe;
        }
        if (auto const linked = s.scene_instance_context.find(object.id);
            linked != s.scene_instance_context.end() && linked->second.instance == object.id) {
            glyph = State::Icon::Link;
        }
        bool const hidden_in_viewport = entry.object < hidden.size() && hidden[entry.object] != 0U;
        s.outliner.push_back({.entity = object.id,
                              .object = static_cast<int>(entry.object),
                              .depth = entry.depth,
                              .name = std::move(title),
                              .glyph = glyph,
                              .hidden = hidden_in_viewport,
                              .mesh = object.components.static_mesh ? object.components.static_mesh->mesh : assets::AssetId{},
                              .expandable = parents.contains(object.id),
                              .terrain = object.components.terrain.has_value(),
                              .data_layer = object.components.data_layer.has_value(),
                              .layer_active = scene::entity_layer_active(document, object.id)});
    }
    s.refresh_outliner();
}

void Workspace::State::build_camera_toolbar(Item& root, Box bounds) {
    auto& toolbar = region(root, "viewport.camera", Role::Group, bounds, L"Viewport camera", ui::rgb(0x181829, .88F));
    toolbar.block_input = true;
    auto const  preview = scene_view().preview_camera;
    auto const  camera = std::ranges::find_if(scene_cameras, [preview](auto const& entry) { return entry.first == preview; });
    auto const  name = camera == scene_cameras.end() ? L"Editor camera" : camera->second + L" — Preview";
    bool const  compact = preview && bounds.width < 200.F;
    float const exit_width = preview ? (compact ? 43.F : 86.F) : 0.F;
    auto&       selector = button(
        toolbar, "viewport.camera.select", {.x = 3.F, .y = 3.F, .width = bounds.width - exit_width - 6.F, .height = bounds.height - 6.F},
        name, [this] {
            auto const* widget = tree.find("viewport.camera.select");
            if (!widget) {
                return;
            }
            auto const            preview = scene_view().preview_camera;
            std::vector<MenuItem> items;
            items.push_back({.id = "viewport.camera.editor", .label = L"Editor camera", .choose = [this] {
                                 send_asset({.action = AssetAction::ViewFromCamera});
                             }});
            for (auto const& [entity, title] : scene_cameras) {
                items.push_back({.id = "viewport.camera.entity." + std::to_string(entity),
                                 .label = entity == preview ? L"✓ " + title : title,
                                 .choose = [this, entity] { send_asset({.action = AssetAction::ViewFromCamera, .entity = entity}); }});
            }
            open_menu("menu.viewport.camera", widget->bounds, std::move(items), false, true);
        });
    style_button(selector, Icon::Camera, preview != 0, false, false, true);
    tooltips[selector.id] = name;
    if (preview) {
        auto& exit = button(toolbar, "viewport.camera.exit",
                            {.x = bounds.width - exit_width - 3.F, .y = 3.F, .width = exit_width, .height = bounds.height - 6.F},
                            compact ? L"Exit" : L"Exit preview", [this] { send_asset({.action = AssetAction::ViewFromCamera}); });
        tooltips[exit.id] = L"Exit camera preview";
    }
}

void Workspace::State::select_row(OutlinerRow const& row, ui::SelectionChange operation) {
    graph_input_focus = GraphInputFocus::Outliner;
    std::vector<scene::EntityId> order;
    if (operation == ui::SelectionChange::Extend) {
        for (auto index : visible_objects) {
            order.push_back(outliner[index].entity);
        }
    }
    send({.action = Action::SelectObject,
          .index = row.object,
          .entity = row.entity,
          .entities = std::move(order),
          .selection_change = operation});
    request();
}

void Workspace::State::build_outliner(Item& root, Box b) {
    if (auto run = play.lock()) {
        build_play_outliner(root, b, *run);
        return;
    }
    auto& dock = region(root, "dock.outliner", Role::Panel, b, L"Outliner");
    auto& heading = label(dock, "outliner.title", {.x = 10.0F, .y = 5.0F, .width = b.width - 51.0F, .height = 29.0F},
                          active_tab() && active_tab()->scene_state ? active_tab()->title : L"Hierarchy", text, true);
    heading.on_paint = [heading_style = ui_style->role(TextRole::Heading)](Item const& self, DrawList& out) {
        auto const b = self.bounds;
        draw_icon(out, {.x = b.x, .y = b.y, .width = 18.0F, .height = b.height}, Icon::Hierarchy, muted);
        caption(out, {.x = b.x + 26.0F, .y = b.y, .width = b.width - 26.0F, .height = b.height}, self.label, heading_style, text);
    };
    if (!active_tab() || !active_tab()->scene_state) {
        label(dock, "outliner.empty", {12.F, 46.F, b.width - 24.F, 26.F}, L"No hierarchy to display", muted);
        label(dock, "outliner.hint", {12.F, 73.F, b.width - 24.F, 26.F}, L"Open a Scene to edit entities.", muted);
        return;
    }
    auto& more =
        button(dock, "outliner.more", {.x = b.width - 36.0F, .y = 6.0F, .width = 26.0F, .height = 26.0F}, L"Outliner actions", [this, b] {
            open_menu("menu.outliner.actions", {.x = b.right() - 36.0F, .y = b.y + 6.0F, .width = 26.0F, .height = 26.0F},
                      {
                          {.id = "outliner.action.add", .label = L"Add entity", .choose = [this] { send({.action = Action::AddMenu}); }},
                          {.id = "outliner.action.show_all",
                           .label = L"Show all objects",
                           .choose = [this] { send({.action = Action::ShowAllObjects}); },
                           .enabled = !simulating,
                           .tooltip = simulating ? simulation_visibility_hint : L""},
                      });
        });
    style_button(more, Icon::More, false, true, true);
    tooltips[more.id] = more.label;
    auto search_icon = node("", Role::None, {.x = 9.0F, .y = 39.0F, .width = 18.0F, .height = 26.0F});
    search_icon.on_paint = [](Item const& self, DrawList& out) { draw_icon(out, self.bounds, Icon::Search, muted, 14.0F); };
    dock.add(std::move(search_icon));
    edit_field(
        dock, "outliner.search", {.x = 29.0F, .y = 39.0F, .width = b.width - 66.0F, .height = 26.0F}, L"Find objects",
        scene_view().outliner_search,
        [this](std::wstring value) {
            scene_view().outliner_search = std::move(value);
            scene_view().outliner_y = 0.0F;
            scene_view().expand_objects = true;
            refresh_outliner();
        },
        true, true);
    auto& filter = button(dock, "outliner.filter", {.x = b.width - 35.0F, .y = 39.0F, .width = 26.0F, .height = 26.0F},
                          L"Filter by viewport visibility", [this, b] {
                              std::vector<MenuItem> items;
                              constexpr std::array  names{L"All objects", L"Visible objects", L"Hidden objects"};
                              for (unsigned i = 0U; i < names.size(); ++i) {
                                  auto const choice = static_cast<OutlinerFilter>(i);
                                  items.push_back({.id = key("outliner.filter", i), .label = names[i], .choose = [this, choice] {
                                                       scene_view().outliner_filter = choice;
                                                       scene_view().outliner_y = 0.0F;
                                                       scene_view().expand_objects = true;
                                                       refresh_outliner();
                                                   }});
                              }
                              open_menu("menu.outliner.filter", {.x = b.right() - 35.0F, .y = b.y + 39.0F, .width = 26.0F, .height = 26.0F},
                                        std::move(items));
                          });
    style_button(filter, Icon::Filter, scene_view().outliner_filter != OutlinerFilter::All, true);
    tooltips[filter.id] = filter.label;

    auto& scene_root = button(
        dock, "outliner.root", {.x = 8.0F, .y = 72.0F, .width = b.width - 16.0F, .height = 27.0F}, L"Scene",
        [this] {
            scene_view().expand_objects = !scene_view().expand_objects;
            scene_view().outliner_y = 0.0F;
            request();
        },
        true, false, Role::Toggle, scene_view().expand_objects ? L"Expanded" : L"Collapsed");
    ui::bind_disclosure(scene_root, scene_view().expand_objects, [this](bool expanded) {
        scene_view().expand_objects = expanded;
        scene_view().outliner_y = 0.F;
        request();
    });
    scene_root.on_paint = [open = scene_view().expand_objects, control_style = ui_style->role(TextRole::Control)](Item const& self,
                                                                                                                  DrawList&   out) {
        auto const b = self.bounds;
        if (self.hovered || self.focused) {
            surface(out, b, field, self.focused);
        }
        draw_icon(out, {.x = b.x, .y = b.y, .width = 22.0F, .height = b.height}, open ? Icon::ChevronDown : Icon::ChevronRight, muted,
                  12.0F);
        caption(out, {.x = b.x + 24.0F, .y = b.y, .width = 51.0F, .height = b.height}, self.label, control_style);
    };
    auto const                      shown = visible_objects.size();
    float const                     base_row_height = ui_style->control_height();
    Box const                       view{.x = 6.0F, .y = 102.0F, .width = b.width - 17.0F, .height = std::max(0.0F, b.height - 145.0F)};
    auto const                      count_rows = scene_view().expand_objects ? shown : 0ULL;
    auto const                      row_id = [](OutlinerRow const& row) { return key("outliner.entity", row.entity); };
    std::vector<ui::CollectionItem> model_items;
    std::unordered_map<scene::EntityId, std::size_t> parents;
    model_items.reserve(count_rows);
    for (std::size_t index = 0; index < count_rows; ++index) {
        auto const& row = outliner[visible_objects[index]];
        auto const  ancestor = entity_parents.find(row.entity);
        auto const  parent_id = ancestor == entity_parents.end() ? 0 : ancestor->second;
        auto const  parent = parents.find(parent_id);
        model_items.push_back({row_id(row), row.name, parent == parents.end() ? std::nullopt : std::optional(parent->second)});
        parents.emplace(row.entity, index);
    }
    auto const size = scene_view().document->selection().items().size();
    auto       count = size > 1 ? std::format(L"{} selected", size) : std::format(L"{} entities", outliner.size());
    label(dock, "outliner.count", {.x = 74.0F, .y = 72.0F, .width = b.width - 86.0F, .height = 27.0F}, std::move(count), muted);
    outliner_model.update(std::move(model_items), 1U, base_row_height, view.height, scene_view().outliner_y);
    auto const  control_style = ui_style->role(TextRole::Control);
    auto const  range = outliner_model.visible_fitting(scene_view().outliner_y, control_style, ui_style->metrics.min_padding_y * 2.F + 2.F);
    float const row_height = outliner_model.pitch();
    float const content = outliner_model.extent();
    auto&       list = scroll(dock, "outliner.entities", view, L"Entity hierarchy", scene_view().outliner_y, content);
    list.role = Role::Tree;
    auto scroll_input = list.on_input;
    list.on_input = [this, handler = std::move(scroll_input)](Item& self, InputEvent const& event) {
        if (event.type == InputType::KeyDown && event.control && !event.alt && !event.shift && event.key == 'A' &&
            !resolve_shortcut(event, ShortcutScope::Outliner, keybindings) && !outliner_model.items().empty()) {
            select_row(outliner[visible_objects.front()], ui::SelectionChange::Replace);
            select_row(outliner[visible_objects.back()], ui::SelectionChange::Extend);
            return InputReply::Handled;
        }
        if (event.type == InputType::PointerDown && event.button == PointerButton::Right) {
            open_menu("menu.outliner", {.x = event.position.x, .y = event.position.y},
                      {{.id = "outliner.context.add", .label = L"Add entity\u2026", .children = entity_creation_items()}});
            return InputReply::Handled;
        }
        return handler ? handler(self, event) : InputReply::Ignored;
    };
    if (scene_view().expand_objects && shown == 0ULL) {
        label(list, "outliner.empty", {.x = 18.0F, .y = 0.0F, .width = view.width - 26.0F, .height = row_height}, L"No matching objects",
              muted);
    }
    list.semantics.selection.emplace().multiple = true;
    for (auto id : scene_view().document->selection().items()) {
        if (auto const found = parents.find(id); found != parents.end()) {
            list.semantics.selection->selected.push_back(row_id(outliner[visible_objects[found->second]]));
        }
    }
    ui::bind_collection_navigation(
        list, tree, outliner_model,
        [this](std::size_t index, InputEvent const& event) {
            auto const& row = outliner[visible_objects[index]];
            scene_view().outliner_y = outliner_model.reveal(index, scene_view().outliner_y);
            pending_focus = outliner_model.items()[index].id;
            graph_input_focus = GraphInputFocus::Outliner;
            select_row(row, event.shift ? ui::SelectionChange::Extend : ui::SelectionChange::Replace);
            request();
        },
        true);
    ui::bind_virtual_items(
        list, outliner_model, range,
        [this, id = list.id](std::size_t index) {
            auto const&   row = outliner[visible_objects[index]];
            ui::Semantics capabilities{};
            capabilities.item = ui::ItemSemantics{id, scene_view().document->selection().contains(row.entity)};
            auto actions = std::vector{ui::Action::Activate,
                                       ui::Action::Focus,
                                       ui::Action::Select,
                                       ui::Action::AddToSelection,
                                       ui::Action::RemoveFromSelection,
                                       ui::Action::ScrollIntoView};
            if (row.expandable) {
                capabilities.expansion =
                    scene_view().collapsed_entities.contains(row.entity) ? ui::ExpansionState::Collapsed : ui::ExpansionState::Expanded;
                actions.insert(actions.end(), {ui::Action::Expand, ui::Action::Collapse});
            }
            return ui::SemanticNode{.id = outliner_model.items()[index].id,
                                    .parent_id = id,
                                    .role = Role::TreeItem,
                                    .label = row.name,
                                    .value = {},
                                    .bounds = {},
                                    .enabled = true,
                                    .focused = false,
                                    .actions = std::move(actions),
                                    .capabilities = std::move(capabilities)};
        },
        [this](std::size_t index, ui::Action action) {
            auto const& row = outliner[visible_objects[index]];
            if (action == ui::Action::Focus || action == ui::Action::ScrollIntoView) {
                scene_view().outliner_y = outliner_model.reveal(index, scene_view().outliner_y);
                if (action == ui::Action::Focus) {
                    pending_focus = outliner_model.items()[index].id;
                }
                request();
            } else if (action == ui::Action::AddToSelection || action == ui::Action::RemoveFromSelection || action == ui::Action::Select ||
                       action == ui::Action::Activate) {
                select_row(row, action == ui::Action::AddToSelection        ? ui::SelectionChange::Add
                                : action == ui::Action::RemoveFromSelection ? ui::SelectionChange::Remove
                                                                            : ui::SelectionChange::Replace);
            } else if (row.expandable && (action == ui::Action::Expand || action == ui::Action::Collapse)) {
                if (action == ui::Action::Expand) {
                    scene_view().collapsed_entities.erase(row.entity);
                } else {
                    scene_view().collapsed_entities.insert(row.entity);
                }
                refresh_outliner();
            } else {
                return false;
            }
            return true;
        });
    for (std::size_t i = range.begin; i < range.end; ++i) {
        auto const& row = outliner[visible_objects[i]];
        float const y = static_cast<float>(i) * row_height - scene_view().outliner_y;
        auto const  indent = static_cast<float>(std::min(row.depth, 9U)) * 12.0F;
        auto const  inset = 15.0F + std::clamp(indent, 0.0F, std::max(0.0F, view.width - 115.0F));
        auto const  select = [this, index = row.object, id = row.entity](Action action) {
            graph_input_focus = GraphInputFocus::Outliner;
            send({.action = action, .index = index, .entity = id});
        };
        bool const current = scene_view().document->selection().contains(row.entity);
        auto const widget_id = row_id(row);
        auto&      widget = button(
            list, widget_id, {.x = inset, .y = y, .width = view.width - inset, .height = row_height - 2.0F}, row.name,
            [select] { select(Action::SelectObject); }, true, current, Role::TreeItem,
            !row.layer_active ? L"Inactive data layer"
            : row.hidden      ? L"Hidden in viewport"
                              : L"Visible in viewport");
        ui::bind_clickable(widget, [this, row](InputEvent const& event) {
            select_row(row, event.shift     ? ui::SelectionChange::Extend
                            : event.control ? ui::SelectionChange::Toggle
                                            : ui::SelectionChange::Replace);
        });
        widget.tab_stop = false;
        ui::bind_selection_item(
            widget, list.id, current,
            [this, row](ui::Action action) {
                select_row(row, action == ui::Action::AddToSelection        ? ui::SelectionChange::Add
                                : action == ui::Action::RemoveFromSelection ? ui::SelectionChange::Remove
                                                                            : ui::SelectionChange::Replace);
                return true;
            },
            true);
        auto handler = widget.on_input;
        widget.on_input = [this, select, row, handler = std::move(handler)](Item& self, InputEvent const& event) {
            if (!popup_menu.open() && !modal && event.type == InputType::KeyDown) {
                auto const action = resolve_shortcut(event, ShortcutScope::Outliner, keybindings);
                if (action == Action::DuplicateObject) {
                    if (!event.repeat && structure_editable(row.entity)) {
                        if (!scene_view().document->selection().contains(row.entity)) {
                            select_row(row, ui::SelectionChange::Replace);
                        }
                        select(Action::DuplicateObject);
                    }
                    return InputReply::Handled;
                }
                if (action == Action::RenameObject && !event.repeat) {
                    select(Action::SelectObject);
                    select(Action::RenameObject);
                    return InputReply::Handled;
                }
                if (action == Action::DeleteObject && !event.repeat) {
                    if (structure_editable(row.entity)) {
                        if (!scene_view().document->selection().contains(row.entity)) {
                            select_row(row, ui::SelectionChange::Replace);
                        }
                        select(Action::DeleteObject);
                    }
                    return InputReply::Handled;
                }
            }
            if (event.type == InputType::PointerDown && event.button == PointerButton::Left && event.clicks > 1U) {
                select(Action::FrameSelection);
                return InputReply::Handled;
            }
            return handler(self, event);
        };
        ui::bind_context(
            widget,
            [this, row, select](Rect anchor) {
                graph_input_focus = GraphInputFocus::Outliner;
                if (!scene_view().document->selection().contains(row.entity)) {
                    select_row(row, ui::SelectionChange::Replace);
                }
                auto const ids = scene_view().document->selection().items();
                if (ids.size() > 1 && scene_view().document->selection().contains(row.entity)) {
                    bool const editable =
                        source_edit_name.empty() && std::ranges::all_of(ids, [this](auto id) { return structure_editable(id); });
                    auto const hint = editable ? L"" : L"Select only editable local entities.";
                    auto const apply_group = [this, entity = row.entity, group = std::vector<scene::EntityId>(ids.begin(), ids.end())](
                                                 Action action) { send({.action = action, .entity = entity, .entities = group}); };
                    open_menu("menu.outliner", anchor,
                              {{.id = "outliner.context.duplicate",
                                .label = std::format(L"Duplicate {} entities", ids.size()),
                                .choose = [apply_group] { apply_group(Action::DuplicateObject); },
                                .enabled = editable,
                                .tooltip = hint},
                               {.id = "outliner.context.visibility",
                                .label = std::format(L"{} {} entities", row.hidden ? L"Show" : L"Hide", ids.size()),
                                .choose = [apply_group] { apply_group(Action::ToggleObjectVisibility); },
                                .enabled = !simulating,
                                .tooltip = simulating ? simulation_visibility_hint : L""},
                               {.id = "outliner.context.delete",
                                .label = std::format(L"Delete {} entities", ids.size()),
                                .choose = [apply_group] { apply_group(Action::DeleteObject); },
                                .enabled = editable,
                                .tooltip = hint}});
                    return;
                }
                std::vector<MenuItem> items;
                auto const            linked = scene_instance_context.find(row.entity);
                if (linked != scene_instance_context.end() && source_edit_name.empty()) {
                    auto const context = linked->second;
                    if (source_edit_name.empty() && active_document(scene::DocumentKind::Scene)) {
                        auto const owner = scene_instance_context.at(context.instance).source;
                        items.push_back({.id = "outliner.context.edit_source_in_context",
                                         .label = edit_source_in_context_label(native_assets(), context.source, owner),
                                         .choose = [this, entity = row.entity] {
                                             send_asset({.action = AssetAction::EditSourceInContext, .entity = entity});
                                         }});
                    }
                    items.push_back({.id = "outliner.context.source", .label = L"Edit source", .choose = [this, context] {
                                         open_asset_document(context.source);
                                     }});
                    items.push_back(
                        {.id = "outliner.context.revert",
                         .label = L"Revert overrides",
                         .choose = [this, id = row.entity] { send_asset({.action = AssetAction::RevertSceneOverrides, .entity = id}); },
                         .enabled = context.overrides != 0});
                    items.push_back({.id = "outliner.context.detach",
                                     .label = row.entity == context.instance ? L"Detach instance" : L"Detach " + context.instance_name,
                                     .choose = [this, context] {
                                         send_asset({.action = AssetAction::DetachSceneInstance, .entity = context.instance});
                                     }});
                }
                if (row.object >= 0) {
                    bool const local_parent = structure_editable(row.entity);
                    bool const can_attach =
                        source_edit_name.empty() || (linked != scene_instance_context.end() && linked->second.source_member);
                    items.push_back({.id = "outliner.context.add_child",
                                     .label = L"Add child\u2026",
                                     .enabled = can_attach,
                                     .tooltip = !can_attach     ? L"Choose a member of the source Scene."
                                                : !local_parent ? L"Attach a local child to this inherited member."
                                                                : L"",
                                     .children = entity_creation_items(row.entity)});
                    items.push_back({.id = "outliner.context.duplicate",
                                     .label = command_menu_label(Action::DuplicateObject, keybindings),
                                     .choose =
                                         [select] {
                                             select(Action::SelectObject);
                                             select(Action::DuplicateObject);
                                         },
                                     .enabled = local_parent,
                                     .tooltip = local_parent ? L"Duplicate this entity and its children."
                                                             : L"Edit Source or Detach before duplicating inherited entities."});
                    items.push_back({.id = "outliner.context.rename",
                                     .label = command_menu_label(Action::RenameObject, keybindings),
                                     .choose = [select] {
                                         select(Action::SelectObject);
                                         select(Action::RenameObject);
                                     }});
                    items.push_back({.id = "outliner.context.frame", .label = L"Frame selection", .choose = [select] {
                                         select(Action::SelectObject);
                                         select(Action::FrameSelection);
                                     }});
                }
                items.push_back({.id = "outliner.context.visibility",
                                 .label = row.hidden ? L"Show in viewport" : L"Hide in viewport",
                                 .choose = [select] { select(Action::ToggleObjectVisibility); },
                                 .enabled = !simulating,
                                 .tooltip = simulating ? simulation_visibility_hint : L""});
                items.push_back({.id = "outliner.context.all",
                                 .label = L"Show all objects",
                                 .choose = [this] { send({.action = Action::ShowAllObjects}); },
                                 .enabled = !simulating,
                                 .tooltip = simulating ? simulation_visibility_hint : L""});
                if (row.object >= 0) {
                    bool const editable = structure_editable(row.entity);
                    bool const instance = linked != scene_instance_context.end() && linked->second.instance == row.entity;
                    bool const children =
                        std::ranges::any_of(entity_parents, [&](auto const& relation) { return relation.second == row.entity; });
                    items.push_back({.id = "outliner.context.parent",
                                     .label = L"Set parent\u2026",
                                     .choose =
                                         [select] {
                                             select(Action::SelectObject);
                                             select(Action::ChooseParent);
                                         },
                                     .enabled = editable,
                                     .tooltip = editable ? L"Keep the entity in the same world position."
                                                         : L"Edit Source or Detach before reparenting inherited entities."});
                    auto const delete_label = instance ? L"Delete instance" : children ? L"Delete entity, keep children" : L"Delete entity";
                    items.push_back({.id = "outliner.context.delete",
                                     .label = command_menu_label(Action::DeleteObject, keybindings, delete_label),
                                     .choose =
                                         [select] {
                                             select(Action::SelectObject);
                                             select(Action::DeleteObject);
                                         },
                                     .enabled = editable,
                                     .tooltip = !editable  ? L"Edit Source or Detach before deleting inherited entities."
                                                : instance ? L"Linked members are removed; local children stay in place."
                                                           : L"Children stay in place. Undo restores the entity."});
                }
                open_menu("menu.outliner", anchor, std::move(items));
            },
            L"Right-click or press Shift+F10 for entity actions.");
        auto const glyph = row.glyph;
        widget.on_paint = [this, id = row.entity, current, glyph, control_style](Item const& self, DrawList& out) {
            auto const b = self.bounds;
            bool const target = hierarchy_target == id;
            if (current || self.hovered || self.focused || target) {
                surface(out, b, current || target ? selected : field, current || self.focused || target);
            }
            draw_icon(out, {.x = b.x + 4.0F, .y = b.y, .width = 22.0F, .height = b.height}, glyph, muted, 15.0F);
            caption(out, {.x = b.x + 32.0F, .y = b.y, .width = b.width - 64.0F, .height = b.height}, self.label, control_style,
                    self.value == L"Visible in viewport" ? text : muted);
        };
        if (row.expandable) {
            bool const expanded = !scene_view().collapsed_entities.contains(row.entity);
            auto&      disclosure = button(
                list, key("outliner.disclosure", row.entity), {.x = inset - 15.F, .y = y, .width = 15.F, .height = row_height - 2.F},
                (expanded ? L"Collapse " : L"Expand ") + row.name,
                [this, id = row.entity] {
                    if (!scene_view().collapsed_entities.erase(id)) {
                        scene_view().collapsed_entities.insert(id);
                    }
                    refresh_outliner();
                },
                true, false, Role::Toggle, expanded ? L"Expanded" : L"Collapsed");
            style_button(disclosure, expanded ? Icon::ChevronDown : Icon::ChevronRight, false, true, true);
            ui::bind_disclosure(widget, expanded, [this, id = row.entity](bool expanded) {
                if (expanded) {
                    scene_view().collapsed_entities.erase(id);
                } else {
                    scene_view().collapsed_entities.insert(id);
                }
                refresh_outliner();
            });
            auto expand_key = std::move(widget.on_input);
            widget.on_input = [this, expanded, expand_key = std::move(expand_key)](Item& self, InputEvent const& event) {
                if (event.type == InputType::KeyDown && !event.alt && !event.control && (event.key == VK_LEFT || event.key == VK_RIGHT) &&
                    (event.key == VK_RIGHT) != expanded) {
                    return tree.perform(self.id, event.key == VK_RIGHT ? ui::Action::Expand : ui::Action::Collapse) ? InputReply::Handled
                                                                                                                    : InputReply::Ignored;
                }
                return expand_key(self, event);
            };
        }
        auto const target_at = [this, source = row.entity](Point point) {
            auto const* viewport = tree.find("outliner.entities");
            if (!viewport || !viewport->bounds.contains(point)) {
                return scene::EntityId{};
            }
            for (auto const& candidate : outliner) {
                if (auto const* target = tree.find(key("outliner.entity", candidate.entity));
                    target && target->bounds.contains(point) && parent_allowed(source, candidate.entity)) {
                    return candidate.entity;
                }
            }
            return scene::EntityId{};
        };
        if (structure_editable(row.entity)) {
            bind_drag(
                widget, hierarchy_drag,
                [this, target_at](std::optional<Point> position) {
                    hierarchy_target = position ? target_at(*position) : 0ULL;
                    request(false);
                },
                [this, target_at, entity = row.entity](Point position) {
                    if (auto const target = target_at(position)) {
                        send({.action = Action::SetParent, .entity = entity, .target_entity = target});
                    } else if (auto const* root = tree.find("outliner.root"); root && root->bounds.contains(position)) {
                        send({.action = Action::SetParent, .entity = entity});
                    }
                });
        }
        auto& visibility = button(
            list, key("outliner.visibility", row.entity), {.x = view.width - 29.0F, .y = y, .width = 26.0F, .height = row_height - 2.0F},
            row.hidden ? L"Show " + row.name : L"Hide " + row.name, [select] { select(Action::ToggleObjectVisibility); }, !simulating,
            false, Role::Toggle, row.hidden ? L"Off" : L"On");
        style_button(visibility, row.hidden ? Icon::EyeOff : Icon::Eye, false, true, true);
        tooltips[visibility.id] = simulating ? simulation_visibility_hint : visibility.label;
    }
    scrollbar(dock, "outliner.scroll", {.x = b.width - 11.0F, .y = view.y, .width = 10.0F, .height = view.height}, scene_view().outliner_y,
              content);
    constexpr float                        action_margin = 9.F;
    constexpr float                        action_gap = 6.F;
    constexpr float                        action_height = 25.F;
    std::array<std::wstring, 3> const      action_names{L"Add", L"Parent", L"Delete"};
    constexpr std::array                   actions{Action::AddMenu, Action::ChooseParent, Action::DeleteObject};
    constexpr std::array                   icons{Icon::Plus, Icon::Hierarchy, Icon::Delete};
    std::array<bool, 3> const              enabled{true, selection >= 0, selection >= 0};
    std::array<std::wstring_view, 3> const hints{L"Add an entity", L"Set parent; keep the entity in place",
                                                 L"Delete the entity; keep local children in place"};
    std::array<float, 3>                   widths{};
    for (std::size_t i = 0; i < widths.size(); ++i) {
        widths[i] = std::max(40.F, TextLine(action_names[i], action_height, control_style).width() + 20.F);
    }
    auto const available = std::max(0.F, b.width - 2.F * action_margin - 2.F * action_gap);
    auto const required = std::accumulate(widths.begin(), widths.end(), 0.F);
    bool const compact = required > available;
    float      x = action_margin;
    for (std::size_t i = 0; i < actions.size(); ++i) {
        auto const width = compact ? available / 3.F : widths[i] + (available - required) / 3.F;
        auto&      action =
            command(dock, {.x = x, .y = b.height - 34.F, .width = width, .height = action_height}, action_names[i], actions[i], enabled[i]);
        if (compact) {
            style_button(action, icons[i], false, true);
        }
        tooltips[action.id] = hints[i];
        x += width + action_gap;
    }
}

void Workspace::reveal_selection() {
    auto& s = *state_;
    if (!s.object) {
        return;
    }
    auto&      view = s.scene_view();
    auto const row = std::ranges::find_if(s.outliner, [&](auto const& item) { return item.entity == s.object->id; });
    if (row == s.outliner.end()) {
        return;
    }
    auto const row_index = static_cast<std::size_t>(row - s.outliner.begin());
    auto const target = State::key("outliner.entity", row->entity);
    view.expand_objects = true;
    auto cursor = s.entity_parents.at(row->entity);
    for (std::size_t remaining = s.entity_parents.size(); cursor && remaining != 0; --remaining) {
        view.collapsed_entities.erase(cursor);
        auto const parent = s.entity_parents.find(cursor);
        cursor = parent == s.entity_parents.end() ? 0 : parent->second;
    }
    if (!State::matches(row->name, view.outliner_search)) {
        view.outliner_search.clear();
    }
    if ((view.outliner_filter == OutlinerFilter::Visible && row->hidden) ||
        (view.outliner_filter == OutlinerFilter::Hidden && !row->hidden)) {
        view.outliner_filter = OutlinerFilter::All;
    }
    s.refresh_outliner();
    auto const visible = std::ranges::find(s.visible_objects, row_index);
    if (visible == s.visible_objects.end()) {
        return;
    }
    auto const ordinal = static_cast<std::size_t>(visible - s.visible_objects.begin());
    s.arrange_workspace();
    auto const* list = s.tree.find("outliner.entities");
    if (!list || list->bounds.height <= 0.F) {
        return;
    }
    view.outliner_y = s.outliner_model.reveal(ordinal, view.outliner_y);
    if (s.graph_input_focus == State::GraphInputFocus::Outliner) {
        s.pending_focus = target;
    }
    s.request();
}

void Workspace::set_inspector(scene::EntityWorld const& document, int const selection) {
    auto&       s = *state_;
    bool const  valid = selection >= 0 && static_cast<std::size_t>(selection) < document.size();
    auto const  snapshot = valid ? std::optional(document.record_at(static_cast<std::size_t>(selection))) : std::nullopt;
    auto const* object = snapshot ? &*snapshot : nullptr;
    auto const  selected = valid ? selection : no_selection;
    auto const  entity = object ? object->id : scene::EntityId{};
    auto&       view = s.scene_view();
    if (view.inspected_entity != entity) {
        view.inspected_entity = entity;
        view.details_y = 0.0F;
    }
    if (s.selection != selected || (object && (!s.object || object->id != s.object->id))) {
        s.commit_edit(true);
        s.tree.focus({});
        s.tree.cancel();
    }
    s.selection = selected;
    s.object = object ? std::optional(*object) : std::nullopt;
    s.material_variants =
        object ? scene::material_variant_options(document, s.native_assets(), object->id) : scene::MaterialVariantOptions{};
    s.fields.fill({});
    auto const     put = [&s](Field field, std::wstring value) { s.fields[static_cast<unsigned>(field)] = std::move(value); };
    constexpr auto n = State::number;
    if (object) {
        put(Field::Name, wide(object->name));
    }
    if (object) {
        s.set_transform_fields(*object);
    }
    if (auto const* light = object ? light_properties(*object) : nullptr) {
        put(Field::LightRed, n(light->color.x));
        put(Field::LightGreen, n(light->color.y));
        put(Field::LightBlue, n(light->color.z));
        put(Field::LightIntensity, n(light->intensity));
        put(Field::SpotInner, n(light->inner_degrees));
        put(Field::SpotOuter, n(light->outer_degrees));
        put(Field::AreaWidth, n(light->width_m));
        put(Field::AreaHeight, n(light->height_m));
    }
    s.request();
}

void Workspace::State::set_transform_fields(scene::EntityRecord const& value) {
    auto const put = [this](Field index, std::wstring field_value) { fields[static_cast<unsigned>(index)] = std::move(field_value); };
    auto const transform = scene::local_transform_values(value);
    position_fields = value.position;
    put(Field::RotationX, std::format(L"{}", transform.rotation_degrees.x));
    put(Field::RotationY, std::format(L"{}", transform.rotation_degrees.y));
    put(Field::RotationZ, std::format(L"{}", transform.rotation_degrees.z));
    put(Field::ScaleX, std::format(L"{}", transform.scale.x));
    put(Field::ScaleY, std::format(L"{}", transform.scale.y));
    put(Field::ScaleZ, std::format(L"{}", transform.scale.z));
}

void Workspace::update_drag(scene::EntityRecord const& object, bool const dirty) {
    auto& s = *state_;
    s.set_transform_fields(object);
    if (s.dirty != dirty) {
        s.dirty = dirty;
        s.update_title();
    }
    s.request();
}

void Workspace::State::build_details(Item& root, Box b) {
    if (!play.expired()) {
        build_play_details(root, b);
        return;
    }
    auto const* tab = active_tab();
    if (tab && tab->asset_state && !tab->scene_state) {
        build_asset_inspector(root, b, *tab);
        return;
    }
    auto& dock = region(root, "dock.details", Role::Panel, b, L"Details");
    auto& heading = label(dock, "details.title", {.x = 10.0F, .y = 5.0F, .width = b.width - 22.0F, .height = 29.0F},
                          tab && tab->scene_state ? L"Entity" : L"Asset", text, true);
    heading.on_paint = [heading_style = ui_style->role(TextRole::Heading)](Item const& self, DrawList& out) {
        auto const b = self.bounds;
        draw_icon(out, {.x = b.x, .y = b.y, .width = 18.0F, .height = b.height}, Icon::List, muted);
        caption(out, {.x = b.x + 26.0F, .y = b.y, .width = b.width - 26.0F, .height = b.height}, self.label, heading_style, text);
    };
    if (!tab || !tab->scene_state) {
        auto const  selected = content.single_selection();
        auto const* key = selected ? std::get_if<scene::DocumentKey>(&*selected) : nullptr;
        auto const* record = key ? native_assets().find(key->id) : nullptr;
        auto const  level = std::ranges::find_if(content.scenes(), [&](auto const& entry) {
            return key && key->kind == scene::DocumentKind::Scene && entry.metadata.id == key->id;
        });
        if (record || level != content.scenes().end()) {
            label(dock, "details.asset.name", {12.F, 46.F, b.width - 24.F, 26.F}, wide(record ? record->name : level->metadata.name), text,
                  true);
            label(dock, "details.asset.type", {12.F, 73.F, b.width - 24.F, 26.F},
                  !record                                      ? L"Scene"
                  : record->kind() == assets::AssetKind::Scene ? L"Scene"
                                                               : wide(assets::asset_kind_name(record->kind())),
                  muted);
            button(dock, "details.asset.open", {12.F, 110.F, b.width - 24.F, 28.F}, L"Open document",
                   [this, doc = *key] { open_document(doc.kind, doc.id); });
        } else {
            label(dock, "details.empty", {12.F, 46.F, b.width - 24.F, 26.F}, L"Select an asset in Content.", muted);
        }
        return;
    }
    float properties_y = 42.F;
    if (!source_edit_name.empty()) {
        label(dock, "details.source_edit", {.x = 10.F, .y = properties_y, .width = b.width - 22.F, .height = 23.F},
              L"Editing source · " + source_edit_name, accent);
        label(dock, "details.source_edit.impact", {.x = 10.F, .y = properties_y + 23.F, .width = b.width - 22.F, .height = 22.F},
              L"Changes affect linked instances", muted);
        button(dock, "details.source_edit.exit", {.x = 10.F, .y = properties_y + 48.F, .width = b.width - 22.F, .height = 25.F},
               L"Exit Source Editing", [this] { send_asset({.action = AssetAction::ExitSourceContext}); });
        properties_y += 79.F;
    }
    if (!object.has_value()) {
        label(dock, "details.empty", {.x = 12.0F, .y = properties_y, .width = b.width - 24.0F, .height = 27.0F},
              L"Select an object to inspect it.", muted);
        return;
    }
    auto const      entity = object->id;
    bool const      mesh = object->components.static_mesh.has_value();
    auto const      kind = light_kind(*object);
    auto const*     light = light_properties(*object);
    bool const      directional = kind == scene::LightKind::Directional;
    bool const      local_light = kind.has_value() && !directional;
    bool const      spot = kind == scene::LightKind::Spot;
    constexpr float row = 28.0F;
    constexpr float disclosure = 33.0F;
    constexpr float identity = 32.0F;
    constexpr float transform_header = 18.0F;
    constexpr float add_component_height = 32.0F;
    auto const&     parts = object->components;
    bool const      level = static_cast<bool>(active_document(scene::DocumentKind::Scene));
    Box const       view{.x = 10.0F, .y = properties_y, .width = b.width - 22.0F, .height = std::max(0.0F, b.height - properties_y - 6.F)};
    auto&           list = dock.add(node("details.properties", Role::Panel, view, L"Properties"));
    float const     w = view.width - 8.0F;
    float           y = 0.0F;
    auto const      property_field = [&](Field id, Box bounds, std::wstring title = {}) {
        auto const index = static_cast<unsigned>(id);
        if (title.empty()) {
            title = field_names[index];
        }
        auto const property = std::string(field_properties[index]);
        auto       commit = [this, entity, property](std::wstring value) {
            send_asset({.action = AssetAction::SetEntityProperty, .property = property, .value = std::move(value), .entity = entity});
        };
        bool const position = id >= Field::X && id <= Field::Z;
        bool const rotation = id >= Field::RotationX && id <= Field::RotationZ;
        bool const scale = id >= Field::ScaleX && id <= Field::ScaleZ;
        auto const widget_id = key("details.field", index);
        if (id == Field::LightRange || id == Field::AreaWidth || id == Field::AreaHeight) {
            distance_field(list, widget_id, bounds, std::move(title),
                           id == Field::AreaWidth    ? light->width_m
                           : id == Field::AreaHeight ? light->height_m
                                                     : light->range,
                           std::move(commit));
            return;
        }
        if (!position && !rotation && !scale) {
            edit_field(list, widget_id, bounds, std::move(title), fields[index], std::move(commit));
            return;
        }
        auto const to_property = [position, unit = distance_unit](std::wstring value) {
            return position ? canonical_distance(value, unit) : std::move(value);
        };
        auto                         value = fields[index];
        ui::Controls::NumericOptions options{.step = rotation ? .25 : .01};
        if (position) {
            auto const       units_per_meter = distance_units_per_meter(distance_unit);
            std::array const coordinates{position_fields.x, position_fields.y, position_fields.z};
            auto const       meters = coordinates[index - static_cast<unsigned>(Field::X)];
            value = format_display_distance(meters, distance_unit);
            options.initial = meters * units_per_meter;
            options.minimum = -std::numeric_limits<float>::max() * units_per_meter;
            options.maximum = std::numeric_limits<float>::max() * units_per_meter;
            options.step *= units_per_meter;
            options.parse = [unit = distance_unit, units_per_meter](std::wstring_view text) -> std::optional<double> {
                return try_parse_display_distance(text, unit).transform([units_per_meter](float meters) {
                    return meters * units_per_meter;
                });
            };
            options.format = [unit = distance_unit, units_per_meter](double displayed) {
                return format_display_distance(static_cast<float>(displayed / units_per_meter), unit);
            };
        } else {
            options.parse = [](std::wstring_view value) -> std::optional<double> {
                try {
                    return scene::parse_finite_number(utf8(value));
                } catch (std::exception const&) {
                    return std::nullopt;
                }
            };
        }
        auto       item = node(widget_id, Role::TextField, bounds, std::move(title));
        auto const view = active_tab() ? active_tab()->view : ViewId{};
        if (simulating) {
            item.enabled = false;
            tooltips[item.id] = L"Stop Simulate to edit the transform.";
        }
        controls.bind_numeric(
            item, std::move(value), std::move(options),
            [commit = std::move(commit), to_property](std::wstring input) { commit(to_property(std::move(input))); },
            [this, entity, property, view, to_property](std::optional<std::wstring> value) {
                if (property_preview) {
                    property_preview(value ? std::optional(AssetEvent{.action = AssetAction::SetEntityProperty,
                                                                      .property = property,
                                                                      .value = to_property(std::move(*value)),
                                                                      .entity = entity,
                                                                      .view = view})
                                           : std::nullopt);
                }
            });
        list.add(std::move(item));
    };
    property_field(Field::Name, {1.0F, y, w - 2.0F, 25.0F});
    y += identity;
    bool const authored_visible = !parts.visibility || parts.visibility->visible;
    auto&      visible = button(
        list, "details.visibility.visible", {.x = 3.F, .y = y, .width = w - 6.F, .height = 24.F}, L"Visible",
        [this, entity, authored_visible] {
            send_asset({.action = AssetAction::SetEntityProperty,
                        .property = "visibility.visible",
                        .value = authored_visible ? L"false" : L"true",
                        .entity = entity});
        },
        true, false, Role::Toggle, authored_visible ? L"On" : L"Off");
    style_button(visible, Icon::None, false, false, true);
    tooltips["details.visibility.visible"] = L"Saved visibility. Children inherit a hidden parent's visibility.";
    y += row;
    build_add_component(list, {1.0F, y, w - 2.0F, add_component_height}, *object);
    y += add_component_height + 4.F;
    if (auto const linked = scene_instance_context.find(entity); linked != scene_instance_context.end() && source_edit_name.empty()) {
        auto const& context = linked->second;
        auto const* source = native_assets().find(context.source);
        auto const  name = source ? wide(source->name) : L"Missing Scene";
        label(list, "details.composition.source", {.x = 3.F, .y = y, .width = w - 6.F, .height = 24.F}, L"Source: " + name, accent);
        y += row;
        auto& open = button(
            list, "details.composition.open_source", {.x = 3.F, .y = y, .width = w - 6.F, .height = 25.F}, L"Edit source",
            [this, id = context.source] { open_asset_document(id); }, source != nullptr);
        style_button(open, Icon::Link);
        y += row;
        if (level && source) {
            auto const owner = scene_instance_context.at(context.instance).source;
            button(list, "details.composition.edit_source_in_context", {.x = 3.F, .y = y, .width = w - 6.F, .height = 25.F},
                   edit_source_in_context_label(native_assets(), context.source, owner),
                   [this, entity] { send_asset({.action = AssetAction::EditSourceInContext, .entity = entity}); });
            y += row;
        }
        auto const override_summary = context.overrides == 0   ? L"Using source properties"
                                      : context.overrides == 1 ? L"1 local override"
                                                               : std::format(L"{} local overrides", context.overrides);
        label(list, "details.composition.override_count", {.x = 3.F, .y = y, .width = w - 6.F, .height = 23.F}, override_summary, muted);
        y += 25.F;
        if (!context.changes.empty()) {
            button(list, "details.composition.changes", {.x = 3.F, .y = y, .width = w - 6.F, .height = 25.F}, L"Review overrides…",
                   [this, entity, changes = context.changes] {
                       std::vector<MenuItem> items;
                       for (auto const& [property, change_name] : changes) {
                           items.push_back({.id = "override" + property, .label = change_name, .choose = [this, entity, property] {
                                                send_asset(
                                                    {.action = AssetAction::RevertSceneOverrides, .property = property, .entity = entity});
                                            }});
                       }
                       if (auto const* widget = tree.find("details.composition.changes"))
                           open_menu("menu.scene_overrides", widget->bounds, std::move(items));
                   });
            y += row;
        }
        if (!context.unresolved.empty()) {
            button(list, "details.composition.repair", {.x = 3.F, .y = y, .width = w - 6.F, .height = 25.F},
                   std::format(L"Repair missing edits ({})…", context.unresolved.size()), [this, entity, unresolved = context.unresolved] {
                       std::vector<MenuItem> items;
                       for (auto const& missing : unresolved) {
                           std::wstring description;
                           for (auto const& step : missing.path) {
                               if (!description.empty())
                                   description += L" / ";
                               auto const* definition = native_assets().find(step.composition);
                               description +=
                                   (definition ? wide(definition->name) : std::wstring(L"Scene")) + L" #" + std::to_wstring(step.entity);
                           }
                           auto const            id = "repair." + std::to_string(items.size());
                           std::vector<MenuItem> choices;
                           for (auto const& candidate : outliner) {
                               auto const member = scene_instance_context.find(candidate.entity);
                               if (member == scene_instance_context.end() || member->second.instance != entity ||
                                   candidate.entity == entity)
                                   continue;
                               auto const indent = std::wstring(std::min(candidate.depth, 8U) * 2U, L' ');
                               choices.push_back({.id = id + "." + std::to_string(candidate.entity),
                                                  .label = indent + candidate.name,
                                                  .choose = [this, entity, missing, target = candidate.entity] {
                                                      send_asset({.action = AssetAction::RepairSceneMember,
                                                                  .entity = entity,
                                                                  .missing_member = missing,
                                                                  .replacement_member = target});
                                                  }});
                           }
                           choices.push_back(
                               {.id = id + ".discard", .label = L"Discard missing member edits", .choose = [this, entity, missing] {
                                    send_asset({.action = AssetAction::RepairSceneMember, .entity = entity, .missing_member = missing});
                                }});
                           items.push_back({.id = id, .label = std::move(description), .children = std::move(choices)});
                       }
                       if (auto const* widget = tree.find("details.composition.repair"))
                           open_menu("menu.scene_repair", widget->bounds, std::move(items));
                   });
            tooltips["details.composition.repair"] = L"Remap overrides, local children and connections to a member of this placement.";
            y += row;
        }
        auto const half = (w - 10.F) * .5F;
        button(
            list, "details.composition.revert", {.x = 3.F, .y = y, .width = half, .height = 25.F}, L"Revert overrides",
            [this, entity] { send_asset({.action = AssetAction::RevertSceneOverrides, .entity = entity}); }, context.overrides != 0);
        button(
            list, "details.composition.detach", {.x = half + 7.F, .y = y, .width = half, .height = 25.F},
            entity == context.instance ? L"Detach instance" : L"Detach " + context.instance_name,
            [this, instance = context.instance] { send_asset({.action = AssetAction::DetachSceneInstance, .entity = instance}); },
            context.unresolved.empty());
        tooltips["details.composition.detach"] = L"Detach " + context.instance_name + L" and all of its inherited entities.";
        tooltips["details.composition.revert"] = entity == context.instance ? L"Revert all overrides in " + context.instance_name + L"."
                                                                            : L"Revert overrides on " + wide(object->name) + L".";
        y += row + 4.F;
    } else if (auto parent_entry = entity_parents.find(entity); parent_entry != entity_parents.end() && source_edit_name.empty()) {
        if (auto const link = scene_instance_context.find(parent_entry->second);
            link != scene_instance_context.end() && link->second.instance != parent_entry->second) {
            label(list, "details.composition.local_child", {.x = 3.F, .y = y, .width = w - 6.F, .height = 23.F},
                  L"Local child · " + link->second.instance_name, accent);
            y += row;
        }
    }
    if (!material_variants.choices.empty()) {
        auto         title = material_variants.selected_key ? L"Default" : L"Custom";
        std::wstring selected_name = title;
        if (material_variants.selected_key && !material_variants.selected_key->empty()) {
            auto const choice =
                std::ranges::find(material_variants.choices, *material_variants.selected_key, &scene::MaterialVariantChoice::key);
            if (choice != material_variants.choices.end()) {
                selected_name = wide(choice->name);
            }
        }
        auto& picker = button(
            list, "details.material_variant", {.x = 3.F, .y = y, .width = w - 6.F, .height = 25.F}, L"Material variant: " + selected_name,
            [this, entity, choices = material_variants.choices] {
                std::vector<MenuItem> items{{.id = "material_variant.default", .label = L"Default", .choose = [this, entity] {
                                                 send_asset({.action = AssetAction::ApplyMaterialVariant, .entity = entity});
                                             }}};
                for (std::size_t index = 0; index < choices.size(); ++index) {
                    auto const& choice = choices[index];
                    items.push_back({.id = "material_variant." + std::to_string(index),
                                     .label = wide(choice.name),
                                     .choose = [this, entity, key = choice.key] {
                                         send_asset({.action = AssetAction::ApplyMaterialVariant, .property = key, .entity = entity});
                                     }});
                }
                if (auto const* widget = tree.find("details.material_variant")) {
                    open_menu("menu.material_variants", widget->bounds, std::move(items));
                }
            });
        style_button(picker, Icon::Material);
        tooltips["details.material_variant"] = L"Apply a material preset to this entity and its children. Changes can be undone.";
        y += row + 4.F;
    }
    Item*      section_background = nullptr;
    auto const finish_section = [&] {
        if (section_background) {
            section_background->placement.height = y - section_background->placement.y - 4.0F;
        }
    };
    auto const section = [&](std::string id, std::wstring title, scene::ComponentDescriptor const* descriptor = nullptr,
                             bool expanded_by_default = true) {
        finish_section();
        auto const component = descriptor ? descriptor->key : std::string_view{};
        auto&      expanded = scene_view().inspector_sections.try_emplace(id, expanded_by_default).first->second;
        if (descriptor && scene_view().focus_component == component) {
            expanded = true;
            scene_view().details_y = y;
            scene_view().focus_component.clear();
        }
        auto card = node("", Role::None, {.y = y, .width = w});
        card.on_paint = [](Item const& self, DrawList& out) { surface(out, self.bounds, header, true); };
        section_background = &list.add(std::move(card));
        auto& widget = button(
            list, id, {.x = 2.0F, .y = y + 2.0F, .width = w - (component.empty() ? 4.0F : 58.0F), .height = 25.0F}, title,
            [this, id, expanded_by_default] {
                auto& open = scene_view().inspector_sections.try_emplace(id, expanded_by_default).first->second;
                open = !open;
                request();
            },
            true, false, Role::Toggle, expanded ? L"Expanded" : L"Collapsed");
        widget.on_paint = [open = expanded, heading_style = ui_style->role(TextRole::Heading)](Item const& self, DrawList& out) {
            auto const b = self.bounds;
            surface(out, b, self.hovered || self.focused ? selected : field, self.focused);
            draw_icon(out, {.x = b.x + 2.0F, .y = b.y, .width = 22.0F, .height = b.height}, open ? Icon::ChevronDown : Icon::ChevronRight,
                      text, 12.0F);
            caption(out, {.x = b.x + 25.0F, .y = b.y, .width = b.width - 31.0F, .height = b.height}, self.label, heading_style, text);
        };
        ui::bind_disclosure(widget, [this, id](bool open) {
            scene_view().inspector_sections[id] = open;
            request();
        });
        if (descriptor) {
            auto const actions = "details.component." + std::string(component) + ".actions";
            auto& more = button(list, actions, {w - 54.F, y + 2.F, 25.F, 25.F}, title + L" actions", [this, entity, descriptor, actions] {
                auto const* anchor = tree.find(actions);
                if (!anchor || !object || object->id != entity) {
                    return;
                }
                auto const type = std::string(descriptor->key);
                open_menu(
                    "menu.component", anchor->bounds,
                    {{.id = "component.copy",
                      .label = L"Copy component values",
                      .choose =
                          [this, kind = descriptor->kind, entity] {
                              if (object && object->id == entity) {
                                  auto values = scene::copy_component_values(object->components, kind);
                                  if (values) {
                                      copied_values = std::make_shared<scene::ComponentValues const>(std::move(*values));
                                  }
                              }
                          }},
                     {.id = "component.paste",
                      .label = L"Paste component values",
                      .choose =
                          [this, type, entity, values = copied_values] {
                              send_asset({.action = AssetAction::SetComponentValues,
                                          .property = type,
                                          .entity = entity,
                                          .component_values = values});
                          },
                      .enabled = copied_values && copied_values->kind == descriptor->kind},
                     {.id = "component.reset",
                      .label = L"Reset to defaults",
                      .choose = [this, type,
                                 entity] { send_asset({.action = AssetAction::SetComponentValues, .property = type, .entity = entity}); },
                      .enabled = descriptor->can_reset}});
            });
            style_button(more, Icon::More, false, true, true);
            tooltips[actions] = more.label;
            auto& remove = button(list, "details.component." + std::string(component) + ".remove",
                                  {.x = w - 28.0F, .y = y + 2.0F, .width = 25.0F, .height = 25.0F}, L"Remove " + title,
                                  [this, entity, type = std::string(component)] {
                                      send_asset({.action = AssetAction::RemoveComponent, .property = type, .entity = entity});
                                  });
            style_button(remove, Icon::Close, false, true, true);
        }
        y += disclosure;
        return expanded;
    };
    auto const three_fields = [&](std::array<Field, 3> ids, std::wstring_view const prefix, bool const third = true) {
        auto const           third_width = (w - 12.0F) / 3.0F;
        constexpr std::array axes{L"X", L"Y", L"Z"};
        for (unsigned i = 0U; i < (third ? 3U : 2U); ++i) {
            property_field(ids[i], {.x = 3.0F + static_cast<float>(i) * third_width, .y = y, .width = third_width - 4.0F, .height = 24.0F},
                           std::wstring(prefix) + L" " + axes[i]);
        }
        y += row;
    };
    if (section(key("details.disclosure", 0U), object->parent != 0ULL ? L"Local transform" : L"Transform")) {
        constexpr std::array axes{L"X", L"Y", L"Z"};
        auto const           labels_width = std::min(90.F, .34F * w);
        auto const           column = (w - labels_width - 3.0F) / 3.0F;
        for (unsigned i = 0U; i < axes.size(); ++i) {
            label(list, key("transform.axis", i),
                  {.x = labels_width + static_cast<float>(i) * column + 6.0F, .y = y, .width = column - 6.0F, .height = transform_header},
                  axes[i], muted);
        }
        y += transform_header;
        auto const transform_row = [&](std::wstring const& name, std::array<Field, 3> ids) {
            label(list, key("transform.row", static_cast<unsigned>(ids[0ULL])),
                  {.x = 3.0F, .y = y, .width = labels_width - 4.0F, .height = 24.0F}, name, muted);
            for (unsigned i = 0U; i < axes.size(); ++i) {
                property_field(ids[i],
                               {.x = labels_width + static_cast<float>(i) * column, .y = y, .width = column - 4.0F, .height = 24.0F},
                               name + L" " + axes[i]);
            }
            y += row;
        };
        transform_row(L"Position (" + wide(distance_unit_names[static_cast<std::size_t>(distance_unit)]) + L")",
                      {Field::X, Field::Y, Field::Z});
        transform_row(L"Rotation (°)", {Field::RotationX, Field::RotationY, Field::RotationZ});
        transform_row(L"Scale", {Field::ScaleX, Field::ScaleY, Field::ScaleZ});
    }
    auto const component_button = [&](std::string id, std::wstring title, std::function<void()> activate, bool enabled = true) {
        button(list, std::move(id), {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 24.0F}, std::move(title), std::move(activate),
               enabled);
        y += row;
    };
    auto const setting_field = [&](std::string property, std::wstring title, std::variant<std::wstring, float> value) {
        auto const widget = "details." + property;
        label(list, widget + ".label", {.x = 4.0F, .y = y, .width = w * .55F, .height = 24.0F}, title);
        Box const bounds{.x = w * .57F, .y = y, .width = w * .41F, .height = 24.0F};
        auto      commit = [this, entity, property = std::move(property)](std::wstring input) {
            send_asset({.action = AssetAction::SetEntityProperty, .property = property, .value = std::move(input), .entity = entity});
        };
        if (auto const* meters = std::get_if<float>(&value)) {
            distance_field(list, widget, bounds, std::move(title), *meters, std::move(commit));
        } else {
            edit_field(list, widget, bounds, std::move(title), std::get<std::wstring>(std::move(value)), std::move(commit));
        }
        y += row;
    };
    using Choices = std::vector<std::pair<std::string, std::wstring>>;
    auto const choice_field = [&](std::string property, std::wstring title, std::string selected_key, Choices choices) {
        auto const id = "details." + property;
        auto const selected = std::ranges::find(choices, selected_key, &Choices::value_type::first);
        label(list, id + ".label", {.x = 4.F, .y = y, .width = w * .38F, .height = 24.F}, std::move(title));
        auto& control = button(list, id, {.x = w * .4F, .y = y, .width = w * .58F, .height = 24.F}, selected->second,
                               [this, entity, id, property, selected_key = std::move(selected_key), choices = std::move(choices)] {
                                   auto const* widget = tree.find(id);
                                   if (!widget) {
                                       return;
                                   }
                                   std::vector<MenuItem> items;
                                   for (auto const& [key, title] : choices) {
                                       items.push_back({.id = id + ".choice." + key,
                                                        .label = key == selected_key ? L"✓ " + title : title,
                                                        .choose = [this, entity, property, key] {
                                                            send_asset({.action = AssetAction::SetEntityProperty,
                                                                        .property = property,
                                                                        .value = wide(key),
                                                                        .entity = entity});
                                                        }});
                                   }
                                   open_menu("menu." + id, widget->bounds, std::move(items));
                               });
        style_button(control, Icon::None, false, false, false, true);
        y += row;
    };
    if (!parts.data_layer) {
        auto const selected_layer = parts.layer_membership ? parts.layer_membership->layer : 0;
        Choices    layers{{"0", L"None"}};
        for (auto const& candidate : outliner) {
            if (!candidate.data_layer)
                continue;
            auto const linked = scene_instance_context.find(candidate.entity);
            if (!source_edit_name.empty() && (linked == scene_instance_context.end() || !linked->second.source_member))
                continue;
            auto label = candidate.name;
            if (linked != scene_instance_context.end() && linked->second.instance != candidate.entity && source_edit_name.empty())
                label = std::format(L"{} #{} · {}", linked->second.instance_name, linked->second.instance, candidate.name);
            layers.emplace_back(std::to_string(candidate.entity), std::move(label));
        }
        if (layers.size() > 1 && std::ranges::contains(layers, std::to_string(selected_layer), &Choices::value_type::first)) {
            choice_field("layer.member", L"Data layer", std::to_string(selected_layer), std::move(layers));
            tooltips["details.layer.member"] = L"An inactive layer also disables this entity's children.";
        }
    }
    auto const activation = [&](std::string kind, std::wstring active_text, std::wstring action_text, bool active) {
        auto const id = "details.component." + kind + ".active";
        if (active) {
            label(list, id, {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 24.0F}, std::move(active_text), accent);
            y += row;
        } else {
            component_button(id, std::move(action_text), [this, entity, kind = std::move(kind)] {
                send_asset({.action = AssetAction::MakeActive, .property = kind, .entity = entity});
            });
        }
    };
    auto const* geometry_record = mesh ? native_assets().find(object->components.static_mesh->mesh) : nullptr;
    bool const  terrain = object->components.terrain || (geometry_record && geometry_record->get<assets::StaticMeshAsset>() &&
                                                         geometry_record->get<assets::StaticMeshAsset>()->terrain);
    auto const  inspect_geometry = [&] {
        if (!terrain) {
            component_button("details.mesh_component.change", L"Assign mesh…", [this, entity] {
                open_asset_choices(
                    "menu.details.assign_mesh", "details.mesh_component.change",
                    [](assets::AssetRecord const& candidate) { return candidate.kind() == assets::AssetKind::StaticMesh; },
                    [this, entity](assets::AssetId id) {
                        send_asset({.action = AssetAction::AssignMesh, .reference = id, .entity = entity});
                    });
            });
        }
        y += build_mesh_slots(list, {.x = 1.0F, .y = y, .width = w - 2.0F}, *object);
    };
    auto const inspect_light = [&] {
        auto const light_row = [&](Field id, std::wstring const& title) {
            label(list, key("light.label", static_cast<unsigned>(id)), {.x = 3.0F, .y = y, .width = w * .56F, .height = 25.0F}, title);
            property_field(id, {.x = w * .57F, .y = y, .width = w * .42F, .height = 25.0F}, title);
            y += row;
        };
        three_fields({Field::LightRed, Field::LightGreen, Field::LightBlue}, L"Color");
        light_row(Field::LightIntensity, directional ? L"Intensity (lx)" : L"Intensity (cd)");
        if (kind == scene::LightKind::Area) {
            choice_field("light.shape", L"Shape", light->ellipse ? "ellipse" : "rectangle",
                         {{"rectangle", L"Rectangle"}, {"ellipse", L"Ellipse"}});
            choice_field("light.aperture", L"Integration", light->dense_aperture ? "dense" : "fast",
                         {{"fast", light->ellipse ? L"Fast (8 samples)" : L"Fast (9 samples)"},
                          {"dense", light->ellipse ? L"High (60 samples)" : L"High (64 samples)"}});
            light_row(Field::AreaWidth, L"Width");
            light_row(Field::AreaHeight, L"Height");
            light_row(Field::SpotOuter, L"Half-spread (\u00b0)");
        }
        if (local_light) {
            light_row(Field::LightRange, L"Range");
        }
        auto& shadow = button(
            list, "details.light.shadows", {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 24.0F}, L"Cast shadows",
            [this, entity, casts_shadows = light->shadows] {
                send_asset({.action = AssetAction::SetEntityProperty,
                            .property = "light.casts_shadows",
                            .value = casts_shadows ? L"false" : L"true",
                            .entity = entity});
            },
            true, false, Role::Toggle, light->shadows ? L"On" : L"Off");
        style_button(shadow, Icon::None, false, false, true);
        y += row;
        if (spot) {
            light_row(Field::SpotInner, L"Inner cone (\u00b0)");
            light_row(Field::SpotOuter, L"Outer cone (\u00b0)");
        }
    };
    auto const inspect_camera = [&] {
        auto const& optics = *parts.camera;
        bool const  orthographic = optics.projection_kind == scene::CameraProjection::Orthographic;
        if (level) {
            component_button("details.camera.view", L"Look through camera",
                             [this, entity] { send_asset({.action = AssetAction::ViewFromCamera, .entity = entity}); });
            component_button(
                "details.camera.align", L"Align camera to viewport",
                [this, entity] { send_asset({.action = AssetAction::AlignCameraToView, .entity = entity}); },
                scene_view().preview_camera == 0U);
        }
        choice_field("camera.projection", L"Projection", orthographic ? "orthographic" : "perspective",
                     {{"perspective", L"Perspective"}, {"orthographic", L"Orthographic"}});
        if (orthographic) {
            setting_field("camera.width", L"Width", parts.camera->orthographic_width_m);
            setting_field("camera.height", L"Height", parts.camera->orthographic_height_m);
        } else {
            setting_field("camera.fov", L"Vertical FOV (°)", number(parts.camera->vertical_fov_degrees));
            setting_field("camera.focal_length", L"Focal length (mm)",
                          number(12.F / std::tan(DirectX::XMConvertToRadians(optics.vertical_fov_degrees * .5F))));
            setting_field("camera.aperture", L"Aperture (f-number)", number(optics.aperture_f_number));
            setting_field("camera.aspect", L"Aspect · 0 = viewport", number(parts.camera->aspect_ratio));
        }
        choice_field("camera.clipping", L"Clipping", optics.inherit_clipping ? "project" : "custom",
                     {{"project", L"Project defaults"}, {"custom", L"Custom"}});
        if (!optics.inherit_clipping) {
            setting_field("camera.near", L"Near clip", optics.near_distance_m);
            setting_field("camera.far", orthographic ? L"Far clip" : L"Far clip · 0 = infinity", optics.far_distance_m);
        }
        if (level) {
            activation("camera", L"Runtime camera", L"Use as runtime camera", active_camera_entity == entity);
        }
        std::array const     absorption{optics.medium_absorption.x, optics.medium_absorption.y, optics.medium_absorption.z};
        std::array const     scattering{optics.medium_scattering.x, optics.medium_scattering.y, optics.medium_scattering.z};
        constexpr std::array channels{L"R", L"G", L"B"};
        for (unsigned channel = 0U; channel < channels.size(); ++channel) {
            setting_field(std::string(scene::camera_absorption_properties[channel]),
                          std::wstring(L"Medium absorption ") + channels[channel] + L" (m⁻¹)", number(absorption[channel]));
            setting_field(std::string(scene::camera_scattering_properties[channel]),
                          std::wstring(L"Medium scattering ") + channels[channel] + L" (m⁻¹)", number(scattering[channel]));
        }
        setting_field("camera.medium_anisotropy", L"Medium anisotropy", number(optics.medium_anisotropy));
    };
    auto const inspect_environment = [&] {
        auto const& environment = *parts.environment;
        auto const  source = environment.sky_source();
        auto const* asset = native_assets().find(environment.texture);
        auto const* sky = scene::environment_sky(environment, native_assets());
        bool const  shared_sky = source == scene::EnvironmentSource::Texture && sky;
        choice_field("environment.source", L"Sky source", std::string(scene::environment_source_key(source)),
                     {{"procedural_atmosphere", L"Procedural atmosphere"},
                      {"texture", shared_sky ? L"Shared procedural sky" : L"HDRI environment"},
                      {"solid_color", L"Solid color"},
                      {"none", L"None"}});
        if (level && active_environment_entity != entity) {
            activation("environment", L"", active_environment_entity ? L"Replace Scene environment" : L"Use as Scene environment", false);
        }
        if (source == scene::EnvironmentSource::Texture) {
            auto const edit = [entity](assets::AssetId id) {
                return AssetEvent{.action = AssetAction::SetEnvironment, .asset = id, .entity = entity};
            };
            auto const assign = [this, edit](assets::AssetId id) { send_asset(edit(id)); };
            asset_drop_targets.push_back({"details.environment.texture", L"Preview environment",
                                          [](assets::AssetKind kind) { return kind == assets::AssetKind::EnvironmentTexture; }, edit});
            component_button("details.environment.texture", asset ? wide(asset->name) : L"Choose environment texture…", [this, assign] {
                open_asset_choices(
                    "menu.details.environment", "details.environment.texture",
                    [](assets::AssetRecord const& record) { return record.kind() == assets::AssetKind::EnvironmentTexture; }, assign,
                    {{.id = "details.environment.clear", .label = L"Clear environment texture", .choose = [assign] { assign({}); }}});
            });
            setting_field("environment.yaw", L"Yaw (°)", number(environment.yaw_degrees));
            setting_field("environment.pitch", L"Pitch (°)", number(environment.pitch_degrees));
            setting_field("environment.roll", L"Roll (°)", number(environment.roll_degrees));
        }
        if (source == scene::EnvironmentSource::SolidColor) {
            setting_field("environment.color.r", L"Red", number(environment.solid_color[0]));
            setting_field("environment.color.g", L"Green", number(environment.solid_color[1]));
            setting_field("environment.color.b", L"Blue", number(environment.solid_color[2]));
        }
        if (sky) {
            auto const& clock = environment.sky_clock;
            auto const  edit_clock = [this, entity](std::string key, std::wstring value) {
                send_asset({.action = AssetAction::SetEntityProperty,
                            .property = "environment.clock." + std::move(key),
                            .value = std::move(value),
                            .entity = entity});
            };
            auto& toggle = button(
                list, "details.environment.clock.enabled", {.x = 4.F, .y = y, .width = w - 8.F, .height = 24.F}, L"Sky clock",
                [edit_clock, enabled = clock.has_value()] { edit_clock("enabled", enabled ? L"false" : L"true"); }, true, false,
                Role::Toggle, clock ? L"On" : L"Off");
            style_button(toggle, Icon::None, false, false, true);
            tooltips["details.environment.clock.enabled"] =
                L"The Environment controls the sun and moon. Turn off the clock for a fixed noon sky.";
            y += row;
            if (clock) {
                bool const live = level && active_environment_entity == entity;
                auto const date = clock->date;
                setting_field("environment.clock.date", clock->playing ? L"Start date" : L"Date",
                              std::format(L"{:04}-{:02}-{:02}", date / 10000U, date / 100U % 100U, date % 100U));
                auto const hour_title = clock->playing ? L"Start hour (local)" : L"Time of day (hours)";
                label(list, "details.environment.clock.hours.label", {.x = 4.F, .y = y, .width = w * .55F, .height = 24.F}, hour_title);
                auto       hour = node("details.environment.clock.hours", Role::TextField,
                                       {.x = w * .57F, .y = y, .width = w * .41F, .height = 24.F}, hour_title);
                auto const view = active_tab() ? active_tab()->view : ViewId{};
                if (simulating && live) {
                    hour.enabled = false;
                    tooltips[hour.id] = L"Stop Simulate to edit the sky clock time.";
                }
                controls.bind_numeric(
                    hour, number(clock->hours), {.minimum = 0, .maximum = std::nextafter(24.F, 0.F), .step = .1},
                    [edit_clock](std::wstring value) { edit_clock("hours", std::move(value)); },
                    [this, entity, view, live](std::optional<std::wstring> value) {
                        if (property_preview && live) {
                            property_preview(value ? std::optional(AssetEvent{.action = AssetAction::SetEntityProperty,
                                                                              .property = "environment.clock.hours",
                                                                              .value = std::move(value),
                                                                              .entity = entity,
                                                                              .view = view})
                                                   : std::nullopt);
                        }
                    });
                list.add(std::move(hour));
                y += row;
                float const step_width = (w - 12.F) * .5F;
                button(
                    list, "details.environment.clock.previous", {.x = 4.F, .y = y, .width = step_width, .height = 24.F}, L"−5 min",
                    [edit_clock] { edit_clock("step_minutes", L"-5"); }, !clock->playing);
                button(
                    list, "details.environment.clock.next", {.x = step_width + 8.F, .y = y, .width = step_width, .height = 24.F}, L"+5 min",
                    [edit_clock] { edit_clock("step_minutes", L"5"); }, !clock->playing);
                y += row;
                bool const finished = live && clock->playing && scene_view().sky_clock_finished;
                if (finished) {
                    label(list, "details.environment.clock.finished", {.x = 4.F, .y = y, .width = w - 8.F, .height = 24.F},
                          L"Playback stopped at the end of 2100", muted);
                    y += row;
                }
                component_button(
                    "details.environment.clock.playing",
                    finished         ? L"Use final clock time"
                    : clock->playing ? L"Pause sky clock"
                                     : L"Play sky clock",
                    [edit_clock, playing = clock->playing] { edit_clock("playing", playing ? L"false" : L"true"); },
                    live || clock->playing);
                tooltips["details.environment.clock.playing"] =
                    L"Changes the Scene's clock setting. For temporary playback, open Scene previews in the viewport tool menu.";
                setting_field("environment.clock.minutes_per_second", L"Minutes per second", number(clock->minutes_per_second));
                setting_field("environment.clock.latitude", L"Latitude (°)", number(clock->latitude_degrees));
                setting_field("environment.clock.longitude", L"Longitude (° E)", number(clock->longitude_degrees));
                setting_field("environment.clock.utc_offset", L"UTC offset (h)", number(clock->utc_offset_hours));
                setting_field("environment.clock.sun_lux", L"Sun intensity (lx)", number(clock->sun_lux));
                setting_field("environment.clock.moon_lux", L"Full moon intensity (lx)", number(clock->moon_lux));
            }
        }
        auto const environment_section = [&](unsigned index, std::string id, std::wstring title) {
            bool const expanded = scene_view().environment_sections.at(index);
            auto&      disclosure = button(
                list, "details.environment." + id, {4.F, y, w - 8.F, 24.F}, std::move(title),
                [this, index] {
                    auto& open = scene_view().environment_sections.at(index);
                    open = !open;
                    request();
                },
                true, false, Role::Toggle, expanded ? L"Expanded" : L"Collapsed");
            style_button(disclosure, expanded ? Icon::ChevronDown : Icon::ChevronRight, false, false, true);
            y += row;
            return expanded;
        };
        if (sky && environment_section(0U, "atmosphere", L"Atmosphere")) {
            setting_field("environment.aerial_strength", L"Aerial perspective", number(environment.aerial_strength));
            if (!shared_sky) {
                setting_field("environment.sky.rayleigh_density", L"Rayleigh density", number(sky->rayleigh_density));
                setting_field("environment.sky.mie_density", L"Haze (Mie density)", number(sky->mie_density));
                setting_field("environment.sky.mie_anisotropy", L"Mie anisotropy", number(sky->mie_anisotropy));
                setting_field("environment.sky.ozone_density", L"Ozone density", number(sky->ozone_density));
                setting_field("environment.sky.observer_altitude_m", L"Observer altitude", sky->observer_altitude_m);
                choice_field("environment.sky.multiple_scattering", L"Multiple scattering", sky->multiple_scattering ? "true" : "false",
                             {{"true", L"On"}, {"false", L"Off"}});
                setting_field("environment.sky.ground.r", L"Ground red", number(sky->ground_albedo[0]));
                setting_field("environment.sky.ground.g", L"Ground green", number(sky->ground_albedo[1]));
                setting_field("environment.sky.ground.b", L"Ground blue", number(sky->ground_albedo[2]));
                setting_field("environment.sky.star_strength", L"Star intensity", number(sky->star_strength));
                setting_field("environment.sky.night_exposure_ev", L"Night exposure (EV)", number(sky->night_exposure_ev));
            }
        }
        if (sky && !shared_sky && environment_section(1U, "clouds", L"Clouds and wind")) {
            setting_field("environment.sky.cloud_coverage", L"Cloud cover (0–1)", number(sky->cloud_coverage));
            setting_field("environment.sky.cloud_height_m", L"Cloud altitude", sky->cloud_height_m);
            setting_field("environment.sky.cloud_drift_mps", L"Wind speed (m/s)", number(sky->cloud_drift_mps));
            tooltips["details.environment.sky.cloud_drift_mps"] =
                L"Cloud motion follows the sky clock. Play the clock to animate the wind.";
        }
        if (environment_section(2U, "fog", L"Height fog")) {
            setting_field("environment.fog_density", L"Density (1/m)", number(environment.fog_density_per_m));
            setting_field("environment.fog_base_height", L"Base height", environment.fog_base_height_m);
            setting_field("environment.fog_height_falloff", L"Falloff height", environment.fog_height_falloff_m);
            setting_field("environment.fog_range", L"Range", environment.fog_range_m);
        }
        if (source != scene::EnvironmentSource::None) {
            setting_field("environment.strength", L"Intensity (cd/m²)", number(environment.strength));
        }
    };
    auto const inspect_collider = [&] {
        constexpr std::array shapes{L"Box", L"Sphere", L"Mesh"};
        label(list, "details.collider.kind", {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 24.0F},
              shapes.at(static_cast<unsigned>(parts.collider->kind)));
        y += row;
    };
    auto const inspect_script = [&] {
        label(list, "details.script.source", {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 24.0F},
              parts.script->source.generic_wstring());
        y += row;
    };
    auto const inspect_animation_player = [&] {
        auto const  player = *parts.animation_player;
        auto const* record = native_assets().find(player.source);
        auto const* animation = record ? record->get<assets::AnimationSetAsset>() : nullptr;
        component_button("details.animation.source", record ? wide(record->name) : L"Choose Animation Set…", [this, entity] {
            open_asset_choices(
                "menu.details.animation_source", "details.animation.source",
                [](assets::AssetRecord const& asset) { return asset.kind() == assets::AssetKind::AnimationSet; },
                [this, entity](assets::AssetId id) {
                    send_asset({.action = AssetAction::SetEntityProperty,
                                .property = "animation.source",
                                .value = wide(assets::asset_id_string(id)),
                                .entity = entity});
                });
        });
        if (animation && !animation->clips.empty()) {
            auto const clip = std::min<std::size_t>(player.clip, animation->clips.size() - 1U);
            component_button("details.animation.clip", L"Default clip: " + wide(animation->clips[clip].name),
                             [this, entity, source = player.source] {
                                 auto const* record = native_assets().find(source);
                                 auto const* animation = record ? record->get<assets::AnimationSetAsset>() : nullptr;
                                 if (!animation) {
                                     return;
                                 }
                                 std::vector<MenuItem> items;
                                 for (std::size_t index = 0; index < animation->clips.size(); ++index) {
                                     auto const& clip = animation->clips[index];
                                     items.push_back({.id = "animation.clip." + std::to_string(index),
                                                      .label = wide(clip.name) + L" · " + number(clip.duration_seconds) + L" s",
                                                      .choose = [this, entity, index] {
                                                          send_asset({.action = AssetAction::SetEntityProperty,
                                                                      .property = "animation.clip",
                                                                      .value = std::to_wstring(index),
                                                                      .entity = entity});
                                                      }});
                                 }
                                 if (auto const* widget = tree.find("details.animation.clip")) {
                                     open_menu("menu.animation.clip", widget->bounds, std::move(items));
                                 }
                             });
            auto const half = (w - 12.F) * .5F;
            button(
                list, "details.animation.play", {4.F, y, half, 24.F}, L"Play preview",
                [this, entity] {
                    send_asset({.action = AssetAction::ControlPreview, .entity = entity, .preview = PreviewCommand::PlayClip});
                },
                !simulating);
            button(
                list, "details.animation.pause", {8.F + half, y, half, 24.F}, L"Pause",
                [this, entity] {
                    send_asset({.action = AssetAction::ControlPreview, .entity = entity, .preview = PreviewCommand::PauseClip});
                },
                !simulating);
            y += row;
            button(
                list, "details.animation.seek", {4.F, y, half, 24.F}, L"Preview time…",
                [this, entity, time = player.time_seconds] {
                    ask_asset_text(L"Preview time (seconds)", number(time), [this, entity](std::wstring value) {
                        send_asset({.action = AssetAction::ControlPreview,
                                    .value = std::move(value),
                                    .entity = entity,
                                    .preview = PreviewCommand::SeekClip});
                    });
                },
                !simulating);
            button(
                list, "details.animation.reset", {8.F + half, y, half, 24.F}, L"Authored pose",
                [this, entity] {
                    send_asset({.action = AssetAction::ControlPreview, .entity = entity, .preview = PreviewCommand::ResetClip});
                },
                !simulating);
            y += row;
            if (!simulating) {
                animation_timeline(list, y, w, row, entity, *record, clip);
            }
            setting_field("animation.time", L"Start time (s)", number(player.time_seconds));
            setting_field("animation.speed", L"Speed", number(player.speed));
            auto const toggle = [&](std::string property, std::wstring title, bool value) {
                auto& control = button(
                    list, "details." + property, {4.F, y, w - 8.F, 24.F}, std::move(title),
                    [this, entity, property, value] {
                        send_asset({.action = AssetAction::SetEntityProperty,
                                    .property = property,
                                    .value = value ? L"false" : L"true",
                                    .entity = entity});
                    },
                    true, false, Role::Toggle, value ? L"On" : L"Off");
                style_button(control, Icon::None, false, false, true);
                y += row;
            };
            toggle("animation.playing", L"Play on load", player.playing);
            toggle("animation.loop", L"Loop", player.loop);
        } else {
            label(list, "details.animation.rest_pose", {4.F, y, w - 8.F, 24.F}, L"Rest pose · no animation clips", muted);
            y += row;
        }
    };
    auto const inspect_animation_node = [&] {
        setting_field("animation_node.index", L"Source node", std::to_wstring(parts.animation_node->index));
        std::wstring weights;
        if (parts.animation_node->morph_weights) {
            for (float weight : *parts.animation_node->morph_weights) {
                if (!weights.empty()) {
                    weights += L", ";
                }
                weights += number(weight);
            }
        }
        setting_field("animation_node.weights", L"Morph override", weights);
        tooltips["details.animation_node.weights"] = L"Comma-separated weights. Leave empty to use the source or animation.";
    };
    for (auto const& descriptor : scene::component_descriptors) {
        if (!descriptor.show_in_inspector || !scene::has_component(parts, descriptor)) {
            continue;
        }
        auto const inspect = [&](unsigned index, auto const& draw, bool expanded = true, std::wstring title = {}) {
            if (section(key("details.disclosure", index), title.empty() ? wide(descriptor.label) : std::move(title), &descriptor,
                        expanded)) {
                draw();
            }
        };
        switch (descriptor.family) {
            using enum scene::ComponentFamily;
            case StaticMesh:
            case Terrain:
                inspect(1U, inspect_geometry, true, terrain ? L"Terrain" : L"");
                break;
            case Light:
                inspect(2U, inspect_light);
                break;
            case Camera:
                inspect(3U, inspect_camera);
                break;
            case Environment:
                inspect(4U, inspect_environment);
                break;
            case Collider:
                inspect(5U, inspect_collider, false);
                break;
            case Script:
                inspect(6U, inspect_script, false);
                break;
            case AnimationPlayer:
                inspect(7U, inspect_animation_player);
                break;
            case AnimationNode:
                inspect(8U, inspect_animation_node, false);
                break;
            case ClothPanel:
                if (section("details.disclosure.cloth-panel", L"Cloth Panel", &descriptor)) {
                    auto const& panel = *parts.cloth_panel;
                    setting_field("cloth.width_m", L"Width", panel.width_m);
                    setting_field("cloth.height_m", L"Height", panel.height_m);
                    setting_field("cloth.wind_mps2", L"Wind (m/s²)", number(panel.wind_mps2));
                    tooltips["details.cloth.wind_mps2"] = L"Cloth motion needs physics. Use Simulate or Play to see the wind.";
                }
                break;
            case ParticleEmitter:
                if (section("details.disclosure.particle-emitter", L"Particle Emitter", &descriptor)) {
                    auto const& emitter = *parts.particle_emitter;
                    setting_field("particles.seed", L"Seed", std::to_wstring(emitter.seed));
                    setting_field("particles.rate", L"Particles/s", std::to_wstring(emitter.rate));
                    tooltips["details.particles.rate"] = L"To preview particles, open Scene previews in the viewport tool menu.";
                    choice_field("particles.prewarm", L"Prewarm", emitter.prewarm ? "true" : "false", {{"true", L"On"}, {"false", L"Off"}});
                    for (auto const& field : scene::particle_properties) {
                        auto const value = emitter.*field.field;
                        if (field.distance) {
                            setting_field(std::string(field.key), wide(field.label), value);
                        } else {
                            setting_field(std::string(field.key), wide(field.label), number(value));
                        }
                    }
                }
                break;
            case DataLayer:
                if (section("details.disclosure.data-layer", L"Data Layer", &descriptor)) {
                    bool const active = parts.data_layer->active;
                    auto&      toggle = button(
                        list, "details.layer.active", {.x = 4.F, .y = y, .width = w - 8.F, .height = 24.F}, L"Active",
                        [this, entity, active] {
                            send_asset({.action = AssetAction::SetEntityProperty,
                                        .property = "layer.active",
                                        .value = active ? L"false" : L"true",
                                        .entity = entity});
                        },
                        true, false, Role::Toggle, active ? L"On" : L"Off");
                    style_button(toggle, Icon::None, false, false, true);
                    tooltips[toggle.id] = L"Enable member geometry, lights, collision and navigation.";
                    y += row;
                }
                break;
            default:
                section("details.disclosure." + std::string(descriptor.key), wide(descriptor.label), &descriptor, false);
                break;
        }
    }
    finish_section();
    controls.layout_scroll_content(list, scene_view().details_y, y);
    scrollbar(dock, "details.scroll", {.x = b.width - 12.0F, .y = view.y, .width = 10.0F, .height = view.height}, scene_view().details_y,
              y);
}

void Workspace::set_assets_busy(bool const busy) {
    if (!busy && state_->modal && state_->modal->review && !state_->modal->review->proposal) {
        state_->modal.reset();
        state_->pending_focus = std::exchange(state_->modal_invoker, {});
    }
    state_->assets_busy = busy;
    state_->request();
}

void Workspace::State::build_content(Item& root, Box b) { build_native_assets(root, b); }

void Workspace::State::refresh_log() {
    auto new_history = core::read_log_history(log_sequence);
    if (new_history) {
        logs = std::move(new_history->records);
        std::erase_if(logs, [this](core::LogRecord const& record) { return record.sequence <= log_clear_through; });
        log_sequence = new_history->sequence;
    } else {
        return;
    }
    visible_logs.clear();
    for (std::size_t i = 0ULL; i < logs.size(); ++i) {
        auto const& r = logs[i];
        if ((severity == All || static_cast<unsigned>(severity) == static_cast<unsigned>(r.level) + 1U) &&
            (log_subsystem.empty() || wide(r.subsystem) == log_subsystem) &&
            (matches(wide(r.message), log_search) || matches(wide(r.subsystem), log_search))) {
            visible_logs.push_back(i);
        }
    }
    if (pin_log) {
        log_y = static_cast<float>(visible_logs.size()) * 23.0F;
    }
    if (std::ranges::none_of(visible_logs, [this](auto i) { return logs[i].sequence == log_selected; })) {
        log_selected = 0ULL;
    }
    request();
}

void Workspace::State::copy_log() {
    auto const record = std::ranges::find(logs, log_selected, &core::LogRecord::sequence);
    if (record == logs.end()) {
        return;
    }
    auto const time = std::chrono::floor<std::chrono::milliseconds>(record->time);
    auto const contents =
        std::format(L"{:%T}Z [{}] [{}] {}", time, level_label(record->level), wide(record->subsystem), wide(record->message));
    if (!platform::write_clipboard_text(window.handle(), contents)) {
        status = L"Could not copy the log entry.";
        request();
    }
}

void Workspace::State::build_log(Item& root, Box b) {
    auto&       dock = region(root, "dock.log", Role::Panel, b, L"Output Log");
    bool const  compact = b.width < 525.F;
    float const actions_y = compact ? 67.F : 7.F;
    float const columns_y = actions_y + 28.F;
    float const records_y = columns_y + 21.F;
    auto const  update = [this] {
        log_sequence = 0ULL;
        refresh_log();
        request();
    };
    button(dock, "log.severity", {.x = 8.0F, .y = 7.0F, .width = 103.0F, .height = 25.0F},
           severity == All ? L"All severity" : level_label(static_cast<core::LogLevel>(severity - 1)), [this, b, update] {
               std::vector<MenuItem> items;
               for (unsigned i = 0U; i <= static_cast<unsigned>(Error); ++i) {
                   items.push_back({.id = key("log.severity", i),
                                    .label = i == 0U ? L"All severity" : level_label(static_cast<core::LogLevel>(i - 1U)),
                                    .choose = [this, update, i] {
                                        severity = static_cast<LogLevel>(i);
                                        update();
                                    }});
               }
               open_menu("menu.log.severity", {.x = b.x + 8.0F, .y = b.y + 7.0F, .width = 103.0F, .height = 25.0F}, std::move(items));
           });
    button(dock, "log.subsystem", {.x = 116.0F, .y = 7.0F, .width = 119.0F, .height = 25.0F},
           log_subsystem.empty() ? L"All subsystems" : log_subsystem, [this, b, update] {
               std::vector<std::wstring> values;
               for (auto const& r : logs) {
                   values.push_back(wide(r.subsystem));
               }
               std::ranges::sort(values);
               auto const duplicates = std::ranges::unique(values);
               values.erase(duplicates.begin(), duplicates.end());
               std::vector<MenuItem> items{{.id = "log.subsystem.all", .label = L"All subsystems", .choose = [this, update] {
                                                log_subsystem.clear();
                                                update();
                                            }}};
               for (std::size_t i = 0ULL; i < values.size(); ++i) {
                   items.push_back({.id = key("log.subsystem", i), .label = values[i], .choose = [this, id = values[i], update] {
                                        log_subsystem = id;
                                        update();
                                    }});
               }
               open_menu("menu.log.subsystem", {.x = b.x + 116.0F, .y = b.y + 7.0F, .width = 119.0F, .height = 25.0F}, std::move(items));
           });
    edit_field(
        dock, "log.search",
        {.x = compact ? 8.F : 242.F, .y = compact ? 37.F : 7.F, .width = b.width - (compact ? 19.F : 440.F), .height = 25.F},
        L"Find in log", log_search,
        [this, update](std::wstring value) {
            log_search = std::move(value);
            update();
        },
        true, true);
    button(
        dock, "log.follow", {.x = b.width - 192.0F, .y = actions_y, .width = 64.0F, .height = 25.0F}, L"Follow",
        [this] {
            pin_log = !pin_log;
            if (pin_log) {
                log_y = static_cast<float>(visible_logs.size()) * 23.0F;
            }
            request();
        },
        true, pin_log, Role::Toggle);
    button(
        dock, "log.copy", {.x = b.width - 122.0F, .y = actions_y, .width = 52.0F, .height = 25.0F}, L"Copy", [this] { copy_log(); },
        log_selected != 0ULL);
    button(
        dock, "log.clear", {.x = b.width - 65.0F, .y = actions_y, .width = 54.0F, .height = 25.0F}, L"Clear",
        [this] {
            log_clear_through = log_sequence;
            log_selected = 0ULL;
            logs.clear();
            visible_logs.clear();
            request();
        },
        !visible_logs.empty());
    label(dock, "log.columns", {.x = 13.0F, .y = columns_y, .width = b.width - 26.0F, .height = 21.0F},
          compact ? L"Message" : L"Time (UTC)     Severity      Subsystem       Message", muted);
    Box const   bounds{.x = 8.F, .y = records_y, .width = b.width - 21.F, .height = std::max(0.F, b.height - records_y - 7.F)};
    auto const  code_style = ui_style->role(TextRole::Code);
    float const base_row = std::max(23.0F, std::ceil(ui_style->line_height(TextRole::Code)) + ui_style->metrics.min_padding_y * 2.F);
    std::vector<ui::CollectionItem> rows;
    rows.reserve(visible_logs.size());
    for (auto const index : visible_logs) {
        rows.push_back({key("log.record", logs[index].sequence), log_line(logs[index]), {}});
    }
    log_model.update(std::move(rows), 1U, base_row, bounds.height, log_y);
    auto const  range = log_model.visible_fitting(log_y, code_style, ui_style->metrics.min_padding_y * 2.F);
    float const row = log_model.pitch();
    float const content = log_model.extent();
    auto&       list = scroll(dock, "log.records", bounds, L"Engine log records", log_y, content);
    auto        handler = list.on_input;
    list.on_input = [this, handler = std::move(handler)](Item& self, InputEvent const& event) {
        if (event.type == InputType::Wheel) {
            pin_log = false;
        }
        return handler(self, event);
    };
    if (visible_logs.empty()) {
        label(list, "log.empty", {.x = 5.0F, .y = 1.0F, .width = bounds.width - 10.0F, .height = row}, L"No matching messages", muted);
    }
    list.role = Role::List;
    list.semantics.selection.emplace();
    if (log_selected) {
        list.semantics.selection->selected = {key("log.record", log_selected)};
    }
    ui::bind_collection_navigation(list, tree, log_model, [this](std::size_t index, InputEvent const&) {
        log_y = log_model.reveal(index, log_y);
        log_selected = logs[visible_logs[index]].sequence;
        pending_focus = log_model.items()[index].id;
        pin_log = false;
        request();
    });
    for (std::size_t i = range.begin; i < range.end; ++i) {
        auto const& record = logs[visible_logs[i]];
        auto const  color = record.level == core::LogLevel::Error     ? ui::rgb(0xe78284U)
                            : record.level == core::LogLevel::Warning ? warning
                            : record.level == core::LogLevel::Info    ? live
                                                                      : muted;
        auto const  sequence = record.sequence;
        auto&       line = button(
            list, key("log.record", sequence),
            {.x = 4.0F, .y = static_cast<float>(i) * row - log_y, .width = bounds.width - 8.0F, .height = row}, log_line(record),
            [this, sequence] {
                log_selected = sequence;
                request();
            },
            true, sequence == log_selected, Role::ListItem);
        line.tab_stop = false;
        if (compact) {
            line.label = wide(record.message);
            tooltips[line.id] = log_line(record);
        }
        ui::bind_selection_item(
            line, list.id, sequence == log_selected,
            [this, sequence](ui::Action) {
                log_selected = sequence;
                request();
                return true;
            },
            false);
        auto dispatch = line.on_input;
        line.on_input = [this, sequence, dispatch = std::move(dispatch)](Item& self, InputEvent const& event) {
            if (event.type == InputType::KeyDown && event.control && event.key == 'C') {
                log_selected = sequence;
                copy_log();
                request();
                return InputReply::Handled;
            }
            return dispatch(self, event);
        };
        line.text_style = code_style;
        line.on_paint = [color, active = sequence == log_selected, code_style](Item const& self, DrawList& out) {
            if (active || self.hovered) {
                surface(out, self.bounds, selected, self.focused);
            }
            caption(out, self.bounds, self.label, code_style, color);
        };
    }
    scrollbar(dock, "log.scroll", {.x = b.width - 12.0F, .y = bounds.y, .width = 10.0F, .height = bounds.height}, log_y, content);
}

bool Workspace::State::matches_render_setting(scene::RenderSettingDefinition const& setting, std::wstring_view query) {
    if (query.empty() || matches(wide(setting.label), query) || matches(wide(setting.description), query) ||
        matches(wide(setting.key), query)) {
        return true;
    }
    auto const* choices = std::get_if<core::SettingChoices>(&setting.constraint);
    auto const  match = [query](std::string_view option) { return matches(wide(option), query); };
    return choices && (std::ranges::any_of(setting.choice_labels, match) || std::ranges::any_of(*choices, match));
}

float Workspace::State::setting_row(Item& list, std::string const& id, float const y, float const w,
                                    core::SettingDefinition const& definition, core::SettingValue const& scalar,
                                    core::SettingChoices choice_labels, std::function<void(std::optional<std::wstring>)> commit,
                                    bool flexible_height, std::string_view inactive_reason) {
    bool const distance = definition.unit == "m";
    auto const title = wide(definition.label) + (definition.unit.empty() || distance ? L"" : L" (" + wide(definition.unit) + L")");
    auto const value = wide(core::format_setting_value(scalar));
    auto const choices = std::get_if<core::SettingChoices>(&definition.constraint);
    auto const choice_label = [choice_labels](std::size_t choice, std::string_view key) {
        return wide(choice < choice_labels.size() ? choice_labels[choice] : key);
    };
    auto const*  toggle = std::get_if<bool>(&scalar);
    auto const   indent = inactive_reason.empty() ? 0.F : 12.F;
    auto const   label_left = indent + 38.F;
    auto const   value_width = std::clamp(w * .38F, std::min(w * .44F, 132.F), 240.F);
    auto const   label_width = w - value_width - label_left - 9.F;
    std::wstring selected_name;
    if (choices) {
        auto const& selected = std::get<std::string>(scalar);
        auto const  found = std::ranges::find(*choices, selected);
        selected_name = choice_label(static_cast<std::size_t>(found - choices->begin()), selected);
    }
    auto const  control_style = ui_style->role(TextRole::Control);
    float const row_h = ui_style->inspector_row_height();
    auto const  stacked = flexible_height && !toggle &&
                          (TextLine(title, row_h, control_style).width() > label_width ||
                           (choices && TextLine(selected_name, row_h, control_style).width() + 34.F > value_width));
    auto const  extra = stacked ? std::max(23.F, std::ceil(ui_style->line_height(TextRole::Control)) + 4.F) : 0.F;
    auto const  control_left = stacked ? label_left : w - value_width;
    Box const   control{.x = control_left, .y = y + extra, .width = w - control_left, .height = row_h};
    auto        help = title + (choices ? L" · " + selected_name : L"");
    if (!inactive_reason.empty()) {
        help += L"\nInactive · " + wide(inactive_reason) + L" Your selection is retained.";
    }
    help += L"\n" + wide(definition.description);
    if (definition.restart_required) {
        help += L" Requires a restart.";
    }
    if (!toggle) {
        label(list, id + ".label", {label_left, y, stacked ? w - label_left : label_width, stacked ? extra : row_h}, title,
              inactive_reason.empty() ? text : muted);
        tooltips[id + ".label"] = help;
    }
    if (toggle) {
        auto& item = button(
            list, id + ".value", {label_left - 10.F, y, w - label_left + 10.F, row_h}, title,
            [commit, on = *toggle] { commit(on ? L"false" : L"true"); }, true, false, Role::Toggle, *toggle ? L"On" : L"Off");
        if (!inactive_reason.empty()) {
            auto muted_style = *ui_style;
            muted_style.theme.text = muted;
            ui::style_button(item, muted_style, {.quiet = true});
        } else {
            ui::style_button(item, *ui_style, {.quiet = true});
        }
    } else if (choices) {
        auto const& selected = std::get<std::string>(scalar);
        auto&       picker =
            button(list, id + ".value", control, selected_name, [this, id, commit, options = *choices, labels = choice_labels, selected] {
                auto const* widget = tree.find(id + ".value");
                if (!widget) {
                    return;
                }
                std::vector<MenuItem> items;
                for (std::size_t i = 0; i < options.size(); ++i) {
                    auto const key = std::string(options[i]);
                    auto const name = wide(i < labels.size() ? labels[i] : options[i]);
                    items.push_back({.id = id + ".choice." + key, .label = selected == key ? L"✓ " + name : name, .choose = [commit, key] {
                                         commit(wide(key));
                                     }});
                }
                open_menu("menu." + id, widget->bounds, std::move(items));
            });
        style_button(picker, Icon::None, false, false, false, true);
    } else if (distance) {
        distance_field(list, id + ".value", control, title, std::get<float>(scalar),
                       [commit](std::wstring input) { commit(std::move(input)); });
    } else {
        edit_field(list, id + ".value", control, title, value, [commit](std::wstring input) { commit(std::move(input)); });
    }
    tooltips[id + ".value"] = std::move(help);
    if (scalar != definition.default_value) {
        auto default_label = wide(core::format_setting_value(definition.default_value));
        if (auto const* default_toggle = std::get_if<bool>(&definition.default_value)) {
            default_label = *default_toggle ? L"On" : L"Off";
        } else if (choices) {
            auto const& default_key = std::get<std::string>(definition.default_value);
            auto const  found = std::ranges::find(*choices, default_key);
            default_label = choice_label(static_cast<std::size_t>(found - choices->begin()), default_key);
        } else if (distance) {
            default_label = format_display_distance(std::get<float>(definition.default_value), distance_unit) + L" " +
                            wide(distance_unit_names[static_cast<std::size_t>(distance_unit)]);
        }
        style_button(button(list, id + ".reset", {.x = indent + 3.F, .y = y, .width = 25.F, .height = row_h},
                            L"Reset " + wide(definition.label), [commit] { commit(std::nullopt); }),
                     Icon::Reset, false, true, true);
        tooltips[id + ".reset"] = L"Reset to " + default_label + (definition.unit.empty() || distance ? L"" : L" " + wide(definition.unit));
    }
    return row_h + 6.F + extra;
}

void Workspace::show_prompt(std::wstring title, std::wstring message, std::function<void(unsigned)> respond, std::wstring accept,
                            std::wstring alternate) {
    auto& s = *state_;
    auto& modal = s.begin_modal(true);
    modal.title = std::move(title);
    modal.message = std::move(message);
    modal.accept_button = std::move(accept);
    modal.alternate_button = std::move(alternate);
    modal.respond = std::move(respond);
    s.request();
}

std::shared_ptr<Workspace::PreferencesView> Workspace::create_preferences_view(EditorPreferences value, std::function<void()> apply) {
    auto const loaded = assets::load_derived_data_preferences();
    auto       view = std::make_shared<PreferencesView>();
    auto&      form = *view;
    form.editor = std::move(value);
    form.saved_editor = form.editor;
    form.cache.draft = loaded.preferences;
    form.cache.saved = loaded.preferences;
    form.cache.budget = budget_value(form.cache.draft.budget_bytes);
    form.cache.used_bytes = assets::derived_data_usage(assets::derived_data_options());
    form.apply = std::move(apply);
    form.cache_diagnostic = wide(loaded.diagnostic);
    return view;
}

void Workspace::bind_preferences(std::shared_ptr<PreferencesView> view) {
    auto& s = *state_;
    if (s.preferences_view != view) {
        s.preferences_view = std::move(view);
        s.request();
    }
}

void Workspace::refresh_settings() { state_->request(); }

void Workspace::State::apply_preferences() {
    preferences_view->error.clear();
    commit_edit(false);
    if (preferences_view->error.empty()) {
        preferences_view->apply();
    }
    request();
}

bool Workspace::preferences_dirty(PreferencesView const& view) {
    auto const& cache = view.cache;
    return view.editor != view.saved_editor || cache.draft != cache.saved || cache.budget != budget_value(cache.saved.budget_bytes);
}

bool Workspace::apply_preferences_draft(PreferencesView& view, std::function<void(EditorPreferences const&)> publish) {
    view.error.clear();
    try {
        auto&       cache = view.cache;
        auto const& budget = assets::derived_data_setting_schema().back();
        assets::set_derived_data_setting(cache.draft, budget, read_budget(cache.budget, cache.draft.budget_bytes));
        if (cache.draft != cache.saved) {
            auto const effective = assets::effective_derived_data_options(cache.draft);
            if (!cache.draft.directory.empty() && !assets::derived_data_directory_override() &&
                !assets::derived_data_directory_usable(effective)) {
                throw std::invalid_argument("Choose an available directory for the cache.");
            }
            assets::save_derived_data_preferences(cache.draft);
            assets::set_derived_data_options(effective);
            cache.saved = cache.draft;
            cache.used_bytes = assets::derived_data_usage(effective);
            view.cache_diagnostic.clear();
        }
        cache.budget = budget_value(cache.saved.budget_bytes);
        if (view.editor != view.saved_editor) {
            publish(view.editor);
            view.saved_editor = view.editor;
        }
        view.status = L"Preferences applied";
        return true;
    } catch (std::exception const& error) {
        view.error = wide(error.what());
        return false;
    }
}

void Workspace::show_color_picker(DirectX::XMFLOAT3 value, std::function<void(DirectX::XMFLOAT3)> apply) {
    auto& s = *state_;
    auto& modal = s.begin_modal();
    modal.title = L"Material color";
    modal.color = value;
    modal.apply_color = std::move(apply);
    s.request();
}

void Workspace::show_import(ImportRequest request, std::function<void(ImportRequest const&)> validate,
                            std::function<void(std::optional<ImportRequest>)> respond) {
    auto& s = *state_;
    auto& form = s.begin_modal();
    form.title = request.relink ? L"Reimport from File…" : request.existing ? L"Reimport assets" : L"Import assets";
    form.accept_button = request.existing ? L"Reimport" : L"Import";
    if (request.relink && request.source.empty()) {
        std::error_code error;
        if (auto const* previous = s.native_assets().find(request.existing);
            previous && !std::filesystem::is_regular_file(previous->source, error))
            form.error = L"Original unavailable. Choose a replacement for " + previous->source.filename().wstring();
    }
    form.alternate_button.clear();
    form.import_request.emplace(std::move(request));
    form.validate_import = std::move(validate);
    form.respond_import = std::move(respond);
    s.refresh_import_defaults();
    s.pending_focus = form.import_request->source.empty() ? "import.source" : "modal.save";
    s.request();
}

Workspace::State::Modal& Workspace::State::begin_modal(bool discard) {
    auto const* focus = tree.focused();
    modal_invoker = focus && !popup_menu.open() ? focus->id : pending_focus;
    commit_edit(discard);
    tree.cancel();
    tree.focus({});
    close_menu();
    if (modal_invoker.empty()) {
        modal_invoker = pending_focus;
    }
    pending_focus = "modal.cancel";
    return modal.emplace();
}

void Workspace::State::finish_modal(unsigned const choice) {
    if (!modal) {
        return;
    }
    if (modal->review && !modal->review->proposal) {
        if (choice == 2U && cancel_import)
            cancel_import();
        return;
    }
    commit_edit(choice != 0U);
    if (choice == 0U) {
        if (modal->import_request) {
            try {
                modal->validate_import(*modal->import_request);
                modal->error.clear();
            } catch (std::exception const& error) {
                modal->error = wide(error.what());
                request();
                return;
            }
        } else if (!modal->error.empty()) {
            return;
        }
    }
    tree.focus({});
    close_menu();
    static_assert(std::is_nothrow_move_constructible_v<Modal>);
    if (modal->review && modal->review->action != "cancel" && modal->review->action != "accept") {
        // Release the proposal to the worker. Keep only the browser's owned display data.
        auto& review = *modal->review;
        review.proposal.reset();
        auto respond = std::move(review.respond);
        auto batch = std::move(review.batch);
        if (!review.keys.empty())
            batch(std::move(review.keys), std::move(review.value));
        else
            respond(std::move(review.action), std::move(review.value));
        request();
        return;
    }
    auto finished = std::exchange(modal, std::nullopt);
    pending_focus = std::exchange(modal_invoker, {});
    request();
    if (finished->experiment) {
        if (choice == 0U) {
            finished->experiment->start(std::move(finished->experiment->draft));
        }
    } else if (finished->history) {
        review_browser.reset({});
    } else if (finished->review) {
        review_browser.reset({});
        auto& view = *finished->review;
        view.respond(std::move(view.action), std::move(view.value));
    } else if (finished->respond_import) {
        finished->respond_import(choice == 0U ? std::move(finished->import_request) : std::nullopt);
    } else if (finished->respond) {
        finished->respond(choice);
    } else if (choice == 0U && finished->apply_color) {
        finished->apply_color(finished->color);
    } else if (choice == 0U && finished->apply_text) {
        finished->apply_text(std::move(finished->entry));
    }
}

void Workspace::State::build_cache_preferences(Item& dialog, float const w) {
    auto const& form = preferences_view->cache;
    auto const& [enabled, directory, budget] = assets::derived_data_setting_schema();
    auto const effective = assets::derived_data_options();
    bool const usable = assets::derived_data_directory_usable(effective);
    bool const overridden = assets::derived_data_directory_override().has_value();
    label(dialog, "ddc.category", {.x = 16.0F, .y = 45.0F, .width = w - 32.0F, .height = 24.0F}, L"Derived Data Cache", text, true);
    button(
        dialog, "ddc.enabled", {.x = 16.0F, .y = 76.0F, .width = w - 32.0F, .height = 27.0F}, wide(enabled.label),
        [this, setting = &enabled] {
            auto& draft = preferences_view->cache.draft;
            assets::set_derived_data_setting(draft, *setting, !draft.enabled);
            request();
        },
        true, false, Role::Toggle, form.draft.enabled ? L"On" : L"Off");
    tooltips["ddc.enabled"] = wide(enabled.description);

    label(dialog, "ddc.budget.label", {.x = 17.0F, .y = 111.0F, .width = w - 145.0F, .height = 27.0F}, wide(budget.label) + L" (GiB)");
    tooltips["ddc.budget.label"] = wide(budget.description);
    edit_field(dialog, "ddc.budget", {.x = w - 120.0F, .y = 111.0F, .width = 104.0F, .height = 27.0F}, L"Disk budget in GiB", form.budget,
               [this](std::wstring value) {
                   preferences_view->cache.budget = std::move(value);
                   preferences_view->error.clear();
                   request();
               });
    label(dialog, "ddc.directory.label", {.x = 17.0F, .y = 145.0F, .width = w - 34.0F, .height = 20.0F},
          overridden ? L"Cache location set by TAJSENGINE_DERIVED_DATA" : wide(directory.label) + L" (blank uses the default)");
    tooltips["ddc.directory.label"] = wide(directory.description);
    if (overridden) {
        label(dialog, "ddc.directory.override", {.x = 17.0F, .y = 167.0F, .width = w - 34.0F, .height = 27.0F},
              effective.directory.wstring(), muted);
        tooltips["ddc.directory.override"] = effective.directory.wstring();
    } else {
        edit_field(dialog, "ddc.directory", {.x = 16.0F, .y = 167.0F, .width = w - 32.0F, .height = 27.0F}, L"Cache location",
                   form.draft.directory.wstring(), [this](std::wstring value) {
                       preferences_view->cache.draft.directory = std::filesystem::path(std::move(value));
                       preferences_view->error.clear();
                       request();
                   });
    }

    auto const details = !usable ? L"Cache location unavailable"
                                 : (effective.enabled ? L"Enabled · " : L"Disabled · ") + cache_size(form.used_bytes) + L" used of " +
                                       cache_size(effective.budget_bytes);
    label(dialog, "ddc.usage", {.x = 17.0F, .y = 201.0F, .width = w - 34.0F, .height = 22.0F}, details, usable ? text : warning);
    if (!overridden) {
        auto const location = effective.directory.empty() ? L"No cache location" : effective.directory.wstring();
        label(dialog, "ddc.effective_directory", {.x = 17.0F, .y = 225.0F, .width = w - 34.0F, .height = 22.0F}, location, muted);
        tooltips["ddc.effective_directory"] = location;
    }
    label(dialog, "ddc.eviction", {.x = 17.0F, .y = 248.0F, .width = w - 34.0F, .height = 22.0F},
          L"Least recently used products are evicted over budget.", muted);

    auto const action_width = std::min(136.F, (w - 44.F) / 3.F);
    button(
        dialog, "ddc.clear", {.x = 16.F, .y = 279.0F, .width = action_width, .height = 27.0F}, w < 415.F ? L"Clear" : L"Clear cache",
        [this] {
            auto&      form = preferences_view->cache;
            auto const current = assets::derived_data_options();
            auto const removed = assets::clear_derived_data(current);
            form.used_bytes = assets::derived_data_usage(current);
            form.status = removed                   ? L"Removed " + cache_size(removed)
                          : form.used_bytes == 0ULL ? L"Cache is empty"
                                                    : L"Cache is busy or could not be cleared";
            request();
        },
        usable);
    button(
        dialog, "ddc.refresh", {.x = 22.F + action_width, .y = 279.0F, .width = action_width, .height = 27.0F},
        w < 415.F ? L"Refresh" : L"Refresh usage",
        [this] {
            preferences_view->cache.used_bytes = assets::derived_data_usage(assets::derived_data_options());
            preferences_view->cache.status.clear();
            request();
        },
        usable);
    button(dialog, "ddc.reset", {.x = 28.F + 2.F * action_width, .y = 279.0F, .width = action_width, .height = 27.0F},
           w < 415.F ? L"Reset" : L"Reset to defaults", [this] {
               commit_edit(true);
               auto& form = preferences_view->cache;
               for (auto const& setting : assets::derived_data_setting_schema()) {
                   assets::set_derived_data_setting(form.draft, setting, std::nullopt);
               }
               form.budget = budget_value(form.draft.budget_bytes);
               preferences_view->error.clear();
               request();
           });
    auto const& cache_message = form.status.empty() ? preferences_view->cache_diagnostic : form.status;
    label(dialog, "ddc.status", {.x = 17.0F, .y = 309.0F, .width = w - 34.0F, .height = 23.0F}, cache_message,
          form.status.empty() ? warning : muted);
    tooltips["ddc.status"] = cache_message;
}

void Workspace::State::build_project_settings_document(Item& root, Box bounds, DocumentTab const& tab) {
    if (!tab.project_settings || bounds.width <= 0.F || bounds.height <= 104.F) {
        return;
    }
    auto const state = tab.project_settings_state;
    auto&      panel = settings_shell(
        root, bounds, true, state->diagnostics, state->search,
        [this, state](bool second) {
            state->diagnostics = second;
            state->group.reset();
            state->scroll_y = 0.F;
            state->render_groups_scroll_y = 0.F;
            request();
        },
        [this, state](std::wstring query) {
            state->search = std::move(query);
            state->group.reset();
            state->scroll_y = 0.F;
            state->render_groups_scroll_y = 0.F;
            auto const match = [&](auto const& field) {
                return matches(wide(field.label), state->search) || matches(wide(field.description), state->search) ||
                       matches(wide(field.key), state->search);
            };
            bool const rendering =
                std::ranges::any_of(scene::render_setting_schema(),
                                    [&](auto const& setting) { return matches_render_setting(setting, state->search); }) ||
                std::ranges::any_of(render_categories, [&](auto category) { return matches(category.name, state->search); });
            bool const diagnostics = std::ranges::any_of(scene::diagnostics_setting_schema(), match);
            if (rendering != diagnostics) {
                state->diagnostics = diagnostics;
            }
            request();
        });
    build_project_settings(panel, bounds.width, bounds.height, tab);
}

void Workspace::State::build_project_settings(Item& dialog, float w, float h, DocumentTab const& tab) {
    auto const& state = tab.project_settings_state;
    auto&       form = *state;
    auto const& settings = *tab.project_settings;
    auto const  edit = [this, view = tab.view, document = tab.document](ProjectSettingsCommand change) {
        change.view = view;
        change.document = document;
        if (command_sink) {
            command_sink(std::move(change));
        }
    };
    if (form.diagnostics) {
        build_diagnostics_settings(dialog, w, h, tab, edit);
        return;
    }

    auto& modified = button(
        dialog, "project.settings.modified", {w - 16.F - modified_filter_width, 43.F, modified_filter_width, 27.F}, L"Modified",
        [this, state] {
            state->modified_render_settings_only = !state->modified_render_settings_only;
            state->scroll_y = 0.F;
            request();
        },
        true, false, Role::Toggle, form.modified_render_settings_only ? L"On" : L"Off");
    tooltips[modified.id] = L"Show only rendering settings that differ from their defaults.";

    auto const select_group = [this, state](std::optional<std::size_t> group) {
        state->group = group;
        state->scroll_y = 0.F;
        request();
    };
    bool const            sidebar = w >= 560.F;
    std::string const     category_id = sidebar ? "project.settings.group" : "project.settings.category";
    std::vector<MenuItem> categories;
    categories.push_back({.id = category_id + ".all", .label = L"All settings", .choose = [select_group] { select_group({}); }});
    std::size_t selected_category = 0;
    for (auto const& category : render_categories) {
        auto const group = static_cast<std::size_t>(category.group);
        if (form.group == group) {
            selected_category = categories.size();
        }
        categories.push_back(
            {.id = key(category_id, group), .label = category.name, .choose = [select_group, group] { select_group(group); }});
    }

    float const left = sidebar ? 175.F : 16.F;
    float const top = sidebar ? 81.F : 114.F;
    Box const   bounds{left, top, std::max(0.F, w - left - 28.F), std::max(0.F, h - top - 12.F)};
    if (sidebar) {
        constexpr float step = 29.F;
        float const     extent = step * static_cast<float>(categories.size());
        auto& rail = dialog.add(node("project.settings.groups", Role::Panel, {16.F, top, 147.F, bounds.height}, L"Rendering categories"));
        for (std::size_t i = 0; i < categories.size(); ++i) {
            auto& category = categories[i];
            button(rail, std::move(category.id), {0.F, step * static_cast<float>(i), 147.F, 26.F}, std::move(category.label),
                   std::move(category.choose), true, i == selected_category);
        }
        controls.layout_scroll_content(rail, form.render_groups_scroll_y, extent);
        scrollbar(dialog, "project.settings.groups.scroll", {165.F, top, 7.F, bounds.height}, form.render_groups_scroll_y, extent);
    } else {
        auto title = categories[selected_category].label;
        categories[selected_category].label = L"✓ " + title;
        auto& picker = button(dialog, "project.settings.category", {16.F, 81.F, w - 32.F, 26.F}, std::move(title),
                              [this, categories = std::move(categories)] {
                                  if (auto const* widget = tree.find("project.settings.category")) {
                                      open_menu("menu.project.settings.category", widget->bounds, categories);
                                  }
                              });
        style_button(picker, Icon::None, false, false, false, true);
    }

    auto& list = dialog.add(node("project.settings.render", Role::Panel, bounds, L"Project render settings"));
    // Include the whole chain of switches (e.g. sharpness, sharpening,
    // reconstruction). Modified still filters each value against its default.
    auto const                    schema = scene::render_setting_schema();
    std::vector<std::string_view> matches_search;
    if (!form.search.empty()) {
        for (auto const& setting : schema) {
            if (!matches_render_setting(setting, form.search))
                continue;
            matches_search.push_back(setting.key);
            auto parent = setting.enable_key;
            while (!parent.empty() && !std::ranges::contains(matches_search, parent)) {
                matches_search.push_back(parent);
                auto const entry = std::ranges::find(schema, parent, &scene::RenderSettingDefinition::key);
                parent = entry == schema.end() ? std::string_view{} : entry->enable_key;
            }
        }
    }

    // Preview the edited project against the last published view. Keep the
    // picker bound to the authored choice even when the frame uses a fallback.
    renderer::ProjectRenderPlan const project_plan(settings.values);
    auto const&                       request = project_plan.final.requested;
    auto const                        preview = quality_preview ? renderer::make_frame_plan(request, *quality_preview) : project_plan.final;
    float                             y = 0.F;
    auto const                        note = [&](std::string const& id, std::wstring const& message, auto color) {
        auto const width = std::max(1.F, bounds.width - 16.F);
        auto const height = std::ceil(ui::measure_text(message, width, ui_style->role(TextRole::Control), TextOverflow::Wrap).height) + 7.F;
        label(list, id, {12.F, y, width, height}, message, color, false, ui::TextOverflow::Wrap);
        y += height;
    };
    for (auto const& category : render_categories) {
        auto const group = static_cast<std::size_t>(category.group);
        if (form.group && *form.group != group) {
            continue;
        }
        bool const  entire_category = matches(category.name, form.search);
        bool        show_heading = true;
        std::string previous_reason;
        for (auto const& setting : schema) {
            if (setting.group != category.group || (!entire_category && !std::ranges::contains(matches_search, setting.key))) {
                continue;
            }
            auto const value = setting.get(settings.values);
            if (form.modified_render_settings_only && value == setting.default_value) {
                continue;
            }
            if (show_heading) {
                label(list, key("project.settings.heading", group), {4.F, y, bounds.width - 8.F, 28.F}, category.name, accent, true);
                y += 28.F;
                show_heading = false;
            }
            auto const id = "project.render." + std::string(setting.key);
            auto const reason = project_plan.inactive_reason(setting.key);
            if (!reason.empty() && reason != previous_reason)
                note(id + ".inactive", L"Inactive · " + wide(reason), muted);
            previous_reason = reason;
            // Keep the label and its control together. Only expose the help
            // column when it can show a useful line of text beside them.
            bool const show_description = bounds.width >= 880.F;
            auto const field_width = show_description ? std::clamp(bounds.width * .46F, 540.F, 612.F) : bounds.width;
            auto const field_height = setting_row(
                list, id, y, field_width, setting, value, setting.choice_labels,
                [edit, property = setting.key](std::optional<std::wstring> input) {
                    edit({.property = std::string(property), .value = std::move(input)});
                },
                true, reason);
            if (show_description) {
                auto const description = wide(setting.description);
                auto const x = field_width + 20.F;
                auto const width = std::min(712.F, bounds.width - x - 8.F);
                auto const height =
                    std::max(ui_style->inspector_row_height(),
                             std::ceil(ui::measure_text(description, width, ui_style->role(TextRole::Control), TextOverflow::Wrap).height));
                label(list, id + ".description", {x, y, width, height}, description, muted, false, ui::TextOverflow::Wrap);
                y += std::max(field_height, height + 10.F);
            } else {
                y += field_height;
            }
            if (setting.key == "primary_visibility") {
                // There is no DXR backend. Keep this capability out of the
                // authored descriptor until the resolver can honor it.
                float const row_h = ui_style->inspector_row_height();
                auto&       hardware = button(list, "project.render.hardware_ray_tracing.value", {28.F, y, field_width - 28.F, row_h},
                                              L"Use hardware ray tracing (unavailable)", {}, false, false, Role::Toggle, L"Off");
                ui::style_button(hardware, *ui_style, {.quiet = true});
                tooltips["project.render.hardware_ray_tracing.value"] = L"Ray Tracing currently uses software traversal on the GPU.";
                y += row_h + 10.F;
            }
            if (quality_preview && reason.empty()) {
                auto const* choice = renderer::setting_provider(preview, setting.key);
                if (choice && choice->fallback != renderer::FrameFallback::None) {
                    auto const message =
                        std::format(L"Last view · {} → {} · {}", renderer::provider_label(choice->requested),
                                    renderer::effective_method_label(preview, setting.key), renderer::fallback_label(choice->fallback));
                    note(id + ".fallback", message, warning);
                    tooltips[id + ".value"] += L"\n" + message;
                }
            }
        }
        if (category.group == RenderGroup::Quality && !show_heading) {
            auto const& limits = preview.effective;
            auto const  detail_row = [&](std::string const& name, std::wstring const& text) {
                note("project.quality." + name, text, muted);
            };
            auto const mesh =
                limits.static_mesh_lod_error_pixels > 0 ? std::format(L"{} px LOD", limits.static_mesh_lod_error_pixels) : L"Full mesh";
            auto const pages = limits.mesh_page_budget_kib ? std::format(L"{} KiB detail", limits.mesh_page_budget_kib) : L"Paging off";
            auto const shadows = !preview.pass(renderer::Stage::Shadow).required ? L"No map updates"
                                 : limits.shadow_update_budget ? std::format(L"{} shadow views/frame", limits.shadow_update_budget)
                                                               : L"All dirty shadow views";
            auto const probes = preview.uses_probes ? std::format(L"{} probes/frame", limits.probe_updates_per_frame) : L"Probes off";
            auto       summary = std::format(L"{} · {} · {} · {}", mesh, pages, shadows, probes);
            if (limits.indirect_ray_budget) {
                summary += std::format(L" · {} indirect rays/frame", limits.indirect_ray_budget);
            }
            detail_row("limits", summary);
            if (quality_preview) {
                std::wstring line = L"Final on last view";
                for (auto const& choice : {preview.output_producer, preview.primary, preview.visibility, preview.diffuse, preview.occlusion,
                                           preview.specular, preview.reconstruction}) {
                    if (choice.requested != renderer::FrameProvider::Unavailable) {
                        if (choice.requested != choice.effective) {
                            line += std::format(L" · {} → {}", renderer::provider_label(choice.requested),
                                                renderer::provider_label(choice.effective));
                        } else {
                            line += std::format(L" · {}", renderer::provider_label(choice.effective));
                        }
                    }
                }
                detail_row("providers", line);
                if (project_plan.publication.ray_scene) {
                    detail_row("layout",
                               std::format(L"Mesh BVH layout · {}",
                                           wide(scene::ray_traversal_labels.at(static_cast<unsigned>(limits.ray_build.traversal)))));
                }
            } else {
                detail_row("providers", L"Render a view to check provider availability.");
            }
            std::wstring reasons;
            for (auto const reason : preview.fallback_reasons()) {
                if (!reasons.empty()) {
                    reasons += L" · ";
                }
                reasons += renderer::fallback_label(reason);
            }
            if (!reasons.empty()) {
                detail_row("fallback", reasons);
            }
            y += 6.F;
        }
    }
    if (y == 0.F) {
        label(list, "project.settings.empty", {4.F, 0.F, bounds.width - 8.F, 28.F},
              form.modified_render_settings_only ? L"No modified settings found" : L"No settings found", muted);
    }
    controls.layout_scroll_content(list, form.scroll_y, y);
    scrollbar(dialog, "project.settings.scroll", {w - 24.F, bounds.y, 9.F, bounds.height}, form.scroll_y, y);
}

void Workspace::State::build_diagnostics_settings(Item& dialog, float w, float h, DocumentTab const& tab,
                                                  std::function<void(ProjectSettingsCommand)> const& edit) {
    static constexpr std::array names{L"Collection", L"History",        L"Device telemetry",
                                      L"Validation", L"External tools", L"Display and budgets"};
    auto const                  state = tab.project_settings_state;
    auto&                       form = *state;
    auto const&                 settings = tab.project_settings->diagnostics;
    auto const                  select = [this, state](std::optional<std::size_t> group) {
        state->group = group;
        state->scroll_y = 0.F;
        request();
    };
    bool const  sidebar = w >= 560.F;
    float const left = sidebar ? 175.F : 16.F;
    Box const   bounds{left, 81.F, w - left - 28.F, std::max(0.F, h - 93.F)};
    if (sidebar) {
        constexpr float step = 29.F;
        constexpr float rail_extent = step * static_cast<float>(names.size() + 1U);
        auto&           rail =
            dialog.add(node("project.diagnostics.groups", Role::Panel, {16.F, bounds.y, 147.F, bounds.height}, L"Diagnostics categories"));
        button(
            rail, "project.diagnostics.group.all", {0.F, 0.F, 147.F, 26.F}, L"All diagnostics", [select] { select({}); }, true,
            !form.group);
        for (std::size_t group = 0; group < names.size(); ++group) {
            button(
                rail, key("project.diagnostics.group", group), {0.F, step * static_cast<float>(group + 1U), 147.F, 26.F}, names[group],
                [select, group] { select(group); }, true, form.group == group);
        }
        controls.layout_scroll_content(rail, form.render_groups_scroll_y, rail_extent);
        scrollbar(dialog, "project.diagnostics.groups.scroll", {165.F, bounds.y, 7.F, bounds.height}, form.render_groups_scroll_y,
                  rail_extent);
    }
    auto const                                         schema = scene::diagnostics_setting_schema();
    std::array<std::vector<std::size_t>, names.size()> groups;
    for (std::size_t index = 0; index < schema.size(); ++index) {
        auto const& setting = schema[index];
        auto const  group = static_cast<std::size_t>(setting.group);
        if ((w < 560.F || !form.group || *form.group == group) &&
            (matches(wide(setting.label), form.search) || matches(wide(setting.description), form.search) ||
             matches(wide(setting.key), form.search) || matches(names[group], form.search))) {
            groups[group].push_back(index);
        }
    }
    bool const storage = !form.storage_project.empty() && !form.group && form.search.empty();
    float      extent = storage ? 136.F : 0.F;
    for (auto const& group : groups) {
        if (!group.empty()) {
            extent += 28.F + 32.F * static_cast<float>(group.size());
        }
    }
    auto& list = scroll(dialog, "project.settings.diagnostics.list", bounds, L"Project diagnostics settings", form.scroll_y, extent);
    float y = -form.scroll_y;
    if (storage) {
        label(list, "project.storage.heading", {4.F, y, bounds.width - 112.F, 28.F}, L"Project storage", accent, true);
        auto refresh = [state] {
            state->storage =
                core::async(core::Priority::Background, [path = state->storage_project] {
                    auto const       stats = tajs::project::ObjectReader(path).statistics();
                    constexpr double mib = 1048576.;
                    return std::vector<std::wstring>{
                        std::format(L"{} assets   ·   {} unique objects", stats.assets, stats.objects),
                        std::format(L"Catalog {:.2f} MiB   ·   {} packs, {:.2f} MiB", stats.catalog_bytes / mib, stats.packs,
                                    stats.packed_bytes / mib),
                        std::format(L"Retained   {} objects, {:.2f} MiB uncompressed", stats.retained, stats.retained_bytes / mib),
                        L"Close all readers before running --storage compact."};
                }).share();
        };
        if (!state->storage.valid())
            refresh();
        bool const ready = state->storage.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        button(
            list, "project.storage.refresh", {bounds.width - 100.F, y, 94.F, 26.F}, L"Refresh",
            [this, refresh] {
                refresh();
                request();
            },
            ready);
        y += 30.F;
        if (ready) {
            try {
                size_t i = 0;
                for (auto const& line : state->storage.get()) {
                    label(list, key("project.storage.row", i), {4.F, y + 24.F * i, bounds.width - 8.F, 24.F}, line, muted);
                    ++i;
                }
            } catch (std::exception const&) {
                label(list, "project.storage.error", {4.F, y, bounds.width - 8.F, 24.F}, L"Storage statistics unavailable", muted);
            }
        } else {
            label(list, "project.storage.loading", {4.F, y, bounds.width - 8.F, 24.F}, L"Reading storage statistics…", muted);
            request();
        }
        y += 106.F;
    }
    for (std::size_t group = 0; group < groups.size(); ++group) {
        if (groups[group].empty()) {
            continue;
        }
        label(list, key("project.diagnostics.heading", group), {.x = 4.F, .y = y, .width = bounds.width - 8.F, .height = 28.F},
              names[group], accent, true);
        y += 28.F;
        for (auto const index : groups[group]) {
            auto const& definition = schema[index];
            setting_row(list, "project.diagnostics." + std::string(definition.key), y, bounds.width, definition, definition.get(settings),
                        {}, [edit, setting = std::string(definition.key)](std::optional<std::wstring> value) {
                            edit({.property = setting, .value = std::move(value), .diagnostics = true});
                        });
            y += 32.F;
        }
    }
    if (extent == 0.F) {
        label(list, "project.diagnostics.empty", {.x = 4.F, .y = 0.F, .width = bounds.width - 8.F, .height = 28.F}, L"No settings found",
              muted);
    }
    scrollbar(dialog, "project.settings.scroll", {.x = w - 24.F, .y = bounds.y, .width = 9.F, .height = bounds.height}, form.scroll_y,
              extent);
}

void Workspace::State::build_editor_preferences(Item& dialog, float w, float h) {
    auto const  schema = editor_setting_schema();
    auto const& query = preferences_view->editor_search;
    auto const  match = [&](auto const& setting) {
        return matches(wide(setting.label), query) || matches(wide(setting.key), query) || matches(wide(setting.description), query);
    };
    auto const visible = [&](auto const& setting) { return !setting.presentation_key.empty() && match(setting); };
    auto const appearance = [](auto const& setting) { return setting.presentation_key.starts_with("prefs.appearance."); };
    auto const gpu_memory = [](auto const& setting) { return setting.presentation_key.starts_with("prefs.gpu_memory."); };
    auto const general_entries =
        std::ranges::count_if(schema, [&](auto const& s) { return visible(s) && !appearance(s) && !gpu_memory(s); });
    auto const appearance_entries = std::ranges::count_if(schema, [&](auto const& s) { return visible(s) && appearance(s); });
    auto const memory_entries = std::ranges::count_if(schema, [&](auto const& s) { return visible(s) && gpu_memory(s); });
    bool const cache_visible = matches(L"Derived Data Cache location clear disk budget", query) ||
                               std::ranges::any_of(assets::derived_data_setting_schema(), match);
    Box const  viewport{.x = 0.F, .y = 81.F, .width = w - 14.F, .height = std::max(0.F, h - 140.F)};
    auto&      content = dialog.add(node("settings.editor.content", Role::Panel, viewport, L"Editor settings"));
    float      y = 0.F;
    w = viewport.width;
    float const row_h = ui_style->control_height();
    float const heading_h = std::max(28.F, std::ceil(ui_style->line_height(TextRole::Heading)) + 6.F);

    auto const apply_edit = [this](EditorSetting const* definition, std::optional<std::wstring> input) {
        try {
            auto const text = input ? utf8(*input) : std::string{};
            edit_editor_setting(preferences_view->editor, *definition, input ? std::optional<std::string_view>{text} : std::nullopt);
            preferences_view->error.clear();
        } catch (std::exception const& error) {
            preferences_view->error = wide(error.what());
        }
        request();
    };

    auto const render_setting = [&](EditorSetting const& setting, std::string_view inactive_reason = {}) {
        auto const  id = std::string(setting.presentation_key);
        float const used = setting_row(
            content, id, y, w - 16.F, setting, setting.get(preferences_view->editor), setting.choice_labels,
            [apply_edit, definition = &setting](std::optional<std::wstring> input) { apply_edit(definition, std::move(input)); }, true,
            inactive_reason);
        y += used;
    };

    for (auto const& setting : schema) {
        if (visible(setting) && !appearance(setting) && !gpu_memory(setting)) {
            render_setting(setting);
        }
    }

    if (appearance_entries > 0 || (query.empty())) {
        auto const  preview_profile = preferences_view->editor.typography_profile();
        auto const  preview_style = ui::make_shared_ui_style(editor_theme, preview_profile);
        auto const& resolved_control = *preview_style->role(TextRole::Control);
        auto const& resolved_code = *preview_style->role(TextRole::Code);
        auto const* width_axis = resolved_control.find_axis(ui::axis_tag_wdth);
        bool const  has_variable_width = width_axis && width_axis->variable();

        label(content, "prefs.appearance.heading", {16.F, y, w - 32.F, heading_h}, L"Appearance", accent, true);
        y += heading_h;

        auto const open_family_picker = [this, apply_edit](EditorSetting const& setting, std::string const& anchor_id,
                                                           std::wstring default_label) {
            auto const* anchor = tree.find(anchor_id);
            if (!anchor) {
                return;
            }
            auto const            current = std::get<std::string>(setting.get(preferences_view->editor));
            std::vector<MenuItem> items;
            items.push_back({.id = anchor_id + ".default",
                             .label = current.empty() ? L"✓ " + default_label : default_label,
                             .choose = [apply_edit, definition = &setting] { apply_edit(definition, L""); }});
            auto const families = ui::installed_font_families();
            for (std::size_t i = 0; i < families.size(); ++i) {
                auto const&  family = families[i];
                auto const   utf8_name = utf8(family.canonical_name);
                std::wstring display = family.localized_name.empty() ? family.canonical_name : family.localized_name;
                if (family.has_variations) {
                    display += L" (variable)";
                }
                items.push_back(
                    {.id = anchor_id + ".f." + std::to_string(i),
                     .label = current == utf8_name ? L"✓ " + display : display,
                     .choose = [apply_edit, definition = &setting, chosen = family.canonical_name] { apply_edit(definition, chosen); },
                     .keywords = family.canonical_name});
            }
            open_menu("menu." + anchor_id, anchor->bounds, std::move(items), true);
        };

        for (auto const& setting : schema) {
            if (!visible(setting) || !appearance(setting)) {
                continue;
            }
            std::string_view inactive;
            if (setting.key == "ui_width" && !has_variable_width) {
                inactive = "The selected interface family has no variable wdth axis.";
            } else if (setting.key == "ui_optical_points" && preferences_view->editor.ui_optical_mode != ui::OpticalMode::Fixed) {
                inactive = "Active only when Optical sizing is Fixed.";
            }
            render_setting(setting, inactive);
            if (setting.key == "ui_family" || setting.key == "ui_code_family") {
                auto const pick_id = std::string(setting.presentation_key) + ".pick";
                bool const is_code = setting.key == "ui_code_family";
                auto const btn_w = std::min(w - 54.F, 190.F);
                button(content, pick_id, {38.F, y, btn_w, row_h}, is_code ? L"Choose installed code font…" : L"Choose installed font…",
                       [open_family_picker, &setting, pick_id, is_code] {
                           open_family_picker(setting, pick_id, is_code ? L"Inherit interface family" : L"Default (Segoe UI)");
                       });
                std::wstring status_text;
                if (!is_code && resolved_control.used_fallback_family && !preferences_view->editor.ui_family.empty()) {
                    status_text = std::format(L"Unavailable · fallback: {}", resolved_control.effective_family);
                } else if (is_code && resolved_code.used_fallback_family && !preferences_view->editor.ui_code_family.empty()) {
                    status_text = std::format(L"Unavailable · fallback: {}", resolved_code.effective_family);
                } else {
                    auto const& active_resolved = is_code ? resolved_code : resolved_control;
                    status_text = std::format(L"Effective: {}{}", active_resolved.effective_family,
                                              active_resolved.variable_capable ? L" (variable)" : L"");
                }
                label(content, pick_id + ".effective", {46.F + btn_w, y, std::max(0.F, w - 62.F - btn_w), row_h}, status_text,
                      (!is_code && resolved_control.used_fallback_family) || (is_code && resolved_code.used_fallback_family) ? warning
                                                                                                                             : muted);
                y += row_h + 6.F;
            }
        }

        // Live preview box styled with the draft appearance before Apply.
        {
            float const p_heading_h = std::ceil(preview_style->line_height(TextRole::Heading)) + 4.F;
            float const p_body_h = std::ceil(preview_style->line_height(TextRole::Body)) + 4.F;
            float const p_ctrl_h = preview_style->control_height();
            float const p_cap_h = std::ceil(preview_style->line_height(TextRole::Caption)) + 4.F;
            float const p_code_h = std::ceil(preview_style->line_height(TextRole::Code)) + 4.F;
            float const p_gap = preview_style->section_gap() * .5F;
            float const box_h = 16.F + p_heading_h + p_body_h + p_ctrl_h + p_cap_h + p_code_h + 5.F * p_gap;
            auto&       preview =
                region(content, "prefs.appearance.preview", Role::Group, {16.F, y, w - 32.F, box_h}, L"Appearance preview", header);
            preview.style = preview_style;
            float py = 8.F;
            auto  add_preview_line = [&](std::string id, std::wstring sample, TextRole role, Color color, float lh) {
                auto       item = node(std::move(id), Role::Label, {10.F, py, std::max(0.F, w - 52.F), lh}, std::move(sample));
                auto const st = preview_style->role(role);
                item.text_style = st;
                item.on_paint = [st, color](Item const& self, DrawList& out) {
                    caption(out, self.bounds, self.label, st, color, TextOverflow::Ellipsis);
                };
                preview.add(std::move(item));
                py += lh + p_gap;
            };
            add_preview_line("prefs.appearance.preview.heading", L"Heading · Zażółć gęślą jaźń · Łódź", TextRole::Heading, text,
                             p_heading_h);
            add_preview_line("prefs.appearance.preview.body", L"Body · WiIl1 0O 12,50 ms · abc אבג 123", TextRole::Body, text, p_body_h);
            auto sample_btn =
                node("prefs.appearance.preview.button", Role::Button, {10.F, py, std::min(180.F, w - 52.F), p_ctrl_h}, L"Sample control");
            ui::style_button(sample_btn, *preview_style, {.active = true});
            ui::bind_button(sample_btn, [] {});
            preview.add(std::move(sample_btn));
            py += p_ctrl_h + p_gap;
            add_preview_line("prefs.appearance.preview.caption",
                             std::format(L"Caption · {} · {:.0f}% · {}", resolved_control.effective_family,
                                         preferences_view->editor.ui_text_scale,
                                         preferences_view->editor.ui_density == ui::Density::Compact       ? L"Compact"
                                         : preferences_view->editor.ui_density == ui::Density::Comfortable ? L"Comfortable"
                                                                                                           : L"Standard"),
                             TextRole::Caption, muted, p_cap_h);
            add_preview_line("prefs.appearance.preview.code", L"Code · [renderer] 0x00A4 frame_ms=4.12", TextRole::Code, muted, p_code_h);
            y += box_h + 8.F;
        }

        // Reset Appearance preserves general settings, docking, and keybinds.
        button(
            content, "prefs.reset_appearance", {16.F, y, std::min(180.F, w - 32.F), row_h}, L"Reset Appearance",
            [this] {
                commit_edit(true);
                preferences_view->editor.reset_appearance();
                preferences_view->error.clear();
                request();
            },
            !preferences_view->editor.appearance_is_default());
        y += row_h + 8.F;
    }

    if (query.empty()) {
        auto const half = std::min(190.F, (w - 42.F) * .5F);
        button(content, "prefs.reset", {.x = 17.0F, .y = y + 1.0F, .width = half, .height = row_h},
               w < 400.F ? L"Reset" : L"Reset to defaults", [this] {
                   commit_edit(true);
                   for (auto const& setting : editor_setting_schema()) {
                       if (!setting.presentation_key.empty()) {
                           edit_editor_setting(preferences_view->editor, setting, std::nullopt);
                       }
                   }
                   preferences_view->error.clear();
                   request();
               });
        button(content, "prefs.reset_layout", {.x = 25.F + half, .y = y + 1.0F, .width = half, .height = row_h},
               w < 430.F ? L"Reset layout" : L"Restore default panel layout", [this] { send({.action = Action::ResetWorkspaceLayout}); });
        y += row_h + 8.F;
    } else if (!general_entries && !appearance_entries && !memory_entries && !cache_visible) {
        label(content, "settings.editor.empty", {16.F, y, w - 32.F, heading_h}, L"No settings found", muted);
        y += heading_h;
    }
    if (cache_visible) {
        auto& cache = content.add(
            node("settings.editor.cache", Role::Group, {.x = 0.0F, .y = y, .width = w, .height = 341.0F}, L"Derived Data Cache"));
        build_cache_preferences(cache, w);
        y += 341.0F;
    }
    if (memory_entries) {
        label(content, "prefs.gpu_memory.heading", {16.F, y, w - 32.F, heading_h}, L"GPU memory", accent, true);
        y += heading_h;
        float const help_h =
            std::max(26.F, std::ceil(ui::measure_text(L"Limits apply to new allocations. Very low limits can prevent rendering.",
                                                      std::max(1.F, w - 32.F), ui_style->role(TextRole::Control), TextOverflow::Wrap)
                                         .height) +
                               4.F);
        label(content, "prefs.gpu_memory.help", {16.F, y, w - 32.F, help_h},
              L"Limits apply to new allocations. Very low limits can prevent rendering.", muted, false, TextOverflow::Wrap);
        y += help_h;
        for (auto const& setting : schema) {
            if (visible(setting) && gpu_memory(setting)) {
                render_setting(setting);
            }
        }
    }
    controls.layout_scroll_content(content, preferences_view->editor_scroll, y);
    scrollbar(dialog, "settings.editor.scroll", {.x = w, .y = viewport.y, .width = 10.0F, .height = viewport.height},
              preferences_view->editor_scroll, y);
}

void Workspace::State::build_settings_tabs(Item& parent, bool project_selected) {
    auto& tabs = region(parent, "settings.tabs", Role::TabList, {.x = 16.F, .y = 7.F, .width = 176.F, .height = 29.F}, L"Settings");
    button(
        tabs, "settings.tab.editor", {.width = 84.F, .height = 28.F}, L"Editor",
        [this, project_selected] {
            if (project_selected) {
                send({.action = Action::Preferences});
            }
        },
        true, !project_selected, Role::Tab);
    button(
        tabs, "settings.tab.project", {.x = 88.F, .width = 88.F, .height = 28.F}, L"Project",
        [this, project_selected] {
            if (!project_selected) {
                send({.action = Action::ProjectSettings});
            }
        },
        project_open, project_selected, Role::Tab);
    ui::bind_tabs(tabs, tree, project_selected ? "settings.tab.project" : "settings.tab.editor");
}

Workspace::State::Item& Workspace::State::settings_shell(Item& root, Box& bounds, bool project, bool second, std::wstring const& query,
                                                         std::function<void(bool)> choose, std::function<void(std::wstring)> search) {
    auto& shell = region(root, "settings", Role::Panel, bounds, L"Settings");
    build_settings_tabs(shell, project);
    bounds.height = std::max(0.F, bounds.height - 40.F);
    auto& panel = region(shell, project ? "project.settings.document" : "editor.settings.document", Role::Panel,
                         {0.F, 40.F, bounds.width, bounds.height}, project ? L"Project Settings" : L"Editor Settings");
    auto& tabs = region(panel, "settings.categories", Role::TabList, {16.F, 6.F, 210.F, 27.F}, L"Categories");
    button(
        tabs, project ? "project.settings.rendering" : "settings.editor.general", {0.F, 0.F, 95.F, 27.F},
        project ? L"Rendering" : L"General", [choose] { choose(false); }, true, !second, Role::Tab);
    button(
        tabs, project ? "project.settings.diagnostics" : "settings.editor.keybinds", {100.F, 0.F, 105.F, 27.F},
        project ? L"Diagnostics" : L"Keybinds", [choose] { choose(true); }, true, second, Role::Tab);
    ui::bind_tabs(tabs, tree,
                  project ? (second ? "project.settings.diagnostics" : "project.settings.rendering")
                          : (second ? "settings.editor.keybinds" : "settings.editor.general"));
    auto const search_width = bounds.width - 32.F - (project && !second ? modified_filter_width + 8.F : 0.F);
    edit_field(panel, project ? "project.settings.search" : "settings.editor.search", {16.F, 43.F, std::max(50.F, search_width), 27.F},
               L"Search settings", query, std::move(search), true, true);
    return panel;
}

void Workspace::State::build_preferences(Item& root, Box bounds) {
    auto& form = *preferences_view;
    auto& panel = settings_shell(
        root, bounds, false, form.keybind_page, form.editor_search,
        [this](bool second) {
            preferences_view->capture_keybind.reset();
            preferences_view->keybind_page = second;
            request();
        },
        [this](std::wstring query) {
            auto& current = *preferences_view;
            current.editor_search = std::move(query);
            current.editor_scroll = current.keybind_scroll = 0.F;
            current.capture_keybind.reset();
            auto const match = [&](auto const& field) {
                return matches(wide(field.label), current.editor_search) || matches(wide(field.description), current.editor_search) ||
                       matches(wide(field.key), current.editor_search);
            };
            bool const general = std::ranges::any_of(editor_setting_schema(),
                                                     [&](auto const& field) { return !field.presentation_key.empty() && match(field); }) ||
                                 matches(L"Derived Data Cache location clear disk budget", current.editor_search) ||
                                 std::ranges::any_of(assets::derived_data_setting_schema(), match);
            bool const shortcuts = std::ranges::any_of(editor_commands(), [&](auto const& command) {
                return matches(std::wstring(command.label) + L" " + std::wstring(shortcut_scope_name(command.scope)),
                               current.editor_search);
            });
            if (general != shortcuts)
                current.keybind_page = shortcuts;
            request();
        });
    if (form.keybind_page) {
        build_keybind_preferences(panel, bounds);
    } else {
        build_editor_preferences(panel, bounds.width, bounds.height);
    }
    bool const error = !preferences_view->error.empty();
    bool const pending = Workspace::preferences_dirty(form);
    label(panel, "settings.status",
          {.x = 16.0F, .y = bounds.height - 47.0F, .width = std::max(0.F, bounds.width - 267.0F), .height = 26.0F},
          error     ? form.error
          : pending ? L"Unapplied preferences"
                    : form.status,
          error || pending ? warning : muted);
    button(
        panel, "settings.revert", {.x = bounds.width - 246.0F, .y = bounds.height - 42.0F, .width = 72.0F, .height = 27.0F}, L"Revert",
        [this] {
            commit_edit(true);
            auto& current = *preferences_view;
            current.editor = current.saved_editor;
            current.cache.draft = current.cache.saved;
            current.cache.budget = budget_value(current.cache.saved.budget_bytes);
            current.error.clear();
            current.status = L"Reverted unsaved preferences";
            request();
        },
        pending);
    button(
        panel, "settings.apply", {.x = bounds.width - 166.0F, .y = bounds.height - 42.0F, .width = 72.0F, .height = 27.0F}, L"Apply",
        [this] { apply_preferences(); }, true, true);
    button(panel, "settings.close", {.x = bounds.width - 86.0F, .y = bounds.height - 42.0F, .width = 70.0F, .height = 27.0F}, L"Close",
           [this] {
               if (auto const* tab = active_tab()) {
                   send_document({DocumentAction::Close, tab->view, tab->document});
               }
           });
}

void Workspace::State::refresh_import_defaults() {
    auto& form = *modal;
    form.import_allow_missing_textures = false;
    auto const& request = *form.import_request;
    if (request.source.empty() && !request.existing) {
        return;
    }
    assets::NativeImportOptions options;
    options.existing = request.existing;
    try {
        form.import_allow_missing_textures =
            assets::native_import_model_options(native_assets(), request.source, options).allow_missing_textures;
    } catch (std::filesystem::filesystem_error const&) {
        // The confirmation validates paths and reports failures inside the dialog.
    }
}

void Workspace::State::build_import_options(Item& dialog, float const w) {
    auto const& form = *modal->import_request;
    bool const  editing_source = !form.existing || form.relink;
    bool const  editing_destination = project_open && !form.existing;
    auto const  source_kind = assets::native_import_source_kind(form.source);
    bool const  batch = !form.additional_sources.empty();
    bool const  model = source_kind == assets::AssetKind::Scene || std::ranges::any_of(form.additional_sources, assets::is_model_source);
    bool const  hdr = source_kind == assets::AssetKind::EnvironmentTexture;
    auto        format = form.source.extension().wstring();
    if (batch) {
        auto const models =
            std::ranges::count_if(form.additional_sources, assets::is_model_source) + (source_kind == assets::AssetKind::Scene ? 1 : 0);
        format = std::format(L"Models · {}      Other files · {}", models,
                             form.additional_sources.size() + 1U - static_cast<std::size_t>(models));
    } else if (source_kind) {
        format.erase(0U, 1U);
        std::ranges::transform(format, format.begin(), [](wchar_t ch) { return static_cast<wchar_t>(std::towupper(ch)); });
        if (format == L"GLB" || format == L"GLTF") {
            format = L"glTF (" + format + L")";
        }
    } else {
        format = form.source.empty() ? L"Choose a source file" : L"Unsupported source format";
    }
    auto const source_changed = [this](std::vector<std::filesystem::path> paths) {
        modal->import_request->select_sources(std::move(paths));
        modal->error.clear();
        refresh_import_defaults();
        request();
    };
    auto const destination_changed = [this](std::filesystem::path path) {
        modal->import_request->destination = std::move(path);
        modal->error.clear();
        request();
    };
    auto const browse = [this](auto const& picker, auto const& apply) {
        try {
            if (auto path = picker(); !path.empty()) {
                apply(std::move(path));
            }
        } catch (std::exception const& error) {
            modal->error = wide(error.what());
            request();
        }
    };
    float const field_x = 126.F;
    float const field_width = w - field_x - 17.F;
    auto const  field_label = [&](std::string id, float y, std::wstring name) {
        label(dialog, std::move(id), {17.F, y, field_x - 23.F, 27.F}, std::move(name), muted);
    };
    field_label("import.source.label", 48.F, form.existing && !form.relink ? L"Original" : L"Source");
    if (editing_source) {
        if (batch) {
            label(dialog, "import.source", {field_x, 48.F, field_width - 81.F, 27.F},
                  std::format(L"{} files · {}", form.additional_sources.size() + 1U, form.source.filename().wstring()));
            auto& names = tooltips["import.source"];
            names = form.source.wstring();
            for (auto const& path : form.additional_sources) {
                names += L"\n" + path.wstring();
            }
        } else {
            edit_field(dialog, "import.source", {field_x, 48.F, field_width - 81.F, 27.F}, L"Source file", form.source.wstring(),
                       [source_changed](std::wstring const& value) { source_changed({value}); });
        }
        button(dialog, "import.source.browse", {w - 92.F, 48.F, 75.F, 27.F}, L"Browse…", [this, browse, source_changed] {
            browse([this] { return window.select_asset_sources(!modal->import_request->existing); }, source_changed);
        });
    } else {
        label(dialog, "import.source", {field_x, 48.F, field_width, 27.F}, form.source.filename().wstring());
        tooltips["import.source"] = form.source.wstring();
    }
    field_label("import.format.label", 80.F, batch ? L"Selection" : L"Format");
    label(dialog, "import.format", {field_x, 80.F, field_width, 27.F}, std::move(format));
    field_label("import.destination.label", 112.F, L"Destination");
    if (editing_destination) {
        edit_field(dialog, "import.destination", {field_x, 112.F, field_width - 81.F, 27.F}, L"Content folder", form.destination.wstring(),
                   destination_changed);
        button(dialog, "import.destination.browse", {w - 92.F, 112.F, 75.F, 27.F}, L"Browse…", [this, browse, destination_changed] {
            browse([this] { return window.select_folder(modal->import_request->destination); }, destination_changed);
        });
    } else {
        label(dialog, "import.destination", {field_x, 112.F, field_width, 27.F},
              form.existing ? L"Existing asset folders" : L"Unsaved project");
    }

    if (editing_destination) {
        label(dialog, "import.layout", {17.F, 205.F, w - 34.F, 22.F}, L"Creates missing folders and a subfolder per new source.", muted);
    }

    if (model) {
        bool const allow_missing = form.allow_missing_textures.value_or(modal->import_allow_missing_textures);
        button(
            dialog, "import.allow_missing_textures", {17.F, 144.F, w - 34.F, 27.F}, L"Allow missing textures",
            [this, allow_missing] {
                modal->import_request->allow_missing_textures = !allow_missing;
                request();
            },
            true, allow_missing, Role::Toggle, allow_missing ? L"On" : L"Off");
        if (form.placement) {
            button(
                dialog, "import.place", {17.F, 176.F, w - 34.F, 27.F},
                batch ? L"Place linked models in Scene" : L"Place linked instance in Scene",
                [this] {
                    modal->import_request->place = !modal->import_request->place;
                    request();
                },
                true, form.place, Role::Toggle, form.place ? L"On" : L"Off");
        }
    } else if (hdr && !form.existing && !batch) {
        bool const environment = form.kind != assets::AssetKind::Texture2D;
        button(
            dialog, "import.as_environment", {17.F, 144.F, w - 34.F, 27.F}, L"Import as environment map",
            [this, environment] {
                modal->import_request->kind = environment ? assets::AssetKind::Texture2D : assets::AssetKind::EnvironmentTexture;
                request();
            },
            true, environment, Role::Toggle, environment ? L"On" : L"Off");
    }
}

void Workspace::show_import_review(std::shared_ptr<assets::ImportReview const>   review,
                                   std::function<void(std::string, std::string)> respond, std::string focus, bool reimport,
                                   ui::ReviewBrowser::ChooseBatch batch) {
    auto& s = *state_;
    auto& form = s.begin_modal();
    form.title = reimport ? L"Review reimport" : L"Review import";
    auto& view = form.review.emplace(State::ReviewView{});
    view.reimport = reimport;
    view.summary = wide(review->summary);
    view.proposal = std::move(review);
    view.respond = std::move(respond);
    view.batch = std::move(batch);
    auto const&                  rows = view.proposal->rows;
    std::vector<ui::ReviewEntry> entries;
    entries.reserve(rows.size());
    std::map<std::vector<assets::ImportChoice> const*, std::shared_ptr<std::vector<ui::ReviewOption>>> targets;
    for (auto const& row : rows) {
        view.blocking += row.blocking;
        view.problems += row.blocking || row.warning;
        auto& entry = entries.emplace_back();
        entry.key = row.key;
        if (view.batch && row.key.starts_with("compression:") && !row.choices.empty())
            entry.group = L"Compression";
        entry.parent = row.parent;
        entry.title = wide(row.title);
        entry.detail = wide(row.detail);
        entry.identity = wide(row.key);
        entry.blocking = row.blocking;
        entry.warning = row.warning;
        entry.previous = wide(row.previous);
        entry.local = wide(row.local);
        entry.incoming = wide(row.incoming);
        entry.selected = row.selected;
        entry.dependencies = row.dependencies;
        entry.before_image = row.before_image;
        entry.after_image = row.after_image;
        if (row.key == "hierarchy")
            view.hierarchy = row.selected;
        if (row.targets && !row.blocking) {
            entry.technical_detail = entry.detail;
            entry.detail = row.selected == "owned"
                               ? (reimport ? L"Apply changes from the file and keep local edits." : L"Create a new asset in this project.")
                               : L"The selected mapping determines which project asset this file uses.";
        }
        if (row.key.starts_with("assignment:") && !row.blocking && row.local == row.incoming) {
            entry.technical_detail = entry.detail;
            entry.detail = L"The file and the project use the same material.";
            entry.previous.clear();
            entry.local.clear();
            entry.incoming.clear();
        }
        for (auto const& [label, value] : row.properties) {
            if (label != "Native ID")
                entry.fields.push_back({label, wide(label), wide(value)});
        }
        if (row.targets) {
            auto& shared = targets[row.targets.get()];
            if (!shared) {
                shared = std::make_shared<std::vector<ui::ReviewOption>>();
                for (auto const& target : *row.targets) {
                    shared->push_back({target.value, wide(target.label)});
                }
            }
            entry.shared_options = shared;
            if (!row.selected.empty() && row.selected != "owned") {
                auto const current = std::ranges::find(*shared, row.selected, &ui::ReviewOption::value);
                if (current != shared->end())
                    entry.fields.push_back({"selection", L"Selection", current->label});
            }
        }
        for (auto const& option : row.choices) {
            entry.options.push_back({option.value, wide(option.label)});
            if (!entry.group.empty() && option.value == "automatic")
                entry.options.back().group_label = L"Auto (per texture)";
            if (option.value == row.selected && row.key != "hierarchy") {
                entry.fields.push_back({"selection", L"Selection", entry.options.back().label});
            }
        }
    }
    if (view.blocking && (focus.empty() || focus == "overview")) {
        auto const first = std::ranges::find(rows, true, &assets::ImportReviewRow::blocking);
        focus = first->key;
    }
    s.review_browser.reset(std::move(entries), focus);
    auto const selected = s.review_browser.selected_key();
    s.pending_focus = selected.empty() ? "import.review.cancel" : "import.review.row." + selected;
    s.request();
}

void Workspace::State::build_import_review(Item& root) {
    auto&       view = *modal->review;
    float const w = std::clamp(width - 24.F, 480.F, 980.F);
    float const h = std::clamp(height - 24.F, 300.F, 680.F);
    auto& dialog = ui::add_modal_dialog(root, "modal", {.width = width, .height = height}, {(width - w) * .5F, (height - h) * .5F, w, h},
                                        modal->title, editor_theme);
    label(dialog, "modal.title", {16.F, 8.F, 158.F, 28.F}, modal->title, accent, true);
    label(dialog, "import.review.summary", {16.F, 38.F, w - 32.F, 38.F}, view.summary, text, false, TextOverflow::Wrap);
    tooltips["import.review.summary"] = view.summary;
    if (!view.proposal) {
        ui::task_progress(dialog, "import.updating", {174.F, 8.F, w - 190.F, 28.F}, *ui_style, L"Updating review…", std::nullopt,
                          cancel_import);
        review_browser.build(
            dialog, "import.pending", {16.F, 82.F, w - 32.F, h - 138.F}, controls, [](std::string) {}, [](std::string, std::string) {});
        for (auto& child : dialog.children)
            if (child->id == "import.pending")
                child->enabled = false;
        return;
    }
    auto status = view.blocking   ? std::format(L"{} {} before you can apply changes", view.blocking,
                                                view.blocking == 1 ? L"decision needed" : L"decisions needed")
                  : view.reimport ? std::wstring(L"Ready to reimport")
                                  : std::wstring(L"Ready to import");
    if (auto const warnings = view.problems - view.blocking; warnings)
        status += std::format(L"   ·   {} {}", warnings, warnings == 1 ? L"warning" : L"warnings");
    label(dialog, "import.review.status", {174.F, 8.F, w - 190.F, 28.F}, status, view.blocking ? warning : muted);
    if (!view.hierarchy.empty())
        label(dialog, "import.review.layout", {140.F, h - 42.F, w - 410.F, 28.F},
              view.hierarchy == "replace" ? L"Layout will be replaced when you apply changes." : L"Current layout will be kept.", text);
    review_browser.build(
        dialog, "import.review", {16.F, 82.F, w - 32.F, h - 138.F}, controls,
        [this](std::string focus) {
            if (!focus.empty()) {
                pending_focus = std::move(focus);
            }
            request();
        },
        [this](std::string key, std::string value) {
            if (!modal || !modal->review || !modal->review->proposal)
                return;
            if (key == "hierarchy") {
                auto& current = *modal->review;
                if (current.hierarchy.empty()) {
                    --current.blocking;
                    --current.problems;
                }
                current.hierarchy = value;
                current.respond(key, value);
                review_browser.resolve(key, value);
                request();
                return;
            }
            modal->review->action = std::move(key);
            modal->review->value = std::move(value);
            finish_modal(0U);
        },
        [this](std::vector<std::string> keys, std::string value) {
            if (!modal || !modal->review || !modal->review->proposal || !modal->review->batch)
                return;
            modal->review->action = keys.front();
            modal->review->keys = std::move(keys);
            modal->review->value = std::move(value);
            finish_modal(0U);
        });
    button(dialog, "import.review.retry", {16.F, h - 42.F, 110.F, 28.F}, L"Retry source", [this] {
        modal->review->action = "retry";
        finish_modal(1U);
    });
    button(
        dialog, "import.review.accept", {w - 240.F, h - 42.F, 132.F, 28.F}, view.reimport ? L"Apply changes" : L"Import",
        [this] {
            modal->review->action = "accept";
            finish_modal(0U);
        },
        view.blocking == 0 && !view.proposal->rows.empty(), true);
    button(dialog, "import.review.cancel", {w - 100.F, h - 42.F, 84.F, 28.F}, L"Cancel", [this] { finish_modal(2U); });
}

void Workspace::State::build_modal(Item& root) {
    if (!modal) {
        return;
    }
    if (modal->review) {
        build_import_review(root);
        return;
    }
    if (modal->history) {
        build_history(root, *modal);
        return;
    }
    if (modal->experiment) {
        build_experiment(root);
        return;
    }
    bool const pick = static_cast<bool>(modal->apply_color);
    bool const text_prompt = static_cast<bool>(modal->apply_text);
    bool const confirm = !modal->confirm_button.empty();
    auto const w = std::min(490.F, width - 24.0F);
    auto const modal_style = ui_style->role(TextRole::Control);
    auto const message_height = std::ceil(ui::measure_text(modal->message, w - 34.0F, modal_style, TextOverflow::Wrap).height);
    auto const prompt_height = std::max(170.0F, std::min(height - 24.0F, message_height + 114.0F));
    auto const h = modal->import_request ? 296.F : pick ? 208.F : prompt_height;
    auto&      dialog =
        ui::add_modal_dialog(root, "modal", {.width = width, .height = height},
                             {.x = (width - w) * .5F, .y = (height - h) * .5F, .width = w, .height = h}, modal->title, editor_theme);
    label(dialog, "modal.title", {.x = 16.0F, .y = 10.0F, .width = w - 32.0F, .height = 28.0F}, modal->title, accent, true);
    float y = 48.0F;
    if (modal->import_request) {
        build_import_options(dialog, w);
    } else if (pick) {
        float const             column = (w - 32.0F) / 3.0F;
        std::array const        channels{&DirectX::XMFLOAT3::x, &DirectX::XMFLOAT3::y, &DirectX::XMFLOAT3::z};
        std::array const        names{L"Red", L"Green", L"Blue"};
        float const             scale = std::max({1.0F, modal->color.x, modal->color.y, modal->color.z});
        DirectX::XMFLOAT3 const normalized{modal->color.x / scale, modal->color.y / scale, modal->color.z / scale};
        auto       swatch = node("color.preview", Role::Image, {.x = 17.0F, .y = y, .width = w - 34.0F, .height = 34.0F}, L"Color preview");
        auto const hex = color_code(normalized);
        swatch.value = hex;
        swatch.on_paint = [fill = ui::rgb(static_cast<unsigned>(std::wcstoul(hex.c_str() + 1, nullptr, 16)))](
                              Item const& self, DrawList& out) { surface(out, self.bounds, fill, true); };
        dialog.add(std::move(swatch));
        y += 41.0F;
        for (unsigned i = 0U; i < channels.size(); ++i) {
            auto const channel = channels[i];
            auto const x = 16.0F + column * static_cast<float>(i);
            label(dialog, key("color.label", i), {.x = x, .y = y, .width = column - 5.0F, .height = 20.0F}, names[i]);
            edit_field(dialog, key("color.linear", i), {.x = x, .y = y + 20.0F, .width = column - 5.0F, .height = 26.0F}, names[i],
                       number(modal->color.*channel), [this, channel](std::wstring const& value) {
                           wchar_t*   end = nullptr;
                           auto const component = std::wcstof(value.c_str(), &end);
                           if (end == value.c_str() || *end || !std::isfinite(component) || component < 0.0F) {
                               modal->error = L"Color channels must be finite and nonnegative.";
                           } else {
                               modal->color.*channel = component;
                               modal->error.clear();
                           }
                           request();
                       });
        }
    } else if (text_prompt) {
        edit_field(dialog, "modal.asset_value", {.x = 17.0F, .y = 52.0F, .width = w - 34.0F, .height = 29.0F}, modal->title, modal->entry,
                   [this](std::wstring value) { modal->entry = std::move(value); });
    } else {
        label(dialog, "modal.message", {.x = 17.0F, .y = y, .width = w - 34.0F, .height = h - 108.0F}, modal->message, text, false,
              TextOverflow::Wrap);
    }
    label(dialog, "modal.error", {.x = 17.0F, .y = h - 63.0F, .width = w - 34.0F, .height = 23.0F}, modal->error, warning);
    auto const button_y = h - 37.0F;
    if (confirm) {
        button(
            dialog, "modal.confirm", {.x = w - 169.0F, .y = button_y, .width = 74.0F, .height = 27.0F}, modal->confirm_button,
            [this] { finish_modal(0U); }, true, true);
    } else if (!pick && !text_prompt) {
        bool const alternate = !modal->alternate_button.empty();
        auto const accept_width = std::max(70.0F, std::ceil(TextLine(modal->accept_button, 27.0F, modal_style).width()) + 20.0F);
        auto const alternate_width =
            alternate ? std::max(75.0F, std::ceil(TextLine(modal->alternate_button, 27.0F, modal_style).width()) + 20.0F) : 0.0F;
        auto const  available = std::max(0.0F, w - 32.0F - 72.0F - (alternate ? 16.0F : 8.0F));
        auto const  scale = std::min(1.0F, available / (accept_width + alternate_width));
        float const alternate_x = w - 87.0F - 8.0F - alternate_width * scale;
        float const accept_x = alternate_x - (alternate ? 8.0F : 0.0F) - accept_width * scale;
        button(
            dialog, "modal.save", {.x = accept_x, .y = button_y, .width = accept_width * scale, .height = 27.0F}, modal->accept_button,
            [this] { finish_modal(0U); }, true, true);
        if (alternate) {
            button(dialog, "modal.discard", {.x = alternate_x, .y = button_y, .width = alternate_width * scale, .height = 27.0F},
                   modal->alternate_button, [this] { finish_modal(1U); });
        }
    } else {
        button(
            dialog, "modal.apply", {.x = w - 169.0F, .y = button_y, .width = 74.0F, .height = 27.0F}, L"Apply",
            [this] { finish_modal(0U); }, true, true);
    }
    button(dialog, "modal.cancel", {.x = w - 87.0F, .y = button_y, .width = 72.0F, .height = 27.0F}, L"Cancel",
           [this] { finish_modal(2U); });
}
} // namespace tajs::editor
