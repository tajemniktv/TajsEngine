#include "editor/workspace_internal.h"

#include "editor/scene_tools.h"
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

constexpr std::array shape_names{L"Box", L"Column", L"Mesh", L"Point light", L"Spotlight", L"Group"};
constexpr std::array shape_glyphs{L"\u25a1", L"\u25cb", L"\u25c7", L"\u2600", L"\u25b3", L"\u25a8"};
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
        if (matches(outliner[i].name, outliner_search)) visible_objects.push_back(i);
    }
    request();
}

void Workspace::set_scene(const scene::SceneDocument &document, std::span<const std::uint8_t> hidden, bool sun_hidden) {
    auto &s = *state_;
    s.outliner.clear();
    s.outliner.reserve(document.objects.size() + 1);
    s.outliner.push_back({0, light_selection, 0, L"Directional light", L"\u2600", sun_hidden});
    for (const auto &entry : scene_outliner(document)) {
        const auto &object = document.objects[entry.object];
        const auto shape = static_cast<unsigned>(object.shape);
        auto title = object.name.empty() ? std::wstring(shape_names[shape]) + L" " + std::to_wstring(entry.object + 1) : wide(object.name);
        s.outliner.push_back({object.id, static_cast<int>(entry.object), entry.depth, std::move(title), shape_glyphs[shape],
                              entry.object < hidden.size() && hidden[entry.object] != 0});
    }
    s.refresh_outliner();
}

