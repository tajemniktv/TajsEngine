#include "editor/workspace_internal.h"

#include "editor/scene_tools.h"
#include "engine/scene/authoring.h"
#include "engine/scene/components.h"
#include "engine/scene/material_properties.h"
#include "engine/scene/units.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>

namespace tajs::editor {
using namespace ui;
using scene::MaterialProperty;
using scene::MaterialPropertyKind;
using scene::MaterialPropertyRange;
using scene::MaterialPropertyUnit;

namespace {

constexpr double gibibyte = 1024.0 * 1024.0 * 1024.0;
constexpr double mebibyte = 1024.0 * 1024.0;

std::wstring budget_value(std::uint64_t bytes) {
    return std::format(L"{:.9g}", static_cast<double>(bytes) / gibibyte);
}

std::wstring cache_size(std::uint64_t bytes) {
    if (!bytes) return L"0 MiB";
    if (bytes < mebibyte) return std::format(L"{:.1f} KiB", static_cast<double>(bytes) / 1024.0);
    if (bytes < gibibyte) return std::format(L"{:.1f} MiB", static_cast<double>(bytes) / mebibyte);
    return std::format(L"{:.2f} GiB", static_cast<double>(bytes) / gibibyte);
}

std::uint64_t read_budget(std::wstring_view value, std::uint64_t original) {
    if (value == budget_value(original)) return original;
    const std::wstring text(value);
    wchar_t *end = nullptr;
    const auto bytes = std::wcstold(text.c_str(), &end) * gibibyte;
    if (end == text.c_str() || *end || !std::isfinite(bytes) || bytes < 1 || bytes >= std::ldexp(1.0L, 64)) {
        throw std::invalid_argument("Enter a positive cache budget in GiB.");
    }
    return static_cast<std::uint64_t>(bytes);
}

constexpr auto first_texture_property = static_cast<unsigned>(MaterialProperty::BaseColorTexture);
constexpr std::array shape_names{L"Box", L"Column", L"Mesh", L"Point light", L"Spotlight", L"Group"};

const scene::LocalLight *light_properties(const scene::SceneObject &object) {
    if (object.components.light) return &object.components.light->properties;
    return scene::is_local_light(object.shape) ? &object.light : nullptr;
}

std::optional<scene::LightKind> light_kind(const scene::SceneObject &object) {
    if (object.components.light) return object.components.light->kind;
    if (object.shape == scene::Shape::PointLight) return scene::LightKind::Point;
    if (object.shape == scene::Shape::SpotLight) return scene::LightKind::Spot;
    return std::nullopt;
}

const wchar_t *entity_kind_name(const scene::SceneObject &object) {
    if (object.components.mesh_renderer) return L"Static mesh";
    if (const auto kind = light_kind(object)) {
        if (*kind == scene::LightKind::Directional) return L"Directional light";
        return *kind == scene::LightKind::Spot ? L"Spotlight" : L"Point light";
    }
    if (object.components.camera) return L"Camera";
    if (object.components.environment) return L"Environment";
    return shape_names[static_cast<unsigned>(object.shape)];
}
constexpr std::array category_names{L"Lighting", L"Indirect lighting", L"Display", L"Geometry", L"Reference", L"Camera"};
constexpr std::array field_names{
    L"Name", L"X", L"Y", L"Z", L"Width", L"Height", L"Depth", L"Roughness", L"Metallic",
    L"Red", L"Green", L"Blue", L"Intensity", L"Range",
    L"Direction X", L"Direction Y", L"Direction Z", L"Inner angle", L"Outer angle"
};
constexpr std::array stage_names{
    L"Culling", L"Shadow map", L"Surface", L"Visibility", L"Ambient occlusion", L"Diffuse probes",
    L"Lighting", L"Reflections", L"Materials", L"Path tracing", L"Reconstruction", L"Preview"
};

std::wstring color_code(DirectX::XMFLOAT3 color) {
    const auto convert = [](float linear) {
        linear = std::clamp(linear, 0.0f, 1.0f);
        const auto display = linear > .0031308f ? (1.055f * std::pow(linear, 1.0f / 2.4f) - .055f) : (linear * 12.92f);
        return static_cast<unsigned>(std::lround(display * 255));
    };
    return std::format(L"#{:02X}{:02X}{:02X}", convert(color.x), convert(color.y), convert(color.z));
}

Color display_swatch(const std::wstring &hex) {
    return ui::rgb(static_cast<unsigned>(std::wcstoul(hex.c_str() + 1, nullptr, 16)));
}

std::wstring level_label(core::LogLevel level) {
    constexpr std::array labels{L"Debug", L"Info", L"Warning", L"Error", L"Off"};
    return labels[static_cast<unsigned>(level)];
}

std::wstring log_line(const core::LogRecord &record) {
    const auto minutes = std::chrono::floor<std::chrono::seconds>(record.time);
    auto contents = wide(record.message);
    std::ranges::replace_if(contents, [](wchar_t c) { return c == L'\r' || c == L'\n' || c == L'\t'; }, L' ');
    return std::format(L"{:%T}   {:7}   {:12}   {}", minutes, level_label(record.level), wide(record.subsystem), contents);
}
} // namespace

void Workspace::State::refresh_outliner() {
    visible_objects.clear();
    for (std::size_t i = 0; i < outliner.size(); ++i) {
        const auto &row = outliner[i];
        if (outliner_filter == OutlinerFilter::Visible && row.hidden) continue;
        if (outliner_filter == OutlinerFilter::Hidden && !row.hidden) continue;
        if (matches(row.name, outliner_search)) visible_objects.push_back(i);
    }
    request();
}

void Workspace::set_scene(const scene::SceneDocument &document, std::span<const std::uint8_t> hidden, bool sun_hidden) {
    auto &s = *state_;
    s.outliner.clear();
    s.scene_textures.clear();
    s.reveal_texture.reset();
    s.asset_references.clear();
    s.active_camera_entity = document.active_camera;
    s.active_environment_entity = document.active_environment;
    s.active_sun_entity = document.active_sun;
    for (const auto &object : document.objects) {
        for (const auto id : scene::entity_asset_references(object)) s.asset_references.emplace_back(id, object.id);
    }
    s.outliner.reserve(document.objects.size() + 1);
    if (!document.active_sun) s.outliner.push_back({0, light_selection, 0, L"Directional light", std::nullopt, {}, sun_hidden});
    for (const auto &entry : scene_outliner(document)) {
        const auto &object = document.objects[entry.object];
        auto title = object.name.empty() ? std::wstring(entity_kind_name(object)) + L" " + std::to_wstring(entry.object + 1) : wide(object.name);
        if (scene::has_geometry(object.shape) && !object.components.mesh_renderer) {
            for (unsigned i = first_texture_property; i < scene::material_property_count; ++i) {
                const auto property = static_cast<MaterialProperty>(i);
                if (!scene::material_texture(object, property).image) continue;
                const auto &source = scene::material_texture_source(object, property);
                s.scene_textures.push_back({object.id, static_cast<int>(entry.object), i,
                    source.empty() ? L"Embedded image" : source.filename().wstring(),
                    std::format(L"{} \u00b7 {}", title, scene::material_properties[i].label)});
            }
        }
        auto icon_shape = std::optional(object.shape);
        if (!scene::has_geometry(object.shape)) {
            if (const auto kind = light_kind(object)) {
                if (*kind == scene::LightKind::Directional) icon_shape.reset();
                else icon_shape = *kind == scene::LightKind::Spot ? scene::Shape::SpotLight : scene::Shape::PointLight;
            }
        }
        s.outliner.push_back({object.id, static_cast<int>(entry.object), entry.depth, std::move(title), icon_shape, object.material.base_color,
                              entry.object < hidden.size() && hidden[entry.object] != 0});
    }
    s.refresh_outliner();
}

void Workspace::State::build_outliner(Item &root, Box b) {
    auto &dock = region(root, "dock.outliner", Role::Panel, b, L"Outliner");
    auto &heading = label(dock, "outliner.title", {10, 5, b.width - 51, 29}, L"Outliner", text, true);
    heading.on_paint = [](const Item &self, DrawList &out) {
        const auto b = self.bounds;
        draw_icon(out, {b.x, b.y, 18, b.height}, Icon::Hierarchy, muted);
        caption(out, {b.x + 26, b.y, b.width - 26, b.height}, self.label, text, true);
    };
    auto &more = button(dock, "outliner.more", {b.width - 36, 6, 26, 26}, L"Outliner actions", [this, b] {
        open_menu("menu.outliner.actions", {b.right() - 36, b.y + 6, 26, 26}, {
            {"outliner.action.add", L"Add object", [this] { send({Action::AddMenu}); }},
            {"outliner.action.show_all", L"Show all objects", [this] { send({Action::ShowAllObjects}); }},
        });
    });
    style_button(more, Icon::More, false, true, true);
    tooltips[more.id] = more.label;
    auto search_icon = node("", Role::None, {9, 39, 18, 26});
    search_icon.on_paint = [](const Item &self, DrawList &out) { draw_icon(out, self.bounds, Icon::Search, muted, 14); };
    dock.add(std::move(search_icon));
    edit_field(dock, "outliner.search", {29, 39, b.width - 66, 26}, L"Find objects", outliner_search,
               [this](std::wstring value) {
                   outliner_search = std::move(value);
                   outliner_y = 0;
                   expand_objects = true;
                   refresh_outliner();
               }, true, true);
    auto &filter = button(dock, "outliner.filter", {b.width - 35, 39, 26, 26}, L"Filter by viewport visibility", [this, b] {
        std::vector<MenuItem> items;
        constexpr std::array names{L"All objects", L"Visible objects", L"Hidden objects"};
        for (unsigned i = 0; i < names.size(); ++i) {
            const auto choice = static_cast<OutlinerFilter>(i);
            items.push_back({key("outliner.filter", i), names[i], [this, choice] {
                outliner_filter = choice;
                outliner_y = 0;
                expand_objects = true;
                refresh_outliner();
            }});
        }
        open_menu("menu.outliner.filter", {b.right() - 35, b.y + 39, 26, 26}, std::move(items));
    });
    style_button(filter, Icon::Filter, outliner_filter != OutlinerFilter::All, true);
    tooltips[filter.id] = filter.label;

    auto &scene_root = button(dock, "outliner.root", {8, 72, b.width - 16, 27}, L"Scene", [this] {
        expand_objects = !expand_objects;
        outliner_y = 0;
        request();
    }, true, false, Role::Toggle, expand_objects ? L"Expanded" : L"Collapsed");
    scene_root.actions.push_back(ui::Action::Expand);
    scene_root.actions.push_back(ui::Action::Collapse);
    const auto activate_root = scene_root.on_action;
    scene_root.on_action = [this, activate_root](Item &self, ui::Action action, std::wstring_view value) {
        if (action != ui::Action::Expand && action != ui::Action::Collapse) return activate_root(self, action, value);
        expand_objects = action == ui::Action::Expand;
        outliner_y = 0;
        request();
        return true;
    };
    scene_root.on_paint = [open = expand_objects](const Item &self, DrawList &out) {
        const auto b = self.bounds;
        if (self.hovered || self.focused) surface(out, b, field, self.focused);
        draw_icon(out, {b.x, b.y, 22, b.height}, open ? Icon::ChevronDown : Icon::ChevronRight, muted, 12);
        caption(out, {b.x + 24, b.y, 51, b.height}, self.label);
    };
    const auto shown = visible_objects.size();
    auto count = shown == outliner.size() ? std::format(L"{} objects", shown)
                                         : std::format(L"{} of {} objects", shown, outliner.size());
    label(dock, "outliner.count", {74, 72, b.width - 86, 27}, std::move(count), muted);
    constexpr float row_height = 28;
    const Box view{6, 102, b.width - 17, std::max(0.0f, b.height - 145)};
    const auto count_rows = expand_objects ? shown : 0;
    const float content = static_cast<float>(count_rows) * row_height;
    auto &list = scroll(dock, "outliner.entities", view, L"Scene hierarchy", outliner_y, content);
    list.role = Role::Tree;
    if (expand_objects && shown == 0) label(list, "outliner.empty", {18, 0, view.width - 26, row_height}, L"No matching objects", muted);
    const auto range = visible_items(count_rows, row_height, outliner_y, view.height);
    constexpr std::array icons{Icon::Box, Icon::Box, Icon::Mesh, Icon::Light, Icon::Spot, Icon::Group};
    for (std::size_t i = range.begin; i < range.end; ++i) {
        const auto &row = outliner[visible_objects[i]];
        const float y = static_cast<float>(i) * row_height - outliner_y;
        const auto inset = 15.0f + std::clamp(std::min(row.depth, 9U) * 12.0f, 0.0f, std::max(0.0f, view.width - 115));
        const auto select = [this, index = row.object, id = row.entity](Action action) {
            send({action, index, {}, 0, id}, true);
        };
        auto &widget = button(list, key("outliner.entity", row.entity), {inset, y, view.width - inset, row_height - 2},
                              row.name, [select] { select(Action::SelectObject); }, true, selection == row.object,
                              Role::TreeItem, row.hidden ? L"Hidden" : L"Visible");
        auto handler = widget.on_input;
        widget.on_input = [this, select, row, handler = std::move(handler)](Item &self, const InputEvent &event) {
            if (event.type == InputType::PointerDown && event.button == PointerButton::Right) {
                std::vector<MenuItem> items;
                if (row.object >= 0) items.push_back({"outliner.context.frame", L"Frame selection", [select] {
                    select(Action::SelectObject);
                    select(Action::FrameSelection);
                }});
                items.push_back({"outliner.context.visibility", row.hidden ? L"Show in viewport" : L"Hide in viewport",
                                 [select] { select(Action::ToggleObjectVisibility); }});
                items.push_back({"outliner.context.all", L"Show all objects", [this] { send({Action::ShowAllObjects}); }});
                if (row.object >= 0) {
                    items.push_back({"outliner.context.parent", L"Set parent\u2026", [select] {
                        select(Action::SelectObject);
                        select(Action::ChooseParent);
                    }});
                    items.push_back({"outliner.context.delete", L"Delete object", [select] {
                        select(Action::SelectObject);
                        select(Action::DeleteObject);
                    }});
                }
                open_menu("menu.outliner", {event.position.x, event.position.y, 0, 0}, std::move(items));
                return InputReply::Handled;
            }
            if (event.type == InputType::PointerDown && event.button == PointerButton::Left && event.clicks > 1) {
                select(Action::FrameSelection);
                return InputReply::Handled;
            }
            return handler(self, event);
        };
        const auto glyph = row.shape ? icons[static_cast<unsigned>(*row.shape)] : Icon::Sun;
        widget.on_paint = [current = selection == row.object, glyph](const Item &self, DrawList &out) {
            const auto b = self.bounds;
            if (current || self.hovered || self.focused) surface(out, b, current ? selected : field, current || self.focused);
            draw_icon(out, {b.x + 4, b.y, 22, b.height}, glyph, muted, 15);
            caption(out, {b.x + 32, b.y, b.width - 64, b.height}, self.label, self.value == L"Hidden" ? muted : text);
        };
        auto &visibility = button(list, key("outliner.visibility", row.entity), {view.width - 29, y, 26, row_height - 2},
                                  row.hidden ? L"Show " + row.name : L"Hide " + row.name,
                                  [select] { select(Action::ToggleObjectVisibility); }, true, false, Role::Toggle,
                                  row.hidden ? L"Off" : L"On");
        style_button(visibility, row.hidden ? Icon::EyeOff : Icon::Eye, false, true, true);
        tooltips[visibility.id] = visibility.label;
    }
    scrollbar(dock, "outliner.scroll", {b.width - 11, view.y, 10, view.height}, outliner_y, content);
    command(dock, {9, b.height - 34, 68, 25}, L"Add", Action::AddMenu);
    command(dock, {83, b.height - 34, 61, 25}, L"Parent", Action::ChooseParent, selection >= 0);
    command(dock, {b.width - 60, b.height - 34, 51, 25}, L"Delete", Action::DeleteObject, selection >= 0);
}

void Workspace::set_inspector(const scene::SceneDocument &document, int selection) {
    auto &s = *state_;
    const bool valid = selection >= 0 && static_cast<std::size_t>(selection) < document.objects.size();
    const auto *object = valid ? &document.objects[selection] : nullptr;
    if (s.selection != selection || (object && (!s.object || object->id != s.object->id))) {
        s.commit_edit(true);
        s.tree.focus({});
        s.tree.cancel();
        s.details_y = 0;
        if (s.page == Panel::AssetInspector) s.page = Panel::Inspector;
    }
    s.selection = selection;
    s.object = object ? std::optional(*object) : std::nullopt;
    s.fields.fill({});
    const auto put = [&s](Field field, std::wstring value) { s.fields[static_cast<unsigned>(field)] = std::move(value); };
    const auto distance = [&s](float value) { return scene::format_distance_meters(value, s.meters); };
    const auto n = State::number;
    if (object) put(Field::Name, wide(object->name));
    const auto position = object ? object->position : document.direction_to_light;
    put(Field::X, object ? distance(position.x) : n(position.x));
    put(Field::Y, object ? distance(position.y) : n(position.y));
    put(Field::Z, object ? distance(position.z) : n(position.z));
    if (object) {
        const bool mesh = object->shape == scene::Shape::Mesh;
        put(Field::Width, mesh ? n(object->size.x) : distance(object->size.x));
        put(Field::Height, mesh ? n(object->size.y) : distance(object->size.y));
        put(Field::Depth, mesh ? n(object->size.z) : distance(object->size.z));
    }
    const auto *light = object ? light_properties(*object) : nullptr;
    const auto color = light ? light->color : document.directional_color;
    put(Field::LightRed, n(color.x));
    put(Field::LightGreen, n(color.y));
    put(Field::LightBlue, n(color.z));
    put(Field::LightIntensity, n(light ? light->intensity : document.directional_intensity));
    if (light) {
        put(Field::LightRange, distance(light->range));
        put(Field::LightDirectionX, n(light->direction.x));
        put(Field::LightDirectionY, n(light->direction.y));
        put(Field::LightDirectionZ, n(light->direction.z));
        put(Field::SpotInner, n(light->inner_degrees));
        put(Field::SpotOuter, n(light->outer_degrees));
    }
    s.request();
}

void Workspace::update_drag(DirectX::XMFLOAT3 position, bool dirty) {
    auto &s = *state_;
    s.fields[static_cast<unsigned>(Field::X)] = scene::format_distance_meters(position.x, s.meters);
    s.fields[static_cast<unsigned>(Field::Y)] = scene::format_distance_meters(position.y, s.meters);
    s.fields[static_cast<unsigned>(Field::Z)] = scene::format_distance_meters(position.z, s.meters);
    if (s.dirty != dirty) {
        s.dirty = dirty;
        s.update_title();
    }
    s.request();
}

void Workspace::State::build_details(Item &root, Box b) {
    auto &dock = region(root, "dock.details", Role::Panel, b, L"Details");
    auto &heading = label(dock, "details.title", {10, 5, b.width - 22, 29}, L"Details", text, true);
    heading.on_paint = [](const Item &self, DrawList &out) {
        const auto b = self.bounds;
        draw_icon(out, {b.x, b.y, 18, b.height}, Icon::List, muted);
        caption(out, {b.x + 26, b.y, b.width - 26, b.height}, self.label, text, true);
    };
    if (native_assets.find(active_asset)) {
        style_button(button(dock, "details.show_asset", {b.width - 93, 6, 81, 25}, L"Asset",
                            [this] { inspect_asset(active_asset); }), Icon::Box, false, false, true);
    }
    if (selection == no_selection) {
        label(dock, "details.empty", {12, 42, b.width - 24, 27}, L"Select an object to inspect it.", muted);
        return;
    }
    const auto entity = object ? object->id : 0;
    const bool mesh = object && object->shape == scene::Shape::Mesh;
    const auto kind = object ? light_kind(*object) : std::nullopt;
    const auto *light = object ? light_properties(*object) : nullptr;
    const bool legacy_sun = selection == light_selection;
    const bool directional = kind == scene::LightKind::Directional;
    const bool local_light = kind && !directional;
    const bool spot = kind == scene::LightKind::Spot;
    const bool geometry = object && scene::has_geometry(object->shape);
    const auto section_id = [this](MaterialProperty property) {
        const auto index = static_cast<unsigned>(property);
        if (scene::material_properties[index].kind == MaterialPropertyKind::Texture) return 5U;
        switch (property) {
            case MaterialProperty::BaseColor: case MaterialProperty::Roughness: case MaterialProperty::Metallic:
            case MaterialProperty::NormalScale: case MaterialProperty::OcclusionStrength:
            case MaterialProperty::Opacity: case MaterialProperty::AlphaCutoff: case MaterialProperty::DoubleSided:
            case MaterialProperty::Unlit: case MaterialProperty::Emission: return 3U;
            default: return 4U;
        }
    };
    constexpr float row = 28;
    constexpr float texture_row = 37;
    constexpr float disclosure = 33;
    constexpr float material_banner = 47;
    constexpr float identity = 32;
    const auto light_rows = 2 + int(local_light) + int(light != nullptr) + int(directional || spot) + 2 * int(spot);
    std::array<float, 6> body{row, row, row * light_rows};
    for (unsigned i = 0; i < scene::material_property_count; ++i) {
        const auto &property = scene::material_properties[i];
        body[section_id(static_cast<MaterialProperty>(i))] += property.kind == MaterialPropertyKind::Texture ? texture_row : row;
    }
    const auto section_height = [&](unsigned section) { return disclosure + (sections[section] ? body[section] : 0.0f); };
    const auto *mesh_record = object && object->components.mesh_renderer
        ? native_assets.find(object->components.mesh_renderer->mesh) : nullptr;
    const auto *asset_mesh = mesh_record ? mesh_record->get<assets::StaticMeshAsset>() : nullptr;
    const float slots_height = asset_mesh
        ? row * static_cast<float>(asset_mesh->slots.size() + 1 + scene::static_mesh_properties.size()) + 6 : 0;
    const float components_height = object ? entity_components_height(*object) : 0;
    float extent = identity + section_height(0) + components_height + slots_height;
    if (geometry) extent += section_height(1);
    if (geometry && !asset_mesh) extent += material_banner + section_height(3) + section_height(4) + section_height(5);
    if (legacy_sun || light) extent += section_height(2);
    const Box view{10, 42, b.width - 22, std::max(0.0f, b.height - (geometry ? 79 : 48))};
    if (geometry && reveal_texture && reveal_texture->first == entity) {
        const auto textures_y = identity + components_height + slots_height + section_height(0) + section_height(1) +
                                material_banner + section_height(3) + section_height(4);
        const auto property_y = textures_y + disclosure + (reveal_texture->second - first_texture_property) * texture_row;
        details_y = std::max(textures_y, property_y - view.height * .35f);
        reveal_texture.reset();
    }
    auto &list = scroll(dock, "details.properties", view, L"Properties", details_y, extent);
    const float w = view.width - 8;
    float y = -details_y;
    const auto tag = legacy_sun ? L"Directional light" : entity_kind_name(*object);
    const auto property_field = [&](Field id, Box b, std::wstring title = {}) {
        const auto index = static_cast<unsigned>(id);
        if (title.empty()) title = field_names[index];
        edit_field(list, key("details.field", index), b, std::move(title), fields[index],
                   [this, entity, index](std::wstring value) { send({Action::CommitField, static_cast<int>(index), std::move(value), 0, entity}, true); });
    };
    if (object) {
        const float tag_width = std::clamp(TextLine(tag, 24).width() + 14.0f, 48.0f, w * .50f);
        property_field(Field::Name, {1, y, w - tag_width - 7, 25});
        auto &type_label = label(list, "details.kind", {w - tag_width, y, tag_width, 25}, tag, muted);
        type_label.on_paint = [](const Item &self, DrawList &out) {
            const auto b = self.bounds;
            surface(out, b, header, true);
            caption(out, {b.x + 7, b.y, b.width - 13, b.height}, self.label, muted);
        };
    } else {
        label(list, "details.kind", {4, y, w - 6, 24}, tag, muted);
    }
    y += identity;
    if (object) {
        build_entity_components(list, {1, y, w - 2, components_height}, *object);
        y += components_height;
    }
    if (asset_mesh) {
        build_mesh_slots(list, {1, y, w - 2, slots_height}, *object);
        y += slots_height;
    }
    const auto section = [&](unsigned index, std::wstring title) {
        auto card = node("", Role::None, {0, y, w, section_height(index) - 4});
        card.on_paint = [](const Item &self, DrawList &out) { surface(out, self.bounds, header, true); };
        list.add(std::move(card));
        auto &widget = button(list, key("details.disclosure", index), {2, y + 2, w - 4, 25}, std::move(title),
                              [this, index] { sections[index] = !sections[index]; request(); }, true, false,
                              Role::Toggle, sections[index] ? L"Expanded" : L"Collapsed");
        widget.on_paint = [open = sections[index]](const Item &self, DrawList &out) {
            const auto b = self.bounds;
            surface(out, b, self.hovered || self.focused ? selected : field, self.focused);
            draw_icon(out, {b.x + 2, b.y, 22, b.height}, open ? Icon::ChevronDown : Icon::ChevronRight, text, 12);
            caption(out, {b.x + 25, b.y, b.width - 31, b.height}, self.label, text, true);
        };
        widget.actions.push_back(ui::Action::Expand);
        widget.actions.push_back(ui::Action::Collapse);
        const auto normal = widget.on_action;
        widget.on_action = [this, index, normal](Item &self, ui::Action action, std::wstring_view value) {
            if (action == ui::Action::Expand || action == ui::Action::Collapse) {
                sections[index] = action == ui::Action::Expand;
                request();
                return true;
            }
            return normal(self, action, value);
        };
        y += disclosure;
        return sections[index];
    };
    const auto three_fields = [&](std::array<Field, 3> ids, std::wstring_view prefix, bool third = true) {
        const auto third_width = (w - 12) / 3;
        const std::array axes{L"X", L"Y", L"Z"};
        for (unsigned i = 0; i < (third ? 3U : 2U); ++i) {
            property_field(ids[i], {3 + i * third_width, y, third_width - 4, 24}, std::wstring(prefix) + L" " + axes[i]);
        }
        y += row;
    };
    if (section(0, legacy_sun ? L"Direction" : object && object->parent != 0 ? L"Local position" : L"Transform")) {
        three_fields({Field::X, Field::Y, Field::Z}, legacy_sun ? L"Direction" : L"Position");
    }
    if (geometry && section(1, mesh ? L"Scale" : L"Dimensions")) {
        three_fields({Field::Width, Field::Height, Field::Depth}, mesh ? L"Scale" : L"Size", object->shape != scene::Shape::Column);
    }
    if ((legacy_sun || light) && section(2, L"Lighting")) {
        const auto light_row = [&](Field id, std::wstring title) {
            label(list, key("light.label", static_cast<unsigned>(id)), {3, y, w * .56f, 25}, title);
            property_field(id, {w * .57f, y, w * .42f, 25}, title);
            y += row;
        };
        three_fields({Field::LightRed, Field::LightGreen, Field::LightBlue}, L"Color");
        light_row(Field::LightIntensity, legacy_sun || directional ? L"Intensity (lx)" : L"Intensity (cd)");
        if (local_light) light_row(Field::LightRange, L"Range");
        if (light) {
            command(list, {0, y, w, 25}, light->shadows ? L"Cast shadows  On" : L"Cast shadows  Off", Action::ToggleLightShadows);
            y += row;
        }
        if (directional || spot) three_fields({Field::LightDirectionX, Field::LightDirectionY, Field::LightDirectionZ}, L"Direction");
        if (spot) {
            light_row(Field::SpotInner, L"Inner cone (\u00b0)");
            light_row(Field::SpotOuter, L"Outer cone (\u00b0)");
        }
    }
    if (geometry && !asset_mesh) {
        auto &material = label(list, "details.material.title", {1, y + 2, w - 2, 36}, L"Material", text, true);
        material.on_paint = [fill = display_swatch(color_code(object->material.base_color))](const Item &self, DrawList &out) {
            const auto b = self.bounds;
            surface(out, b, panel, true);
            surface(out, {b.x + 5, b.y + 5, 26, 26}, fill, true);
            caption(out, {b.x + 41, b.y, b.width - 47, b.height}, self.label, text, true);
        };
        y += material_banner;
        constexpr std::array section_names{L"Surface", L"Optics", L"Textures"};
        for (unsigned group = 3; group <= 5; ++group) {
            if (!section(group, section_names[group - 3])) continue;
            for (unsigned i = 0; i < scene::material_property_count; ++i) {
                const auto property = static_cast<MaterialProperty>(i);
                if (section_id(property) != group) continue;
                const auto &metadata = scene::material_properties[i];
                const auto available = scene::material_property_available(*object, property);
                const bool overridden = scene::material_overridden(*object, property);
                const auto color = !available ? muted : overridden ? accent : text;
                auto title = std::wstring(metadata.label);
                if (metadata.unit == MaterialPropertyUnit::Luminance) title += L" (cd/m\u00b2)";
                const auto commit = [this, i, entity](unsigned channel, std::wstring value = {}) {
                    send({Action::CommitMaterialProperty, static_cast<int>(channel), std::move(value), i, entity}, true);
                };
                const auto prefix = std::format("material.{}", metadata.name);
                if (metadata.kind == MaterialPropertyKind::Texture) {
                    const auto source = scene::material_texture_source(*object, property);
                    const auto &binding = scene::material_texture(*object, property);
                    const bool set = binding.image != nullptr;
                    auto preview = node(prefix + ".preview", Role::Image, {3, y + 2, 30, 30}, title);
                    preview.value = set ? source.empty() ? L"Embedded image" : source.wstring() : L"No image";
                    preview.on_paint = [set, i](const Item &self, DrawList &out) {
                        surface(out, self.bounds, field, true);
                        if (set) out.image({self.bounds.x + 1, self.bounds.y + 1, 28, 28}, Workspace::material_thumbnail_texture(i));
                    };
                    list.add(std::move(preview));
                    label(list, prefix + ".label", {39, y, w - 131, 17}, title, color);
                    label(list, prefix + ".source", {39, y + 16, w - 131, 17},
                          set ? source.empty() ? L"Embedded image" : source.filename().wstring() : L"No image", muted);
                    auto &choose = button(list, prefix + ".choose", {w - 89, y + 4, 26, 25}, L"Choose " + title,
                           [commit] { commit(static_cast<unsigned>(MaterialWidgetCommand::ChooseTexture)); }, available);
                    style_button(choose, Icon::FolderOpen, false, true, true);
                    tooltips[choose.id] = choose.label;
                    if (set) tooltips[prefix + ".choose"] = std::format(L"{} (UV {})",
                        source.empty() ? L"Embedded image" : source.wstring(), binding.texcoord);
                    auto &clear = button(list, prefix + ".clear", {w - 59, y + 4, 26, 25}, L"Clear " + title,
                           [commit] { commit(static_cast<unsigned>(MaterialWidgetCommand::ClearTexture)); }, available && set);
                    style_button(clear, Icon::Close, false, true, true);
                    tooltips[clear.id] = clear.label;
                    auto &reset = button(list, prefix + ".reset", {w - 29, y + 4, 26, 25}, L"Reset " + title,
                           [commit] { commit(static_cast<unsigned>(MaterialWidgetCommand::ResetTexture)); }, available && overridden);
                    style_button(reset, Icon::Reset, false, true, true);
                    tooltips[reset.id] = reset.label;
                    y += texture_row;
                    continue;
                }
                const auto value = scene::material_property_value(*object, property);
                if (const auto *rgb = std::get_if<DirectX::XMFLOAT3>(&value)) {
                    const auto hex = color_code(*rgb);
                    label(list, prefix + ".label", {4, y, w - 114, 25}, title, color);
                    auto &swatch = button(list, prefix + ".color", {w - 104, y, 101, 25}, title,
                           [commit] { commit(static_cast<unsigned>(MaterialWidgetCommand::PickColor)); }, available, false, Role::Button, hex);
                    tooltips[swatch.id] = L"Edit " + title;
                    swatch.on_paint = [fill = display_swatch(hex)](const Item &self, DrawList &out) {
                        auto b = self.bounds;
                        surface(out, b, self.hovered ? selected : field, self.focused);
                        surface(out, {b.x + 4, b.y + 4, 24, b.height - 8}, fill, true);
                        caption(out, {b.x + 34, b.y, b.width - 39, b.height}, self.value, self.enabled ? text : muted);
                    };
                } else if (const auto *toggle = std::get_if<bool>(&value)) {
                    button(list, prefix, {2, y, w - 4, 25}, title,
                        [commit, next = !*toggle] { commit(0, next ? L"true" : L"false"); },
                        available, false, Role::Toggle, *toggle ? L"On" : L"Off");
                } else if (const auto *number_value = std::get_if<float>(&value)) {
                    const bool scrubbable = metadata.range == MaterialPropertyRange::UnitInterval && w >= 220;
                    label(list, prefix + ".label", {4, y, scrubbable ? w * .48f : w - 106, 25}, title, color);
                    if (scrubbable) {
                        slider(list, prefix, {w * .49f, y, w * .51f - 56, 25}, title, *number_value,
                               [commit](float n) { commit(0, number(n)); }, available);
                    }
                    edit_field(list, prefix + ".value", {w - (scrubbable ? 54 : 100), y, scrubbable ? 52.0f : 98.0f, 25}, title,
                               metadata.unit == MaterialPropertyUnit::Meters ? scene::format_distance_meters(*number_value, meters) : number(*number_value),
                               [commit](std::wstring value) { commit(0, std::move(value)); }, available);
                }
                y += row;
            }
        }
        command(dock, {10, b.height - 30, b.width - 20, 24}, L"Reset material overrides\u2026", Action::ResetMaterial,
                object->material_overrides.any());
    }
    scrollbar(dock, "details.scroll", {b.width - 12, view.y, 10, view.height}, details_y, std::max(extent, y + details_y));
}


void Workspace::set_assets_busy(bool busy) {
    state_->assets_busy = busy;
    state_->request();
}

void Workspace::State::build_content(Item &root, Box b) {
    if (content_scope == ContentScope::Native) {
        build_native_assets(root, b);
        return;
    }
    auto &dock = region(root, "dock.content", Role::Panel, b, L"Content");
    const bool bottom = layout.content_dock == DockSide::Bottom;
    const bool grid = asset_grid.value_or(bottom);
    const float toolbar_y = bottom ? 8.0f : 36.0f;
    const bool sidebar = b.width >= 560 && b.height >= toolbar_y + 108;
    const bool materials = content_scope == ContentScope::Materials;
    const float library_width = sidebar ? 162.f : 0.f;
    const float toolbar_x = library_width + 10;
    const float search_y = toolbar_y + (sidebar ? 0.0f : 31.0f);
    constexpr std::array scope_names{L"Scene materials", L"Scene textures", L"Project assets"};
    constexpr std::array scope_icons{Icon::Material, Icon::Image, Icon::FolderOpen};
    constexpr std::array scope_ids{"content.scope.2", "content.scope.3", "content.scope.4"};
    const auto scope_index = static_cast<unsigned>(content_scope);
    const auto change_scope = [this](unsigned index) {
        const auto next = static_cast<ContentScope>(index);
        if (next == ContentScope::Native) asset_search.clear();
        content_scope = next;
        assets_y = 0;
        request();
    };
    const auto search = [this](std::wstring value) { asset_search = std::move(value); assets_y = 0; request(); };
    if (!bottom) label(dock, "content.title", {10, 3, b.width - 20, 28}, L"Content", text, true);

    if (sidebar) {
        auto &sources = region(dock, "content.library", Role::Group,
                               {7, toolbar_y, library_width - 6, std::max(0.f, b.height - toolbar_y - 7)}, L"Library", header);
        auto &title = label(sources, "content.library.title", {5, 1, library_width - 15, 25}, L"Library", text, true);
        title.on_paint = [](const Item &self, DrawList &out) {
            const auto b = self.bounds;
            draw_icon(out, {b.x, b.y, 22, b.height}, Icon::Folder, muted);
            caption(out, {b.x + 26, b.y, b.width - 29, b.height}, self.label);
        };
        for (unsigned i = 0; i < scope_names.size(); ++i) {
            auto &scope_tab = button(sources, scope_ids[i], {12, 27.f + 24 * i, library_width - 24, 23}, scope_names[i],
                                    [change_scope, i] { change_scope(i); }, true, scope_index == i, Role::Tab);
            style_button(scope_tab, scope_icons[i], scope_index == i, false, true);
        }
    } else {
        auto &scope = button(dock, "content.scope", {toolbar_x, toolbar_y, b.width - toolbar_x - 10, 25}, scope_names[scope_index],
            [this, b, toolbar_y, change_scope, scope_names, scope_ids] {
                std::vector<MenuItem> items;
                for (unsigned i = 0; i < scope_names.size(); ++i) {
                    items.push_back({scope_ids[i], scope_names[i], [change_scope, i] { change_scope(i); }});
                }
                open_menu("menu.content.scope", {b.x + 10, b.y + toolbar_y, b.width - 20, 25}, std::move(items));
            });
        style_button(scope, Icon::Folder, false, false, false, true);
    }

    const float views_x = b.width - 67;
    edit_field(dock, "content.search", {toolbar_x, search_y, std::max(0.0f, views_x - toolbar_x - 5), 25},
               L"Find scene content", asset_search, search, true, true);
    const auto view_button = [&](bool as_grid, float x, Icon glyph) {
        auto &view = button(dock, as_grid ? "content.grid" : "content.list", {x, search_y, 26, 25},
                            as_grid ? L"Grid view" : L"List view", [this, as_grid] {
                                asset_grid = as_grid;
                                assets_y = 0;
                                request();
                            }, true, grid == as_grid, Role::Tab);
        style_button(view, glyph, grid == as_grid, true, true);
        tooltips[view.id] = view.label;
    };
    view_button(true, views_x, Icon::Grid);
    view_button(false, views_x + 29, Icon::List);
    std::vector<std::size_t> matching;
    if (materials) {
        for (std::size_t i = 0; i < outliner.size(); ++i) {
            const auto &entry = outliner[i];
            if (entry.shape && scene::has_geometry(*entry.shape) && matches(entry.name, asset_search)) matching.push_back(i);
        }
    } else {
        for (std::size_t i = 0; i < scene_textures.size(); ++i) {
            const auto &entry = scene_textures[i];
            if (matches(entry.name, asset_search) || matches(entry.details, asset_search)) matching.push_back(i);
        }
    }

    const float list_y = search_y + 32;
    const Box bounds{toolbar_x, list_y, b.width - toolbar_x - 12, std::max(0.0f, b.height - list_y - 8.0f)};
    const auto columns = grid ? std::max(1U, static_cast<unsigned>(std::max(0.f, bounds.width) / 128)) : 1U;
    const float row_height = grid ? 102.f : 31.f;
    const auto rows = (matching.size() + columns - 1) / columns;
    const float content = rows * row_height;
    auto &list = scroll(dock, "content.assets", bounds, scope_names[scope_index], assets_y, content);
    list.role = grid ? Role::Grid : Role::Tree;
    if (matching.empty()) {
        label(list, "content.empty", {5, 5, bounds.width - 12, 32}, L"No matching items", muted);
    }
    const auto range = visible_items(rows, row_height, assets_y, bounds.height);
    const auto cell = bounds.width / columns;
    for (std::size_t i = range.begin * columns; i < std::min(matching.size(), range.end * columns); ++i) {
        const auto entry_index = matching[i];
        const Box tile{(i % columns) * cell, (i / columns) * row_height - assets_y, cell - 5, row_height - 5};
        std::optional<Color> swatch;
        std::optional<ui::TextureId> thumbnail;
        bool current = false;
        Item *widget = nullptr;
        const auto role = grid ? Role::GridItem : Role::TreeItem;
        if (materials) {
            const auto &entry = outliner[entry_index];
            current = selection == entry.object;
            const auto hex = color_code(entry.base_color);
            swatch = display_swatch(hex);
            widget = &button(list, key("content.material", entry.entity), tile, entry.name, [this, entity = entry.entity, object = entry.object] {
                send({Action::Inspector});
                send({Action::SelectObject, object, {}, 0, entity}, true);
            }, true, current, role, hex);
            tooltips[widget->id] = L"Inspect " + entry.name;
        } else {
            const auto &entry = scene_textures[entry_index];
            if (selection == entry.object) thumbnail = Workspace::material_thumbnail_texture(entry.property);
            widget = &button(list, std::format("content.texture.{}.{}", entry.entity, entry.property), tile, entry.name,
                [this, entity = entry.entity, object_index = entry.object, property = entry.property] {
                    sections[5] = true;
                    reveal_texture = {entity, property};
                    send({Action::Inspector});
                    send({Action::SelectObject, object_index, {}, 0, entity}, true);
                    request();
                }, true, false, role, entry.details);
            tooltips[widget->id] = entry.details;
        }
        widget->on_paint = [grid, current, swatch, thumbnail, glyph = scope_icons[scope_index]](const Item &self, DrawList &out) {
            const auto bounds = self.bounds;
            if (grid || current || self.hovered || self.focused) {
                out.rectangle(bounds, current ? accent : border, 6);
                surface(out, {bounds.x + 1, bounds.y + 1, bounds.width - 2, bounds.height - 2},
                        self.hovered ? selected : header, self.focused);
            }
            const auto label_color = current ? accent : text;
            if (grid) {
                const auto edge = std::min(bounds.width - 14, bounds.height - 32);
                const Box preview{bounds.x + (bounds.width - edge) / 2, bounds.y + 6, edge, edge};
                draw_icon(out, preview, glyph, muted, 22);
                if (swatch) {
                    const float chip = std::min(edge, 51.0f);
                    surface(out, {preview.x + (edge - chip) / 2, preview.y + (edge - chip) / 2, chip, chip}, *swatch, true);
                }
                if (thumbnail) out.image(preview, *thumbnail);
                const float label_width = std::min(bounds.width - 14, TextLine(self.label, 23).width());
                caption(out, {bounds.x + (bounds.width - label_width) / 2, bounds.bottom() - 25, label_width + 1, 23}, self.label, label_color);
            } else {
                const Box symbol{bounds.x + 7, bounds.y + 4, 19, 18};
                if (swatch) surface(out, symbol, *swatch, true);
                else if (thumbnail) out.image(symbol, *thumbnail);
                else draw_icon(out, symbol, glyph, muted, 15);
                caption(out, {bounds.x + 34, bounds.y, bounds.width - 41, bounds.height}, self.label, label_color);
            }
        };
    }
    scrollbar(dock, "content.scroll", {b.width - 12, bounds.y, 10, bounds.height}, assets_y, content);
}

void Workspace::State::refresh_log() {
    const auto new_history = core::read_log_history(log_sequence);
    if (new_history) {
        logs = std::move(new_history->records);
        std::erase_if(logs, [this](const core::LogRecord &record) { return record.sequence <= log_clear_through; });
        log_sequence = new_history->sequence;
    } else {
        return;
    }
    visible_logs.clear();
    for (std::size_t i = 0; i < logs.size(); ++i) {
        const auto &r = logs[i];
        if ((severity == All || static_cast<unsigned>(severity) == static_cast<unsigned>(r.level) + 1) &&
            (log_subsystem.empty() || wide(r.subsystem) == log_subsystem) &&
            (matches(wide(r.message), log_search) || matches(wide(r.subsystem), log_search))) {
            visible_logs.push_back(i);
        }
    }
    if (pin_log) log_y = static_cast<float>(visible_logs.size()) * 23;
    if (std::ranges::none_of(visible_logs, [this](auto i) { return logs[i].sequence == log_selected; })) log_selected = 0;
    request();
}

void Workspace::State::copy_log() {
    const auto record = std::ranges::find(logs, log_selected, &core::LogRecord::sequence);
    if (record == logs.end()) return;
    const auto time = std::chrono::floor<std::chrono::milliseconds>(record->time);
    write_clipboard(std::format(L"{:%T}Z [{}] [{}] {}", time, level_label(record->level), wide(record->subsystem), wide(record->message)));
}

void Workspace::State::build_log(Item &root, Box b) {
    auto &dock = region(root, "dock.log", Role::Panel, b, L"Output Log");
    const auto update = [this] {
        log_sequence = 0;
        refresh_log();
        request();
    };
    button(dock, "log.severity", {8, 7, 103, 25}, severity == All ? L"All severity" : level_label(static_cast<core::LogLevel>(severity - 1)),
           [this, b, update] {
               std::vector<MenuItem> items;
               for (unsigned i = 0; i <= static_cast<unsigned>(Error); ++i) {
                   items.push_back({key("log.severity", i), i == 0 ? L"All severity" : level_label(static_cast<core::LogLevel>(i - 1)),
                       [this, update, i] { severity = static_cast<LogLevel>(i); update(); }});
               }
               open_menu("menu.log.severity", {b.x + 8, b.y + 7, 103, 25}, std::move(items));
           });
    button(dock, "log.subsystem", {116, 7, 119, 25}, log_subsystem.empty() ? L"All subsystems" : log_subsystem,
           [this, b, update] {
               std::vector<std::wstring> values;
               for (const auto &r : logs) values.push_back(wide(r.subsystem));
               std::ranges::sort(values);
               values.erase(std::unique(values.begin(), values.end()), values.end());
               std::vector<MenuItem> items{{"log.subsystem.all", L"All subsystems", [this, update] { log_subsystem.clear(); update(); }}};
               for (std::size_t i = 0; i < values.size(); ++i) {
                   items.push_back({key("log.subsystem", i), values[i], [this, id = values[i], update] { log_subsystem = id; update(); }});
               }
               open_menu("menu.log.subsystem", {b.x + 116, b.y + 7, 119, 25}, std::move(items));
           });
    edit_field(dock, "log.search", {242, 7, b.width - 440, 25}, L"Find in log", log_search,
               [this, update](std::wstring value) { log_search = std::move(value); update(); }, true, true);
    button(dock, "log.follow", {b.width - 192, 7, 64, 25}, L"Follow", [this] {
        pin_log = !pin_log;
        if (pin_log) log_y = static_cast<float>(visible_logs.size()) * 23;
        request();
    }, true, pin_log, Role::Toggle);
    button(dock, "log.copy", {b.width - 122, 7, 52, 25}, L"Copy", [this] { copy_log(); }, log_selected != 0);
    button(dock, "log.clear", {b.width - 65, 7, 54, 25}, L"Clear", [this] {
        log_clear_through = log_sequence;
        log_selected = 0;
        logs.clear();
        visible_logs.clear();
        request();
    }, !visible_logs.empty());
    label(dock, "log.columns", {13, 35, b.width - 26, 21}, L"Time (UTC)     Severity      Subsystem       Message", muted);
    const Box bounds{8, 56, b.width - 21, std::max(0.0f, b.height - 63)};
    constexpr float row = 23;
    const float content = static_cast<float>(visible_logs.size()) * row;
    auto &list = scroll(dock, "log.records", bounds, L"Engine log records", log_y, content);
    auto handler = list.on_input;
    list.on_input = [this, handler = std::move(handler)](Item &self, const InputEvent &event) {
        if (event.type == InputType::Wheel) pin_log = false;
        return handler(self, event);
    };
    if (visible_logs.empty()) label(list, "log.empty", {5, 1, bounds.width - 10, row}, L"No matching messages", muted);
    const auto range = visible_items(visible_logs.size(), row, log_y, bounds.height);
    for (std::size_t i = range.begin; i < range.end; ++i) {
        const auto &record = logs[visible_logs[i]];
        const auto color = record.level == core::LogLevel::Error ? rgb(0xe78284) :
                           record.level == core::LogLevel::Warning ? warning : record.level == core::LogLevel::Info ? live : muted;
        const auto sequence = record.sequence;
        auto &line = button(list, key("log.record", sequence), {4, i * row - log_y, bounds.width - 8, row}, log_line(record),
                            [this, sequence] { log_selected = sequence; request(); }, true, sequence == log_selected, Role::TreeItem);
        auto dispatch = line.on_input;
        line.on_input = [this, sequence, dispatch = std::move(dispatch)](Item &self, const InputEvent &event) {
            if (event.type == InputType::KeyDown && event.control && event.key == 'C') {
                log_selected = sequence;
                copy_log();
                request();
                return InputReply::Handled;
            }
            return dispatch(self, event);
        };
        line.on_paint = [color, active = sequence == log_selected](const Item &self, DrawList &out) {
            if (active || self.hovered) surface(out, self.bounds, selected, self.focused);
            caption(out, self.bounds, self.label, color);
        };
    }
    scrollbar(dock, "log.scroll", {b.width - 12, bounds.y, 10, bounds.height}, log_y, content);
}

void Workspace::State::build_diagnostics(Item &root, Box b) {
    auto &dock = region(root, "dock.diagnostics", Role::Panel, b, L"Render diagnostics");
    label(dock, "diagnostics.title", {12, 6, b.width - 24, 24}, L"GPU pass timings", text, true);
    label(dock, "diagnostics.provider", {12, 33, b.width - 24, 24}, L"Provider: " + provider, muted);
    std::vector<unsigned> measured;
    for (unsigned i = 0; i < timings.available.size(); ++i) if (timings.available[i]) measured.push_back(i);
    if (measured.empty()) {
        label(dock, "diagnostics.empty", {12, 61, b.width - 24, 25}, L"Waiting for a completed render frame", muted);
        return;
    }
    const auto rows = static_cast<unsigned>(std::max(1.0f, std::floor((b.height - 65) / 23)));
    const auto columns = static_cast<float>((measured.size() + rows - 1) / rows);
    const auto w = (b.width - 24) / columns;
    for (unsigned i = 0; i < measured.size(); ++i) {
        const auto stage = measured[i];
        const auto x = 12 + (i / rows) * w;
        const auto y = 60 + (i % rows) * 23.0f;
        const auto ms = timings.milliseconds[stage];
        label(dock, key("diagnostics.pass", stage), {x, y, w - 75, 23}, stage_names[stage]);
        label(dock, key("diagnostics.time", stage), {x + w - 73, y, 72, 23}, std::format(L"{:.2f} ms", ms), live);
        auto bar = node(key("diagnostics.bar", stage), Role::None, {x, y + 22, w - 8, 1});
        bar.on_paint = [this, stage](const Item &self, DrawList &out) {
            const auto maximum = std::max(0.001, *std::ranges::max_element(timings.milliseconds));
            auto fill = self.bounds;
            fill.width *= static_cast<float>(timings.milliseconds[stage] / maximum);
            surface(out, fill, accent);
        };
        dock.add(std::move(bar));
    }
}

void Workspace::State::build_settings(Item &root, Box b) {
    using enum RenderParameter;
    auto &dock = region(root, "dock.settings", Role::Panel, b, L"Level settings");
    command(dock, {10, 7, 103, 26}, L"\u2039 Details", Action::Inspector);
    label(dock, "scene.settings.title", {121, 7, b.width - 130, 26}, L"Level settings", text, true);
    button(dock, "scene.settings.category", {10, 42, b.width - 20, 27}, category_names[static_cast<unsigned>(category)], [this, b] {
        std::vector<MenuItem> items;
        for (unsigned i = 0; i < category_names.size(); ++i) {
            items.push_back({key("settings.category", i), category_names[i], [this, i] {
                category = static_cast<Category>(i);
                details_y = 0;
                request();
            }});
        }
        open_menu("menu.settings.category", {b.x + 10, b.y + 42, b.width - 20, 27}, std::move(items));
    });
    constexpr float row = 36;
    const Box bounds{10, 80, b.width - 22, std::max(0.0f, b.height - 118)};
    const auto rows = category == Category::Lighting ? 8 : category == Category::Indirect ? (indirect_probes ? 5 : 9) :
                      category == Category::Display ? 2 : category == Category::Camera ? 3 : category == Category::Reference ? 2 : 1;
    const auto extent = row * static_cast<float>(rows);
    auto &list = scroll(dock, "scene.settings.properties", bounds, L"Scene rendering properties", details_y, extent);
    const auto w = bounds.width - 8;
    float y = -details_y;
    const auto toggle = [&](Action action, std::wstring title, bool value, bool enabled = true) {
        button(list, key("settings.toggle", static_cast<unsigned>(action)), {0, y, w, 28}, std::move(title),
               [this, action] { send({action}, true); }, enabled, false, Role::Toggle, value ? L"On" : L"Off");
        y += row;
    };
    const auto param = [&](RenderParameter id, std::wstring title, float value, bool units = false, bool enabled = true) {
        const auto index = static_cast<unsigned>(id);
        label(list, key("setting.label", index), {4, y, w - 103, 28}, title);
        edit_field(list, key("settings.value", index), {w - 99, y, 98, 27}, std::move(title),
                   units ? scene::format_distance_meters(value, meters) : number(value),
                   [this, index](std::wstring value) { send({Action::CommitRenderParameter, static_cast<int>(index), std::move(value)}, true); },
                   enabled);
        y += row;
    };
    switch (category) {
        case Category::Lighting: {
            button(list, "settings.shadows", {0, y, w, 28}, renderer::techniques[static_cast<unsigned>(frame.technique)].label, [this, b, y, w] {
                std::vector<MenuItem> values;
                for (unsigned i = 0; i < renderer::techniques.size(); ++i) {
                    values.push_back({key("settings.technique", i), renderer::techniques[i].label,
                        [this, i] { send({Action::SetTechnique, static_cast<int>(i)}, true); }});
                }
                open_menu("menu.shadow.technique", {b.x + 10, b.y + 80 + y, w, 28}, std::move(values));
            });
            y += row;
            param(ShadowFilterScale, L"Filter scale", frame.shadow_filter_scale, false,
                  frame.technique == renderer::Technique::Filtered || frame.technique == renderer::Technique::Soft);
            const auto *environment_record = native_assets.find(environment.texture);
            const bool has_environment = !environment.source.empty() || static_cast<bool>(environment.texture);
            const auto environment_label = environment_record ? wide(environment_record->name) :
                environment.source.empty() ? L"HDR environment" : environment.source.filename().wstring();
            label(list, "settings.environment", {4, y, w - 8, 28}, environment_label, muted);
            y += row;
            command(list, {0, y, w - 79, 28}, L"Choose HDR\u2026", Action::ChooseEnvironment);
            command(list, {w - 74, y, 74, 28}, L"Clear HDR", Action::ClearEnvironment, has_environment);
            y += row;
            param(EnvironmentStrength, L"HDR scale (cd/m\u00b2)", environment.strength, false, has_environment);
            param(EnvironmentYaw, L"HDR yaw (\u00b0)", environment.yaw_degrees, false, has_environment);
            break;
        }
        case Category::Indirect: {
            button(list, "settings.indirect.effects", {0, y, w / 2 - 3, 27}, L"AO and reflections", [this] {
                indirect_probes = false; details_y = 0; request();
            }, true, !indirect_probes, Role::Tab);
            button(list, "settings.indirect.probes", {w / 2 + 3, y, w / 2 - 3, 27}, L"Diffuse probes", [this] {
                indirect_probes = true; details_y = 0; request();
            }, true, indirect_probes, Role::Tab);
            y += row;
            if (indirect_probes) {
                const auto enabled = frame.diffuse_probes || frame.output == renderer::Output::ProbeDiffuse;
                toggle(Action::ToggleDiffuseProbes, L"Diffuse probes", frame.diffuse_probes);
                param(ProbeSpacing, L"Probe spacing", frame.probe_spacing, true, enabled);
                param(ProbeRadius, L"Trace radius", frame.probe_radius, true, enabled);
                param(ProbeStrength, L"Strength", frame.probe_strength, false, enabled);
            } else {
                toggle(Action::ToggleOcclusion, L"Ambient occlusion", frame.ambient_occlusion);
                toggle(Action::ToggleRayOcclusion, L"Ray-traced AO", frame.ray_ambient_occlusion, frame.ambient_occlusion);
                param(AoRadius, L"AO radius", frame.ao_radius, true, frame.ambient_occlusion);
                param(AoIntensity, L"AO strength", frame.ao_intensity, false, frame.ambient_occlusion);
                toggle(Action::ToggleReflections, L"Screen-space reflections", frame.screen_reflections);
                toggle(Action::ToggleHybridReflections, L"Ray-traced fallback", frame.hybrid_reflections,
                       frame.screen_reflections || frame.output == renderer::Output::Reflections);
                param(ReflectionRange, L"Maximum distance", frame.reflection_range, true, frame.screen_reflections);
                param(ReflectionStrength, L"Reflection strength", frame.reflection_strength, false, frame.screen_reflections);
            }
            break;
        }
        case Category::Display: {
            label(list, "settings.exposure.label", {4, y, w - 103, 28}, L"Exposure (EV)");
            edit_field(list, "settings.exposure", {w - 99, y, 98, 27}, L"Exposure (EV)", number(frame.exposure_ev),
                       [this](std::wstring value) { send({Action::CommitExposure, 0, std::move(value)}, true); });
            y += row;
            toggle(Action::ToggleTemporalAntialiasing, L"Temporal anti-aliasing", frame.temporal_antialiasing,
                   frame.output != renderer::Output::PathReference);
            break;
        }
        case Category::Geometry:
            toggle(Action::ToggleGpuCulling, L"GPU frustum culling", frame.gpu_frustum_culling);
            break;
        case Category::Reference:
            param(ReferenceSamples, L"Sample limit", static_cast<float>(frame.reference_samples));
            param(ReferenceBounces, L"Maximum bounces", static_cast<float>(frame.reference_bounces));
            break;
        case Category::Camera:
            param(CameraNear, L"Near clip", authored_camera.near_distance_m, true);
            param(CameraFar, L"Far clip", authored_camera.far_distance_m, true);
            command(list, {0, y, w, 28}, L"Set level camera from viewport", Action::UseCamera);
            break;
    }
    scrollbar(dock, "scene.settings.scroll", {b.width - 12, bounds.y, 10, bounds.height}, details_y, extent);
    command(dock, {10, b.height - 31, b.width - 20, 24}, L"Restore scene defaults", Action::ResetSettings);
}



void Workspace::show_prompt(std::wstring title, std::wstring message, std::function<void(unsigned)> respond) {
    auto &s = *state_;
    s.commit_edit(true);
    s.tree.cancel();
    s.tree.focus({});
    s.close_menu();
    auto &modal = s.modal.emplace();
    modal.title = std::move(title);
    modal.message = std::move(message);
    modal.respond = std::move(respond);
    s.request();
}

void Workspace::show_preferences(EditorPreferences value, std::function<void(EditorPreferences)> apply) {
    auto &s = *state_;
    s.commit_edit(false);
    s.tree.cancel();
    s.tree.focus({});
    s.close_menu();
    auto &modal = s.modal.emplace();
    modal.title = L"Editor preferences";
    modal.draft = value;
    modal.apply = std::move(apply);
    s.request();
}

void Workspace::show_engine_preferences() {
    auto &s = *state_;
    s.commit_edit(false);
    s.tree.cancel();
    s.tree.focus({});
    s.close_menu();
    auto &modal = s.modal.emplace();
    modal.title = L"Engine preferences";
    const auto loaded = assets::load_derived_data_preferences();
    auto &form = modal.cache_preferences.emplace();
    form.draft = loaded.preferences;
    form.budget = budget_value(form.draft.budget_bytes);
    form.used_bytes = assets::derived_data_usage(assets::derived_data_options());
    if (!loaded.diagnostic.empty()) modal.message = wide("Using default settings. " + loaded.diagnostic);
    s.request();
}

void Workspace::show_color_picker(DirectX::XMFLOAT3 value, std::function<void(DirectX::XMFLOAT3)> apply) {
    auto &s = *state_;
    s.commit_edit(false);
    s.tree.cancel();
    s.tree.focus({});
    s.close_menu();
    auto &modal = s.modal.emplace();
    modal.title = L"Material color";
    modal.color = value;
    modal.apply_color = std::move(apply);
    s.request();
}

void Workspace::State::finish_modal(unsigned choice) {
    if (!modal) return;
    commit_edit(choice != 0);
    if (choice == 0 && modal->cache_preferences) {
        try {
            auto &form = *modal->cache_preferences;
            form.draft.budget_bytes = read_budget(form.budget, form.draft.budget_bytes);
            auto effective = assets::effective_derived_data_options(form.draft);
            if (!form.draft.directory.empty() && !assets::derived_data_directory_override() &&
                !assets::derived_data_directory_usable(effective)) {
                throw std::invalid_argument("Choose an available directory for the cache.");
            }
            assets::save_derived_data_preferences(form.draft);
            assets::set_derived_data_options(std::move(effective));
        } catch (const std::exception &error) {
            modal->error = wide(error.what());
            request();
            return;
        }
    } else if (choice == 0 && !modal->error.empty()) {
        return;
    }
    tree.focus({});
    auto finished = std::exchange(modal, std::nullopt);
    request();
    if (finished->respond) finished->respond(choice);
    else if (choice == 0 && finished->apply) finished->apply(finished->draft);
    else if (choice == 0 && finished->apply_color) finished->apply_color(finished->color);
    else if (choice == 0 && finished->apply_text) finished->apply_text(std::move(finished->entry));
}

void Workspace::State::build_cache_preferences(Item &dialog, float w) {
    auto &form = *modal->cache_preferences;
    const auto effective = assets::derived_data_options();
    const bool usable = assets::derived_data_directory_usable(effective);
    const bool overridden = assets::derived_data_directory_override().has_value();
    label(dialog, "ddc.category", {16, 45, w - 32, 24}, L"Derived Data Cache", text, true);
    button(dialog, "ddc.enabled", {16, 76, w - 32, 27}, L"Enable cache", [this] {
        auto &draft = modal->cache_preferences->draft;
        draft.enabled = !draft.enabled;
        request();
    }, true, false, Role::Toggle, form.draft.enabled ? L"On" : L"Off");

    label(dialog, "ddc.budget.label", {17, 111, w - 145, 27}, L"Disk budget (GiB)");
    edit_field(dialog, "ddc.budget", {w - 120, 111, 104, 27}, L"Disk budget in GiB", form.budget, [this](std::wstring value) {
        modal->cache_preferences->budget = std::move(value);
        modal->error.clear();
        request();
    });
    label(dialog, "ddc.directory.label", {17, 145, w - 34, 20},
          overridden ? L"Cache location set by TAJSENGINE_DERIVED_DATA" : L"Cache location (blank uses the default)");
    if (overridden) {
        label(dialog, "ddc.directory.override", {17, 167, w - 34, 27}, effective.directory.wstring(), muted);
        tooltips["ddc.directory.override"] = effective.directory.wstring();
    } else {
        edit_field(dialog, "ddc.directory", {16, 167, w - 32, 27}, L"Cache location",
                   form.draft.directory.wstring(), [this](std::wstring value) {
            modal->cache_preferences->draft.directory = std::filesystem::path(std::move(value));
            modal->error.clear();
            request();
        });
    }

    const auto details = !usable ? L"Cache location unavailable" :
                         (effective.enabled ? L"Enabled · " : L"Disabled · ") + cache_size(form.used_bytes) +
                         L" used of " + cache_size(effective.budget_bytes);
    label(dialog, "ddc.usage", {17, 201, w - 34, 22}, details, usable ? text : warning);
    if (!overridden) {
        const auto location = effective.directory.empty() ? L"No cache location" : effective.directory.wstring();
        label(dialog, "ddc.effective_directory", {17, 225, w - 34, 22}, location, muted);
        tooltips["ddc.effective_directory"] = location;
    }
    label(dialog, "ddc.eviction", {17, 248, w - 34, 22}, L"Least recently used products are evicted over budget.", muted);

    button(dialog, "ddc.clear", {16, 279, 110, 27}, L"Clear cache", [this] {
        auto &form = *modal->cache_preferences;
        const auto current = assets::derived_data_options();
        const auto removed = assets::clear_derived_data(current);
        form.used_bytes = assets::derived_data_usage(current);
        form.status = removed ? L"Removed " + cache_size(removed)
                              : form.used_bytes == 0 ? L"Cache is empty" : L"Cache is busy or could not be cleared";
        request();
    }, usable);
    button(dialog, "ddc.refresh", {133, 279, 115, 27}, L"Refresh usage", [this] {
        modal->cache_preferences->used_bytes = assets::derived_data_usage(assets::derived_data_options());
        modal->cache_preferences->status.clear();
        request();
    }, usable);
    button(dialog, "ddc.reset", {255, 279, 136, 27}, L"Reset to defaults", [this] {
        commit_edit(true);
        auto &form = *modal->cache_preferences;
        form.draft = {};
        form.budget = budget_value(form.draft.budget_bytes);
        modal->error.clear();
        request();
    });
    const auto &cache_message = form.status.empty() ? modal->message : form.status;
    label(dialog, "ddc.status", {17, 309, w - 34, 23}, cache_message, form.status.empty() ? warning : muted);
    tooltips["ddc.status"] = cache_message;
}

void Workspace::State::build_modal(Item &root) {
    if (!modal) return;
    const auto inactivate = [&](auto &&self, Item &item) -> void {
        item.enabled = false;
        item.focusable = false;
        item.actions.clear();
        item.on_action = {};
        item.on_input = {};
        for (const auto &child : item.children) self(self, *child);
    };
    for (const auto &child : root.children) inactivate(inactivate, *child);
    auto backdrop = node("modal.backdrop", Role::None, {0, 0, width, height});
    backdrop.block_input = true;
    backdrop.on_paint = [](const Item &self, DrawList &out) {
        surface(out, self.bounds, ui::rgb(0x101019, .72f));
    };
    backdrop.on_input = [](Item &, const InputEvent &) { return InputReply::Handled; };
    root.add(std::move(backdrop));
    const bool options = static_cast<bool>(modal->apply);
    const bool cache_preferences = modal->cache_preferences.has_value();
    const bool pick = static_cast<bool>(modal->apply_color);
    const bool text_prompt = static_cast<bool>(modal->apply_text);
    const bool confirm = !modal->confirm_button.empty();
    const auto w = std::min(490.0f, width - 24);
    const auto h = cache_preferences ? 400.0f : options ? 322.0f : pick ? 208.0f : 170.0f;
    auto &dialog = region(root, "modal", Role::Dialog, {(width - w) * .5f, (height - h) * .5f, w, h}, modal->title);
    dialog.block_input = true;
    label(dialog, "modal.title", {16, 10, w - 32, 28}, modal->title, accent, true);
    float y = 48;
    if (cache_preferences) {
        build_cache_preferences(dialog, w);
    } else if (options) {
        const auto toggle = [&](std::string id, std::wstring name, bool EditorPreferences::*member) {
            button(dialog, std::move(id), {16, y, w - 32, 27}, std::move(name),
                   [this, member] { modal->draft.*member = !(modal->draft.*member); request(); },
                   true, false, Role::Toggle, modal->draft.*member ? L"On" : L"Off");
            y += 33;
        };
        toggle("prefs.realtime", L"Real-time viewport", &EditorPreferences::realtime_viewport);
        toggle("prefs.vsync", L"V-Sync", &EditorPreferences::vsync);
        toggle("prefs.timings", L"Show GPU timings", &EditorPreferences::gpu_timings);
        toggle("prefs.meters", L"Always display distances in meters", &EditorPreferences::always_meters);
        label(dialog, "prefs.cap.label", {17, y, w - 145, 27}, L"Viewport frame limit (0 = unlimited)");
        edit_field(dialog, "prefs.cap", {w - 120, y, 104, 27}, L"Viewport frame limit",
                   std::to_wstring(modal->draft.frame_limit), [this](std::wstring value) {
            wchar_t *end = nullptr;
            const auto count = std::wcstoul(value.c_str(), &end, 10);
            if (end == value.c_str() || *end || count > EditorPreferences::max_frame_limit) {
                modal->error = L"Frame limit must be an integer from 0 to " + std::to_wstring(EditorPreferences::max_frame_limit) + L".";
            } else {
                modal->draft.frame_limit = static_cast<unsigned>(count);
                modal->error.clear();
            }
            request();
        });
        y += 33;
        label(dialog, "prefs.speed.label", {17, y, w - 145, 27}, L"Movement speed (m/s)");
        edit_field(dialog, "prefs.speed", {w - 120, y, 104, 27}, L"Movement speed in meters per second",
                   number(modal->draft.camera_speed_mps), [this](std::wstring value) {
            wchar_t *end = nullptr;
            const auto speed = std::wcstof(value.c_str(), &end);
            if (end == value.c_str() || *end || !std::isfinite(speed) || speed <= 0) {
                modal->error = L"Movement speed must be a positive number.";
            } else {
                modal->draft.camera_speed_mps = speed;
                modal->error.clear();
            }
            request();
        });
    } else if (pick) {
        const float column = (w - 32) / 3;
        const std::array channels{&DirectX::XMFLOAT3::x, &DirectX::XMFLOAT3::y, &DirectX::XMFLOAT3::z};
        const std::array names{L"Red", L"Green", L"Blue"};
        const float scale = std::max({1.0f, modal->color.x, modal->color.y, modal->color.z});
        const DirectX::XMFLOAT3 normalized{modal->color.x / scale, modal->color.y / scale, modal->color.z / scale};
        auto swatch = node("color.preview", Role::Image, {17, y, w - 34, 34}, L"Color preview");
        const auto hex = color_code(normalized);
        swatch.value = hex;
        swatch.on_paint = [fill = ui::rgb(static_cast<unsigned>(std::wcstoul(hex.c_str() + 1, nullptr, 16)))](const Item &self, DrawList &out) {
            surface(out, self.bounds, fill, true);
        };
        dialog.add(std::move(swatch));
        y += 41;
        for (unsigned i = 0; i < channels.size(); ++i) {
            const auto channel = channels[i];
            const auto x = 16 + column * i;
            label(dialog, key("color.label", i), {x, y, column - 5, 20}, names[i]);
            edit_field(dialog, key("color.linear", i), {x, y + 20, column - 5, 26}, names[i], number(modal->color.*channel),
                       [this, channel](std::wstring value) {
                wchar_t *end = nullptr;
                const auto component = std::wcstof(value.c_str(), &end);
                if (end == value.c_str() || *end || !std::isfinite(component) || component < 0) {
                    modal->error = L"Color channels must be finite and nonnegative.";
                } else {
                    modal->color.*channel = component;
                    modal->error.clear();
                }
                request();
            });
        }
    } else if (text_prompt) {
        edit_field(dialog, "modal.asset_value", {17, 52, w - 34, 29}, modal->title, modal->entry,
                   [this](std::wstring value) { modal->entry = std::move(value); });
    } else {
        label(dialog, "modal.message", {17, y, w - 34, 62}, modal->message);
    }
    label(dialog, "modal.error", {17, h - 63, w - 34, 23}, modal->error, warning);
    const auto button_y = h - 37;
    if (confirm) {
        button(dialog, "modal.confirm", {w - 169, button_y, 74, 27}, modal->confirm_button,
               [this] { finish_modal(0); }, true, true);
    } else if (!options && !cache_preferences && !pick && !text_prompt) {
        button(dialog, "modal.save", {w - 247, button_y, 70, 27}, L"Save", [this] { finish_modal(0); }, true, true);
        button(dialog, "modal.discard", {w - 170, button_y, 75, 27}, L"Discard", [this] { finish_modal(1); });
    } else {
        button(dialog, "modal.apply", {w - 169, button_y, 74, 27}, L"Apply", [this] { finish_modal(0); }, true, true);
    }
    button(dialog, "modal.cancel", {w - 87, button_y, 72, 27}, L"Cancel", [this] { finish_modal(2); });
}

} // namespace tajs::editor