void Workspace::State::build_outliner(Item &root, Box b) {
    auto &dock = region(root, "dock.outliner", Role::Panel, b, L"Outliner");
    label(dock, "outliner.title", {12, 6, b.width - 97, 29}, L"Outliner", text, true);
    label(dock, "outliner.count", {b.width - 90, 6, 82, 29}, std::format(L"{} objects", outliner.size()), muted);
    edit_field(dock, "outliner.search", {10, 40, b.width - 20, 26}, L"Find objects", outliner_search,
               [this](std::wstring value) { outliner_search = std::move(value); outliner_y = 0; refresh_outliner(); }, true, true);
    constexpr float row_height = 28;
    const Box view{6, 73, b.width - 17, std::max(0.0f, b.height - 117)};
    const float content = static_cast<float>(visible_objects.size()) * row_height;
    auto &list = scroll(dock, "outliner.entities", view, L"Scene hierarchy", outliner_y, content);
    list.role = Role::Tree;
    if (visible_objects.empty()) label(list, "outliner.empty", {5, 0, view.width - 10, row_height}, L"No matching objects", muted);
    const auto range = visible_items(visible_objects.size(), row_height, outliner_y, view.height);
    for (std::size_t i = range.begin; i < range.end; ++i) {
        const auto &row = outliner[visible_objects[i]];
        const float y = static_cast<float>(i) * row_height - outliner_y;
        const auto inset = std::min(row.depth, 9U) * 10.0f;
        const auto select = [this, index = row.object, id = row.entity](Action action) {
            send({action, index, {}, 0, id}, true);
        };
        auto &widget = button(list, key("outliner.entity", row.entity), {inset, y, view.width - inset - 31, row_height - 2},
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
                    items.push_back({"outliner.context.parent", L"Set parent…", [select] {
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
        widget.on_paint = [current = selection == row.object, glyph = row.glyph](const Item &self, DrawList &out) {
            const auto b = self.bounds;
            if (current || self.hovered) surface(out, b, selected, self.focused);
            caption(out, {b.x + 8, b.y, 18, b.height}, glyph, muted);
            caption(out, {b.x + 26, b.y, b.width - 31, b.height}, self.label, self.value == L"Hidden" ? muted : text);
        };
        auto &visibility = button(list, key("outliner.visibility", row.entity), {view.width - 29, y, 26, row_height - 2},
                                  row.hidden ? L"Show " + row.name : L"Hide " + row.name,
                                  [select] { select(Action::ToggleObjectVisibility); }, true, false, Role::Toggle,
                                  row.hidden ? L"Off" : L"On");
        visibility.on_paint = [hidden = row.hidden](const Item &self, DrawList &out) {
            if (self.hovered || self.focused) surface(out, self.bounds, selected, self.focused);
            caption(out, {self.bounds.x + 6, self.bounds.y, 18, self.bounds.height},
                    hidden ? L"\u2298" : L"\u25c9", hidden ? muted : live);
        };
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
    const bool local_light = object && scene::is_local_light(object->shape);
    const auto color = local_light ? object->light.color : document.directional_color;
    put(Field::LightRed, n(color.x));
    put(Field::LightGreen, n(color.y));
    put(Field::LightBlue, n(color.z));
    put(Field::LightIntensity, n(local_light ? object->light.intensity : document.directional_intensity));
    if (local_light) {
        put(Field::LightRange, distance(object->light.range));
        put(Field::LightDirectionX, n(object->light.direction.x));
        put(Field::LightDirectionY, n(object->light.direction.y));
        put(Field::LightDirectionZ, n(object->light.direction.z));
        put(Field::SpotInner, n(object->light.inner_degrees));
        put(Field::SpotOuter, n(object->light.outer_degrees));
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
    label(dock, "details.title", {12, 5, b.width - 24, 29}, L"Details", text, true);
    if (selection == no_selection) {
        label(dock, "details.empty", {12, 42, b.width - 24, 27}, L"Select an object to inspect it.", muted);
        return;
    }
    const auto entity = object ? object->id : 0;
    const bool mesh = object && object->shape == scene::Shape::Mesh;
    const bool directional = selection == light_selection;
    const bool lit = object && scene::is_local_light(object->shape);
    const bool spot = object && object->shape == scene::Shape::SpotLight;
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
    constexpr float row = 29;
    constexpr float disclosure = 32;
    const auto material_height = [&](unsigned section) {
        float extent = 0;
        if (sections[section]) {
            for (unsigned i = 0; i < scene::material_property_count; ++i) {
                if (section_id(static_cast<MaterialProperty>(i)) != section) continue;
                const auto kind = scene::material_properties[i].kind;
                extent += kind == MaterialPropertyKind::Texture ? row + 10 : kind == MaterialPropertyKind::Color ? row * 2 : row;
            }
        }
        return disclosure + extent;
    };
    float extent = 46 + disclosure + (sections[0] ? row : 0);
    if (geometry) extent += disclosure + (sections[1] ? row : 0) + material_height(3) + material_height(4) + material_height(5);
    if (directional || lit) extent += disclosure + (sections[2] ? row * (spot ? 7.0f : lit ? 5.0f : 3.0f) : 0);
    const Box view{10, 42, b.width - 22, std::max(0.0f, b.height - (geometry ? 79 : 48))};
    auto &list = scroll(dock, "details.properties", view, L"Properties", details_y, extent);
    const float w = view.width - 8;
    float y = -details_y;
    const auto tag = directional ? L"Directional light" : shape_names[static_cast<unsigned>(object->shape)];
    label(list, "details.kind", {4, y, w - 6, 24}, tag, muted);
    y += 24;
    const auto property_field = [&](Field id, Box b, std::wstring title = {}) {
        const auto index = static_cast<unsigned>(id);
        if (title.empty()) title = field_names[index];
        edit_field(list, key("details.field", index), b, std::move(title), fields[index],
                   [this, entity, index](std::wstring value) { send({Action::CommitField, static_cast<int>(index), std::move(value), 0, entity}, true); });
    };
    if (object) {
        property_field(Field::Name, {3, y, w - 6, 25});
        y += 29;
    }
    const auto section = [&](unsigned index, std::wstring title) {
        auto &widget = button(list, key("details.disclosure", index), {0, y, w, 27}, std::move(title),
                              [this, index] { sections[index] = !sections[index]; request(); }, true, false,
                              Role::Toggle, sections[index] ? L"\u2304" : L"\u203a");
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
    if (section(0, directional ? L"Direction" : object && object->parent != 0 ? L"Local position" : L"Transform")) {
        three_fields({Field::X, Field::Y, Field::Z}, directional ? L"Direction" : L"Position");
    }
    if (geometry && section(1, mesh ? L"Scale" : L"Dimensions")) {
        three_fields({Field::Width, Field::Height, Field::Depth}, mesh ? L"Scale" : L"Size", object->shape != scene::Shape::Column);
    }
    if ((directional || lit) && section(2, L"Lighting")) {
        const auto light_row = [&](Field id, std::wstring title) {
            label(list, key("light.label", static_cast<unsigned>(id)), {3, y, w * .56f, 25}, title);
            property_field(id, {w * .57f, y, w * .42f, 25}, title);
            y += row;
        };
        three_fields({Field::LightRed, Field::LightGreen, Field::LightBlue}, L"Color");
        light_row(Field::LightIntensity, directional ? L"Intensity (lx)" : L"Intensity (cd)");
        if (lit) {
            light_row(Field::LightRange, L"Range");
            command(list, {0, y, w, 25}, object->light.shadows ? L"Cast shadows  On" : L"Cast shadows  Off", Action::ToggleLightShadows);
            y += row;
        }
        if (spot) {
            three_fields({Field::LightDirectionX, Field::LightDirectionY, Field::LightDirectionZ}, L"Direction");
            light_row(Field::SpotInner, L"Inner cone (\u00b0)");
            light_row(Field::SpotOuter, L"Outer cone (\u00b0)");
        }
    }
    if (geometry) {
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
                    button(list, prefix + ".choose", {w - 89, y + 4, 26, 25}, L"\u2026",
                           [commit] { commit(static_cast<unsigned>(MaterialWidgetCommand::ChooseTexture)); }, available).value = L"Choose " + title;
                    if (set) tooltips[prefix + ".choose"] = std::format(L"{} (UV {})",
                        source.empty() ? L"Embedded image" : source.wstring(), binding.texcoord);
                    button(list, prefix + ".clear", {w - 59, y + 4, 26, 25}, L"\u00d7",
                           [commit] { commit(static_cast<unsigned>(MaterialWidgetCommand::ClearTexture)); }, available && set).value = L"Clear " + title;
                    button(list, prefix + ".reset", {w - 29, y + 4, 26, 25}, L"\u21ba",
                           [commit] { commit(static_cast<unsigned>(MaterialWidgetCommand::ResetTexture)); }, available && overridden).value = L"Reset " + title;
                    y += row + 10;
                    continue;
                }
                const auto value = scene::material_property_value(*object, property);
                if (const auto *rgb = std::get_if<DirectX::XMFLOAT3>(&value)) {
                    const auto hex = color_code(*rgb);
                    label(list, prefix + ".label", {4, y, w - 114, 25}, title, color);
                    const auto fill = ui::rgb(static_cast<unsigned>(std::wcstoul(hex.c_str() + 1, nullptr, 16)));
                    auto &swatch = button(list, prefix + ".color", {w - 104, y, 101, 25}, hex,
                           [commit] { commit(static_cast<unsigned>(MaterialWidgetCommand::PickColor)); }, available);
                    swatch.value = title;
                    swatch.on_paint = [fill](const Item &self, DrawList &out) {
                        auto b = self.bounds;
                        caption(out, {b.x, b.y, b.width - 32, b.height}, self.label);
                        surface(out, {b.x + b.width - 30, b.y + 4, 28, b.height - 8}, fill, true);
                    };
                    const std::array components{rgb->x, rgb->y, rgb->z};
                    constexpr std::array channels{L"red", L"green", L"blue"};
                    y += row;
                    for (unsigned channel = 0; channel < components.size(); ++channel) {
                        const auto cell = w / 3;
                        edit_field(list, key(prefix, channel), {4 + channel * cell, y, cell - 8, 25},
                                   title + L" " + channels[channel], number(components[channel]),
                                   [commit, channel](std::wstring value) { commit(channel, std::move(value)); }, available);
                    }
                } else if (const auto *toggle = std::get_if<bool>(&value)) {
                    button(list, prefix, {0, y, w, 25}, title, [commit, next = !*toggle] { commit(0, next ? L"true" : L"false"); },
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


void Workspace::set_assets(const scene::Project &project, scene::AssetId selected) {
    auto &s = *state_;
    s.project.assets = project.assets;
    if (selected) s.asset = selected;
    if (std::ranges::find(s.project.assets, s.asset, &scene::ProjectAsset::id) == s.project.assets.end()) s.asset = 0;
    s.refresh_assets();
}

void Workspace::set_assets_busy(bool busy) {
    state_->assets_busy = busy;
    state_->request();
}

scene::AssetId Workspace::selected_asset() const { return state_->asset; }

void Workspace::State::refresh_assets() {
    visible_assets.clear();
    for (std::size_t i = 0; i < project.assets.size(); ++i) {
        if (matches(project.assets[i].source.filename().wstring(), asset_search)) visible_assets.push_back(i);
    }
    if (std::ranges::none_of(visible_assets, [this](auto i) { return project.assets[i].id == asset; })) asset = 0;
    request();
}

void Workspace::State::build_content(Item &root, Box b) {
    auto &dock = region(root, "dock.content", Role::Panel, b, L"Content");
    const bool grid = layout.content_dock == DockSide::Bottom;
    const auto search = [this](std::wstring value) { asset_search = std::move(value); assets_y = 0; refresh_assets(); };
    if (!grid) label(dock, "content.title", {10, 3, b.width - 20, 28}, L"Content", text, true);
    edit_field(dock, "content.search", {8, grid ? 7.0f : 32.0f, b.width - (grid ? 206 : 16), 25},
               L"Find assets", asset_search, search, true, true);
    const float y = grid ? 7.0f : 62.0f;
    command(dock, {b.width - 193, y, 54, 25}, L"Import", Action::ImportAsset, !assets_busy);
    command(dock, {b.width - 134, y, 50, 25}, L"Place", Action::PlaceAsset, asset != 0 && !assets_busy);
    command(dock, {b.width - 79, y, 72, 25}, L"Reimport", Action::ReimportAsset, asset != 0 && !assets_busy);
    const Box bounds{8, y + 32, b.width - 20, std::max(0.0f, b.height - y - 39)};
    const auto columns = grid ? std::max(1U, static_cast<unsigned>(bounds.width / 129)) : 1U;
    const float row_height = grid ? 92.0f : 29.0f;
    const auto rows = (visible_assets.size() + columns - 1) / columns;
    const auto content = rows * row_height;
    auto &list = scroll(dock, "content.assets", bounds, L"Project assets", assets_y, content);
    list.role = grid ? Role::Grid : Role::Tree;
    if (visible_assets.empty()) {
        label(list, "content.empty", {5, 5, bounds.width - 12, 32},
              project.assets.empty() ? L"Import a glTF mesh to add it to this project." : L"No matching assets", muted);
    }
    const auto range = visible_items(rows, row_height, assets_y, bounds.height);
    const auto cell = bounds.width / columns;
    for (std::size_t i = range.begin * columns; i < std::min(visible_assets.size(), range.end * columns); ++i) {
        const auto catalog_index = visible_assets[i];
        const auto &entry = project.assets[catalog_index];
        const Box box{(i % columns) * cell, (i / columns) * row_height - assets_y, cell - 5, row_height - 5};
        auto &widget = button(list, key("asset", entry.id), box, entry.source.filename().wstring(),
                              [this, id = entry.id] { asset = id; request(); },
                              true, entry.id == asset, grid ? Role::GridItem : Role::TreeItem);
        widget.value = entry.source.wstring();
        auto handler = widget.on_input;
        widget.on_input = [this, id = entry.id, handler = std::move(handler)](Item &self, const InputEvent &event) {
            if (!assets_busy && event.type == InputType::PointerDown && event.button == PointerButton::Left && event.clicks > 1) {
                asset = id;
                send({Action::PlaceAsset});
                request();
                return InputReply::Handled;
            }
            return handler(self, event);
        };
        if (grid) {
            widget.on_paint = [this, id = entry.id, catalog_index](const Item &self, DrawList &out) {
                const auto b = self.bounds;
                const bool current = asset == id;
                surface(out, b, self.hovered ? selected : field, current || self.focused);
                caption(out, {b.x + b.width * .5f - 5, b.y + 3, 18, b.height - 27}, L"\u25c7", muted, true);
                const auto edge = std::min(b.width - 14, b.height - 25);
                out.image({b.x + (b.width - edge) / 2, b.y + 3, edge, edge}, Workspace::thumbnail_texture(catalog_index));
                caption(out, {b.x + 6, b.y + b.height - 27, b.width - 12, 25}, self.label, current ? accent : text);
            };
        }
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
    auto &dock = region(root, "dock.settings", Role::Panel, b, L"Scene settings");
    command(dock, {10, 7, 103, 26}, L"\u2039 Details", Action::Inspector);
    label(dock, "scene.settings.title", {121, 7, b.width - 130, 26}, L"Scene settings", text, true);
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
            label(list, "settings.environment", {4, y, w - 8, 28}, environment.source.empty() ? L"HDR environment" : environment.source.filename().wstring(), muted);
            y += row;
            command(list, {0, y, w - 79, 28}, L"Choose HDR\u2026", Action::ChooseEnvironment);
            command(list, {w - 74, y, 74, 28}, L"Clear HDR", Action::ClearEnvironment, !environment.source.empty());
            y += row;
            param(EnvironmentStrength, L"HDR scale (cd/m\u00b2)", environment.strength, false, !environment.source.empty());
            param(EnvironmentYaw, L"HDR yaw (\u00b0)", environment.yaw_degrees, false, !environment.source.empty());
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
            command(list, {0, y, w, 28}, L"Set scene camera from viewport", Action::UseCamera);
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
    modal.title = L"Editor settings";
    modal.draft = value;
    modal.apply = std::move(apply);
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
    if (choice == 0 && !modal->error.empty()) return;
    tree.focus({});
    auto finished = std::exchange(modal, std::nullopt);
    request();
    if (finished->respond) finished->respond(choice);
    else if (choice == 0 && finished->apply) finished->apply(finished->draft);
    else if (choice == 0 && finished->apply_color) finished->apply_color(finished->color);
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
    const bool pick = static_cast<bool>(modal->apply_color);
    const auto w = std::min(490.0f, width - 24);
    const auto h = options ? 322.0f : pick ? 208.0f : 170.0f;
    auto &dialog = region(root, "modal", Role::Dialog, {(width - w) * .5f, (height - h) * .5f, w, h}, modal->title);
    dialog.block_input = true;
    label(dialog, "modal.title", {16, 10, w - 32, 28}, modal->title, accent, true);
    float y = 48;
    if (options) {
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
    } else {
        label(dialog, "modal.message", {17, y, w - 34, 62}, modal->message);
    }
    label(dialog, "modal.error", {17, h - 63, w - 34, 23}, modal->error, warning);
    const auto button_y = h - 37;
    if (!options && !pick) {
        button(dialog, "modal.save", {w - 247, button_y, 70, 27}, L"Save", [this] { finish_modal(0); }, true, true);
        button(dialog, "modal.discard", {w - 170, button_y, 75, 27}, L"Discard", [this] { finish_modal(1); });
    } else {
        button(dialog, "modal.apply", {w - 169, button_y, 74, 27}, L"Apply", [this] { finish_modal(0); }, true, true);
    }
    button(dialog, "modal.cancel", {w - 87, button_y, 72, 27}, L"Cancel", [this] { finish_modal(2); });
}

} // namespace tajs::editor
