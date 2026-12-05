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
#include <type_traits>

namespace tajs::editor
    {
    using namespace ui;
    using scene::MaterialPropertyRange;

    namespace
        {
        constexpr double gibibyte = 1024.0 * 1024.0 * 1024.0;
        constexpr double mebibyte = 1024.0 * 1024.0;

        std::wstring budget_value(std::uint64_t bytes)
            {
            return std::format(L"{:.9g}", static_cast <double>(bytes) / gibibyte);
            }

        std::wstring cache_size(std::uint64_t bytes)
            {
            if (!bytes)
                return L"0 MiB";
            if (bytes < mebibyte)
                return std::format(L"{:.1f} KiB", static_cast <double>(bytes) / 1024.0);
            if (bytes < gibibyte)
                return std::format(L"{:.1f} MiB", static_cast <double>(bytes) / mebibyte);
            return std::format(L"{:.2f} GiB", static_cast <double>(bytes) / gibibyte);
            }

        std::uint64_t read_budget(std::wstring_view value, std::uint64_t original)
            {
            if (value == budget_value(original))
                return original;
            const std::wstring text(value);
            wchar_t *          end   = nullptr;
            const auto         bytes = std::wcstold(text . c_str(), &end) * gibibyte;
            if (end == text . c_str() || *end || !std::isfinite(bytes) || bytes < 1 || bytes >= std::ldexp(1.0L, 64))
                {
                throw std::invalid_argument("Enter a positive cache budget in GiB.");
                }
            return static_cast <std::uint64_t>(bytes);
            }

        const scene::LocalLight * light_properties(const scene::SceneObject & object)
            {
            return object . components . light ? &object . components . light -> properties : nullptr;
            }

        std::optional <scene::LightKind> light_kind(const scene::SceneObject & object)
            {
            return object . components . light ? std::optional(object . components . light -> kind) : std::nullopt;
            }

        const wchar_t * entity_kind_name(const scene::SceneObject & object)
            {
            if (object . components . static_mesh)
                return L"Static mesh";
            if (const auto kind = light_kind(object))
                {
                if (*kind == scene::LightKind::Directional)
                    return L"Directional light";
                return *kind == scene::LightKind::Spot ? L"Spotlight" : L"Point light";
                }
            if (object . components . camera)
                return L"Camera";
            if (object . components . environment)
                return L"Environment";
            return L"Entity";
            }

        constexpr std::array category_names{L"Lighting", L"Indirect lighting", L"Display", L"Geometry", L"Reference", L"Camera"};
        constexpr std::array field_names{
                L"Name",
                L"X",
                L"Y",
                L"Z",
                L"Width",
                L"Height",
                L"Depth",
                L"Red",
                L"Green",
                L"Blue",
                L"Intensity",
                L"Range",
                L"Direction X",
                L"Direction Y",
                L"Direction Z",
                L"Inner angle",
                L"Outer angle",
                L"Rotation X",
                L"Rotation Y",
                L"Rotation Z",
                L"Scale X",
                L"Scale Y",
                L"Scale Z"
                };
        constexpr std::array <std::string_view, static_cast <unsigned>(Field::Count)> field_properties{
                "name",
                scene::local_position_properties[0],
                scene::local_position_properties[1],
                scene::local_position_properties[2],
                scene::mesh_scale_properties[0],
                scene::mesh_scale_properties[1],
                scene::mesh_scale_properties[2],
                scene::light_color_properties[0],
                scene::light_color_properties[1],
                scene::light_color_properties[2],
                "light.intensity",
                "light.range",
                scene::light_direction_properties[0],
                scene::light_direction_properties[1],
                scene::light_direction_properties[2],
                "light.inner_angle",
                "light.outer_angle",
                scene::local_rotation_properties[0],
                scene::local_rotation_properties[1],
                scene::local_rotation_properties[2],
                scene::local_scale_properties[0],
                scene::local_scale_properties[1],
                scene::local_scale_properties[2]
                };
        constexpr std::array stage_names{
                L"Culling",
                L"Shadow map",
                L"Surface",
                L"Visibility",
                L"Ambient occlusion",
                L"Diffuse probes",
                L"Lighting",
                L"Reflections",
                L"Materials",
                L"Path tracing",
                L"Reconstruction",
                L"Preview"
                };

        std::wstring color_code(DirectX::XMFLOAT3 color)
            {
            const auto convert = [](float linear)
                {
                linear             = std::clamp(linear, 0.0f, 1.0f);
                const auto display = linear > .0031308f ? (1.055f * std::pow(linear, 1.0f / 2.4f) - .055f) : (linear * 12.92f);
                return static_cast <unsigned>(std::lround(display * 255));
                };
            return std::format(L"#{:02X}{:02X}{:02X}", convert(color . x), convert(color . y), convert(color . z));
            }

        std::wstring level_label(core::LogLevel level)
            {
            constexpr std::array labels{L"Debug", L"Info", L"Warning", L"Error", L"Off"};
            return labels[static_cast <unsigned>(level)];
            }

        std::wstring log_line(const core::LogRecord & record)
            {
            const auto minutes  = std::chrono::floor <std::chrono::seconds>(record . time);
            auto       contents = wide(record . message);
            std::ranges::replace_if(contents, [](wchar_t c) { return c == L'\r' || c == L'\n' || c == L'\t'; }, L' ');
            return std::format(L"{:%T}   {:7}   {:12}   {}", minutes, level_label(record . level), wide(record . subsystem), contents);
            }
        } // namespace

    void Workspace::State::refresh_outliner()
        {
        visible_objects . clear();
        for (std::size_t i = 0; i < outliner . size(); ++i)
            {
            const auto & row = outliner[i];
            if (outliner_filter == OutlinerFilter::Visible && row . hidden)
                continue;
            if (outliner_filter == OutlinerFilter::Hidden && !row . hidden)
                continue;
            if (matches(row . name, outliner_search))
                visible_objects . push_back(i);
            }
        request();
        }

    void Workspace::set_scene(const scene::LevelDocument & document, std::span <const std::uint8_t> hidden)
        {
        auto & s = *state_;
        s . outliner . clear();
        s . active_camera_entity      = document . active_camera;
        s . active_environment_entity = document . active_environment;
        s . active_sun_entity         = document . active_sun;
        s . outliner . reserve(document . objects . size());
        for (const auto & entry : scene_outliner(document))
            {
            const auto & object = document . objects[entry . object];
            auto         title  = object . name . empty() ?
                                      std::wstring(entity_kind_name(object)) + L" " + std::to_wstring(entry . object + 1) :
                                      wide(object . name);
            auto glyph = State::Icon::Group;
            if (object . components . static_mesh)
                glyph = State::Icon::Mesh;
            else if (const auto kind = light_kind(object))
                {
                glyph = *kind == scene::LightKind::Directional ?
                            State::Icon::Sun :
                            *kind == scene::LightKind::Spot ?
                                State::Icon::Spot :
                                State::Icon::Light;
                }
            else if (object . components . camera)
                glyph = State::Icon::Camera;
            else if (object . components . environment)
                glyph = State::Icon::Globe;
            s . outliner . push_back(
                                     {
                                     object . id,
                                     static_cast <int>(entry . object),
                                     entry . depth,
                                     std::move(title),
                                     glyph,
                                     entry . object < hidden . size() && hidden[entry . object] != 0
                                     }
                                    );
            }
        s . refresh_outliner();
        }

    void Workspace::State::build_outliner(Item & root, Box b)
        {
        auto & dock        = region(root, "dock.outliner", Role::Panel, b, L"Outliner");
        auto & heading     = label(dock, "outliner.title", {10, 5, b . width - 51, 29}, L"Outliner", text, true);
        heading . on_paint = [](const Item & self, DrawList & out)
            {
            const auto b = self . bounds;
            draw_icon(out, {b . x, b . y, 18, b . height}, Icon::Hierarchy, muted);
            caption(out, {b . x + 26, b . y, b . width - 26, b . height}, self . label, text, true);
            };
        auto & more = button(
                             dock,
                             "outliner.more",
                             {b . width - 36, 6, 26, 26},
                             L"Outliner actions",
                             [this, b]
                                 {
                                 open_menu(
                                           "menu.outliner.actions",
                                           {b . right() - 36, b . y + 6, 26, 26},
                                           {
                                           {"outliner.action.add", L"Add object", [this] { send({Action::AddMenu}); }},
                                           {"outliner.action.show_all", L"Show all objects", [this] { send({Action::ShowAllObjects}); }},
                                           }
                                          );
                                 }
                            );
        style_button(more, Icon::More, false, true, true);
        tooltips[more . id]    = more . label;
        auto search_icon       = node("", Role::None, {9, 39, 18, 26});
        search_icon . on_paint = [](const Item & self, DrawList & out) { draw_icon(out, self . bounds, Icon::Search, muted, 14); };
        dock . add(std::move(search_icon));
        edit_field(
                   dock,
                   "outliner.search",
                   {29, 39, b . width - 66, 26},
                   L"Find objects",
                   outliner_search,
                   [this](std::wstring value)
                       {
                       outliner_search = std::move(value);
                       outliner_y      = 0;
                       expand_objects  = true;
                       refresh_outliner();
                       },
                   true,
                   true
                  );
        auto & filter = button(
                               dock,
                               "outliner.filter",
                               {b . width - 35, 39, 26, 26},
                               L"Filter by viewport visibility",
                               [this, b]
                                   {
                                   std::vector <MenuItem> items;
                                   constexpr std::array   names{L"All objects", L"Visible objects", L"Hidden objects"};
                                   for (unsigned i = 0; i < names . size(); ++i)
                                       {
                                       const auto choice = static_cast <OutlinerFilter>(i);
                                       items . push_back(
                                                         {
                                                         key("outliner.filter", i),
                                                         names[i],
                                                         [this, choice]
                                                             {
                                                             outliner_filter = choice;
                                                             outliner_y      = 0;
                                                             expand_objects  = true;
                                                             refresh_outliner();
                                                             }
                                                         }
                                                        );
                                       }
                                   open_menu("menu.outliner.filter", {b . right() - 35, b . y + 39, 26, 26}, std::move(items));
                                   }
                              );
        style_button(filter, Icon::Filter, outliner_filter != OutlinerFilter::All, true);
        tooltips[filter . id] = filter . label;

        auto & scene_root = button(
                                   dock,
                                   "outliner.root",
                                   {8, 72, b . width - 16, 27},
                                   L"Level",
                                   [this]
                                       {
                                       expand_objects = !expand_objects;
                                       outliner_y     = 0;
                                       request();
                                       },
                                   true,
                                   false,
                                   Role::Toggle,
                                   expand_objects ? L"Expanded" : L"Collapsed"
                                  );
        scene_root . actions . push_back(ui::Action::Expand);
        scene_root . actions . push_back(ui::Action::Collapse);
        const auto activate_root = scene_root . on_action;
        scene_root . on_action   = [this, activate_root](Item & self, ui::Action action, std::wstring_view value)
            {
            if (action != ui::Action::Expand && action != ui::Action::Collapse)
                return activate_root(self, action, value);
            expand_objects = action == ui::Action::Expand;
            outliner_y     = 0;
            request();
            return true;
            };
        scene_root . on_paint = [open = expand_objects](const Item & self, DrawList & out)
            {
            const auto b = self . bounds;
            if (self . hovered || self . focused)
                surface(out, b, field, self . focused);
            draw_icon(out, {b . x, b . y, 22, b . height}, open ? Icon::ChevronDown : Icon::ChevronRight, muted, 12);
            caption(out, {b . x + 24, b . y, 51, b . height}, self . label);
            };
        const auto shown = visible_objects . size();
        auto       count = shown == outliner . size() ?
                               std::format(L"{} objects", shown) :
                               std::format(L"{} of {} objects", shown, outliner . size());
        label(dock, "outliner.count", {74, 72, b . width - 86, 27}, std::move(count), muted);
        constexpr float row_height = 28;
        const Box       view{6, 102, b . width - 17, std::max(0.0f, b . height - 145)};
        const auto      count_rows = expand_objects ? shown : 0;
        const float     content    = static_cast <float>(count_rows) * row_height;
        auto &          list       = scroll(dock, "outliner.entities", view, L"Entity hierarchy", outliner_y, content);
        list . role                = Role::Tree;
        if (expand_objects && shown == 0) label(
                                                list,
                                                "outliner.empty",
                                                {18, 0, view . width - 26, row_height},
                                                L"No matching objects",
                                                muted
                                               );
        const auto range = visible_items(count_rows, row_height, outliner_y, view . height);
        for (std::size_t i = range . begin; i < range . end; ++i)
            {
            const auto & row    = outliner[visible_objects[i]];
            const float  y      = static_cast <float>(i) * row_height - outliner_y;
            const auto   inset  = 15.0f + std::clamp(std::min(row . depth, 9U) * 12.0f, 0.0f, std::max(0.0f, view . width - 115));
            const auto   select = [this, index = row . object, id = row . entity](Action action)
                {
                send({.action = action, .index = index, .entity = id}, true);
                };
            auto & widget = button(
                                   list,
                                   key("outliner.entity", row . entity),
                                   {inset, y, view . width - inset, row_height - 2},
                                   row . name,
                                   [select] { select(Action::SelectObject); },
                                   true,
                                   selection == row . object,
                                   Role::TreeItem,
                                   row . hidden ? L"Hidden" : L"Visible"
                                  );
            auto handler      = widget . on_input;
            widget . on_input = [this, select, row, handler = std::move(handler)](Item & self, const InputEvent & event)
                {
                if (event . type == InputType::PointerDown && event . button == PointerButton::Right)
                    {
                    std::vector <MenuItem> items;
                    if (row . object >= 0)
                        items . push_back(
                                          {
                                          "outliner.context.frame",
                                          L"Frame selection",
                                          [select]
                                              {
                                              select(Action::SelectObject);
                                              select(Action::FrameSelection);
                                              }
                                          }
                                         );
                    items . push_back(
                                      {
                                      "outliner.context.visibility",
                                      row . hidden ? L"Show in viewport" : L"Hide in viewport",
                                      [select] { select(Action::ToggleObjectVisibility); }
                                      }
                                     );
                    items . push_back({"outliner.context.all", L"Show all objects", [this] { send({Action::ShowAllObjects}); }});
                    if (row . object >= 0)
                        {
                        items . push_back(
                                          {
                                          "outliner.context.parent",
                                          L"Set parent\u2026",
                                          [select]
                                              {
                                              select(Action::SelectObject);
                                              select(Action::ChooseParent);
                                              }
                                          }
                                         );
                        items . push_back(
                                          {
                                          "outliner.context.delete",
                                          L"Delete object",
                                          [select]
                                              {
                                              select(Action::SelectObject);
                                              select(Action::DeleteObject);
                                              }
                                          }
                                         );
                        }
                    open_menu("menu.outliner", {event . position . x, event . position . y, 0, 0}, std::move(items));
                    return InputReply::Handled;
                    }
                if (event . type == InputType::PointerDown && event . button == PointerButton::Left && event . clicks > 1)
                    {
                    select(Action::FrameSelection);
                    return InputReply::Handled;
                    }
                return handler(self, event);
                };
            const auto glyph  = row . glyph;
            widget . on_paint = [current = selection == row . object, glyph](const Item & self, DrawList & out)
                {
                const auto b = self . bounds;
                if (current || self . hovered || self . focused)
                    surface(out, b, current ? selected : field, current || self . focused);
                draw_icon(out, {b . x + 4, b . y, 22, b . height}, glyph, muted, 15);
                caption(out, {b . x + 32, b . y, b . width - 64, b . height}, self . label, self . value == L"Hidden" ? muted : text);
                };
            auto & visibility = button(
                                       list,
                                       key("outliner.visibility", row . entity),
                                       {view . width - 29, y, 26, row_height - 2},
                                       row . hidden ? L"Show " + row . name : L"Hide " + row . name,
                                       [select] { select(Action::ToggleObjectVisibility); },
                                       true,
                                       false,
                                       Role::Toggle,
                                       row . hidden ? L"Off" : L"On"
                                      );
            style_button(visibility, row . hidden ? Icon::EyeOff : Icon::Eye, false, true, true);
            tooltips[visibility . id] = visibility . label;
            }
        scrollbar(dock, "outliner.scroll", {b . width - 11, view . y, 10, view . height}, outliner_y, content);
        command(dock, {9, b . height - 34, 68, 25}, L"Add", Action::AddMenu);
        command(dock, {83, b . height - 34, 61, 25}, L"Parent", Action::ChooseParent, selection >= 0);
        command(dock, {b . width - 60, b . height - 34, 51, 25}, L"Delete", Action::DeleteObject, selection >= 0);
        }

    void Workspace::set_inspector(const scene::LevelDocument & document, int selection)
        {
        auto &       s      = *state_;
        const bool   valid  = selection >= 0 && static_cast <std::size_t>(selection) < document . objects . size();
        const auto * object = valid ? &document . objects[selection] : nullptr;
        if (s . selection != selection || (object && (!s . object || object -> id != s . object -> id)))
            {
            s . commit_edit(true);
            s . tree . focus({});
            s . tree . cancel();
            s . details_y = 0;
            if (s . page == Panel::AssetInspector)
                s . page = Panel::Inspector;
            }
        s . selection = selection;
        s . object    = object ? std::optional(*object) : std::nullopt;
        s . fields . fill({});
        const auto put      = [&s](Field field, std::wstring value) { s . fields[static_cast <unsigned>(field)] = std::move(value); };
        const auto distance = [&s](float value) { return scene::format_distance_meters(value, s . meters); };
        const auto n        = State::number;
        if (object)
            put(Field::Name, wide(object -> name));
        if (object)
            {
            s . set_transform_fields(*object);
            if (const auto & mesh = object -> components . static_mesh)
                {
                put(Field::Width, n(mesh -> scale . x));
                put(Field::Height, n(mesh -> scale . y));
                put(Field::Depth, n(mesh -> scale . z));
                }
            }
        if (const auto * light = object ? light_properties(*object) : nullptr)
            {
            put(Field::LightRed, n(light -> color . x));
            put(Field::LightGreen, n(light -> color . y));
            put(Field::LightBlue, n(light -> color . z));
            put(Field::LightIntensity, n(light -> intensity));
            put(Field::LightRange, distance(light -> range));
            put(Field::LightDirectionX, n(light -> direction . x));
            put(Field::LightDirectionY, n(light -> direction . y));
            put(Field::LightDirectionZ, n(light -> direction . z));
            put(Field::SpotInner, n(light -> inner_degrees));
            put(Field::SpotOuter, n(light -> outer_degrees));
            }
        s . request();
        }

    void Workspace::State::set_transform_fields(const scene::SceneObject & value)
        {
        const auto put = [this](Field index, std::wstring field_value)
            {
            fields[static_cast <unsigned>(index)] = std::move(field_value);
            };
        const auto transform = scene::local_transform_values(value);
        put(Field::X, scene::format_distance_meters(value . position . x, meters));
        put(Field::Y, scene::format_distance_meters(value . position . y, meters));
        put(Field::Z, scene::format_distance_meters(value . position . z, meters));
        put(Field::RotationX, number(transform . rotation_degrees . x));
        put(Field::RotationY, number(transform . rotation_degrees . y));
        put(Field::RotationZ, number(transform . rotation_degrees . z));
        put(Field::ScaleX, number(transform . scale . x));
        put(Field::ScaleY, number(transform . scale . y));
        put(Field::ScaleZ, number(transform . scale . z));
        }

    void Workspace::update_drag(const scene::SceneObject & object, bool dirty)
        {
        auto & s = *state_;
        s . set_transform_fields(object);
        if (s . dirty != dirty)
            {
            s . dirty = dirty;
            s . update_title();
            }
        s . request();
        }

    void Workspace::State::build_details(Item & root, Box b)
        {
        auto & dock        = region(root, "dock.details", Role::Panel, b, L"Details");
        auto & heading     = label(dock, "details.title", {10, 5, b . width - 22, 29}, L"Details", text, true);
        heading . on_paint = [](const Item & self, DrawList & out)
            {
            const auto b = self . bounds;
            draw_icon(out, {b . x, b . y, 18, b . height}, Icon::List, muted);
            caption(out, {b . x + 26, b . y, b . width - 26, b . height}, self . label, text, true);
            };
        if (native_assets . find(active_asset))
            {
            style_button(
                         button(
                                dock,
                                "details.show_asset",
                                {b . width - 93, 6, 81, 25},
                                L"Asset",
                                [this] { inspect_asset(active_asset); }
                               ),
                         Icon::Box,
                         false,
                         false,
                         true
                        );
            }
        if (selection == no_selection)
            {
            label(dock, "details.empty", {12, 42, b . width - 24, 27}, L"Select an object to inspect it.", muted);
            return;
            }
        const auto entity = object ? object -> id : 0;
        const bool mesh = object && object -> components . static_mesh . has_value();
        const auto kind = object ? light_kind(*object) : std::nullopt;
        const auto * light = object ? light_properties(*object) : nullptr;
        const bool directional = kind == scene::LightKind::Directional;
        const bool local_light = kind && !directional;
        const bool spot = kind == scene::LightKind::Spot;
        constexpr float row = 28;
        constexpr float disclosure = 33;
        constexpr float identity = 32;
        const auto light_rows = 2 + int(local_light) + int(light != nullptr) + int(directional || spot) + 2 * int(spot);
        constexpr float transform_header = 18;
        const std::array <float, 3> body{transform_header + 3 * row, row, row * light_rows};
        const auto section_height = [&](unsigned section) { return disclosure + (sections[section] ? body[section] : 0.0f); };
        const auto * mesh_record = object && object -> components . static_mesh ?
                                       native_assets . find(object -> components . static_mesh -> mesh) :
                                       nullptr;
        const auto * asset_mesh   = mesh_record ? mesh_record -> get <assets::StaticMeshAsset>() : nullptr;
        const float  slots_height = asset_mesh ?
                                        row * static_cast <float>(asset_mesh -> slots . size() + 1 + scene::static_mesh_properties . size())
                                        + 6 :
                                        0;
        const float components_height = object ? entity_components_height(*object) : 0;
        float       extent            = identity + section_height(0) + components_height + slots_height;
        if (mesh)
            extent += section_height(1);
        if (light)
            extent += section_height(2);
        const Box   view{10, 42, b . width - 22, std::max(0.0f, b . height - 48)};
        auto &      list           = scroll(dock, "details.properties", view, L"Properties", details_y, extent);
        const float w              = view . width - 8;
        float       y              = -details_y;
        const auto  tag            = entity_kind_name(*object);
        const auto  property_field = [&](Field id, Box b, std::wstring title = {})
            {
            const auto index = static_cast <unsigned>(id);
            if (title . empty())
                title = field_names[index];
            edit_field(
                       list,
                       key("details.field", index),
                       b,
                       std::move(title),
                       fields[index],
                       [this, entity, index](std::wstring value)
                           {
                           send_asset(
                                      {
                                      .action   = AssetAction::SetEntityProperty,
                                      .property = std::string(field_properties[index]),
                                      .value    = std::move(value),
                                      .entity   = entity
                                      }
                                     );
                           }
                      );
            };
        if (object)
            {
            const float tag_width = std::clamp(TextLine(tag, 24) . width() + 14.0f, 48.0f, w * .50f);
            property_field(Field::Name, {1, y, w - tag_width - 7, 25});
            auto & type_label     = label(list, "details.kind", {w - tag_width, y, tag_width, 25}, tag, muted);
            type_label . on_paint = [](const Item & self, DrawList & out)
                {
                const auto b = self . bounds;
                surface(out, b, header, true);
                caption(out, {b . x + 7, b . y, b . width - 13, b . height}, self . label, muted);
                };
            }
        else
            {
            label(list, "details.kind", {4, y, w - 6, 24}, tag, muted);
            }
        y                  += identity;
        const auto section = [&](unsigned index, std::wstring title)
            {
            auto card       = node("", Role::None, {0, y, w, section_height(index) - 4});
            card . on_paint = [](const Item & self, DrawList & out) { surface(out, self . bounds, header, true); };
            list . add(std::move(card));
            auto & widget = button(
                                   list,
                                   key("details.disclosure", index),
                                   {2, y + 2, w - 4, 25},
                                   std::move(title),
                                   [this, index]
                                       {
                                       sections[index] = !sections[index];
                                       request();
                                       },
                                   true,
                                   false,
                                   Role::Toggle,
                                   sections[index] ? L"Expanded" : L"Collapsed"
                                  );
            widget . on_paint = [open = sections[index]](const Item & self, DrawList & out)
                {
                const auto b = self . bounds;
                surface(out, b, self . hovered || self . focused ? selected : field, self . focused);
                draw_icon(out, {b . x + 2, b . y, 22, b . height}, open ? Icon::ChevronDown : Icon::ChevronRight, text, 12);
                caption(out, {b . x + 25, b . y, b . width - 31, b . height}, self . label, text, true);
                };
            widget . actions . push_back(ui::Action::Expand);
            widget . actions . push_back(ui::Action::Collapse);
            const auto normal  = widget . on_action;
            widget . on_action = [this, index, normal](Item & self, ui::Action action, std::wstring_view value)
                {
                if (action == ui::Action::Expand || action == ui::Action::Collapse)
                    {
                    sections[index] = action == ui::Action::Expand;
                    request();
                    return true;
                    }
                return normal(self, action, value);
                };
            y += disclosure;
            return sections[index];
            };
        const auto three_fields = [&](std::array <Field, 3> ids, std::wstring_view prefix, bool third = true)
            {
            const auto       third_width = (w - 12) / 3;
            const std::array axes{L"X", L"Y", L"Z"};
            for (unsigned i = 0; i < (third ? 3U : 2U); ++i)
                {
                property_field(ids[i], {3 + i * third_width, y, third_width - 4, 24}, std::wstring(prefix) + L" " + axes[i]);
                }
            y += row;
            };
        if (section(0, object -> parent != 0 ? L"Local transform" : L"Transform"))
            {
            const std::array axes{L"X", L"Y", L"Z"};
            const auto       labels_width = std::min(77.f, .32f * w);
            const auto       column       = (w - labels_width - 3) / 3;
            for (unsigned i = 0; i < axes . size(); ++i)
                {
                label(
                      list,
                      key("transform.axis", i),
                      {labels_width + i * column + 6, y, column - 6, transform_header},
                      axes[i],
                      muted
                     );
                }
            y                        += transform_header;
            const auto transform_row = [&](std::wstring name, std::array <Field, 3> ids)
                {
                label(list, key("transform.row", static_cast <unsigned>(ids[0])), {3, y, labels_width - 4, 24}, name, muted);
                for (unsigned i = 0; i < axes . size(); ++i)
                    {
                    property_field(ids[i], {labels_width + i * column, y, column - 4, 24}, name + L" " + axes[i]);
                    }
                y += row;
                };
            transform_row(L"Position", {Field::X, Field::Y, Field::Z});
            transform_row(L"Rotation (°)", {Field::RotationX, Field::RotationY, Field::RotationZ});
            transform_row(L"Scale", {Field::ScaleX, Field::ScaleY, Field::ScaleZ});
            }
        if (object)
            {
            build_entity_components(list, {1, y, w - 2, components_height}, *object);
            y += components_height;
            }
        if (asset_mesh)
            {
            build_mesh_slots(list, {1, y, w - 2, slots_height}, *object);
            y += slots_height;
            }
        if (mesh && section(1, L"Mesh-local scale"))
            {
            three_fields({Field::Width, Field::Height, Field::Depth}, L"Mesh scale");
            }
        if (light && section(2, L"Lighting"))
            {
            const auto light_row = [&](Field id, std::wstring title)
                {
                label(list, key("light.label", static_cast <unsigned>(id)), {3, y, w * .56f, 25}, title);
                property_field(id, {w * .57f, y, w * .42f, 25}, title);
                y += row;
                };
            three_fields({Field::LightRed, Field::LightGreen, Field::LightBlue}, L"Color");
            light_row(Field::LightIntensity, directional ? L"Intensity (lx)" : L"Intensity (cd)");
            if (local_light)
                light_row(Field::LightRange, L"Range");
            if (light)
                {
                button(
                       list,
                       "details.light.shadows",
                       {0, y, w, 25},
                       light -> shadows ? L"Cast shadows  On" : L"Cast shadows  Off",
                       [this, entity, casts_shadows = light -> shadows]
                           {
                           send_asset(
                                      {
                                      .action   = AssetAction::SetEntityProperty,
                                      .property = "light.casts_shadows",
                                      .value    = casts_shadows ? L"false" : L"true",
                                      .entity   = entity
                                      }
                                     );
                           }
                      );
                y += row;
                }
            if (directional || spot)
                three_fields({Field::LightDirectionX, Field::LightDirectionY, Field::LightDirectionZ}, L"Direction");
            if (spot)
                {
                light_row(Field::SpotInner, L"Inner cone (\u00b0)");
                light_row(Field::SpotOuter, L"Outer cone (\u00b0)");
                }
            }
        scrollbar(dock, "details.scroll", {b . width - 12, view . y, 10, view . height}, details_y, std::max(extent, y + details_y));
        }


    void Workspace::set_assets_busy(bool busy)
        {
        state_ -> assets_busy = busy;
        state_ -> request();
        }

    void Workspace::State::build_content(Item & root, Box b)
        {
        build_native_assets(root, b);
        }

    void Workspace::State::refresh_log()
        {
        const auto new_history = core::read_log_history(log_sequence);
        if (new_history)
            {
            logs = std::move(new_history -> records);
            std::erase_if(logs, [this](const core::LogRecord & record) { return record . sequence <= log_clear_through; });
            log_sequence = new_history -> sequence;
            }
        else
            {
            return;
            }
        visible_logs . clear();
        for (std::size_t i = 0; i < logs . size(); ++i)
            {
            const auto & r = logs[i];
            if ((severity == All || static_cast <unsigned>(severity) == static_cast <unsigned>(r . level) + 1) &&
                (log_subsystem . empty() || wide(r . subsystem) == log_subsystem) &&
                (matches(wide(r . message), log_search) || matches(wide(r . subsystem), log_search)))
                {
                visible_logs . push_back(i);
                }
            }
        if (pin_log)
            log_y = static_cast <float>(visible_logs . size()) * 23;
        if (std::ranges::none_of(visible_logs, [this](auto i) { return logs[i] . sequence == log_selected; }))
            log_selected = 0;
        request();
        }

    void Workspace::State::copy_log()
        {
        const auto record = std::ranges::find(logs, log_selected, &core::LogRecord::sequence);
        if (record == logs . end())
            return;
        const auto time = std::chrono::floor <std::chrono::milliseconds>(record -> time);
        const auto contents = std::format(
                                          L"{:%T}Z [{}] [{}] {}",
                                          time,
                                          level_label(record -> level),
                                          wide(record -> subsystem),
                                          wide(record -> message)
                                         );
        if (!write_clipboard(contents))
            {
            status = L"Could not copy the log entry.";
            request();
            }
        }

    void Workspace::State::build_log(Item & root, Box b)
        {
        auto &     dock   = region(root, "dock.log", Role::Panel, b, L"Output Log");
        const auto update = [this]
            {
            log_sequence = 0;
            refresh_log();
            request();
            };
        button(
               dock,
               "log.severity",
               {8, 7, 103, 25},
               severity == All ? L"All severity" : level_label(static_cast <core::LogLevel>(severity - 1)),
               [this, b, update]
                   {
                   std::vector <MenuItem> items;
                   for (unsigned i = 0; i <= static_cast <unsigned>(Error); ++i)
                       {
                       items . push_back(
                                         {
                                         key("log.severity", i),
                                         i == 0 ? L"All severity" : level_label(static_cast <core::LogLevel>(i - 1)),
                                         [this, update, i]
                                             {
                                             severity = static_cast <LogLevel>(i);
                                             update();
                                             }
                                         }
                                        );
                       }
                   open_menu("menu.log.severity", {b . x + 8, b . y + 7, 103, 25}, std::move(items));
                   }
              );
        button(
               dock,
               "log.subsystem",
               {116, 7, 119, 25},
               log_subsystem . empty() ? L"All subsystems" : log_subsystem,
               [this, b, update]
                   {
                   std::vector <std::wstring> values;
                   for (const auto & r : logs)
                       values . push_back(wide(r . subsystem));
                   std::ranges::sort(values);
                   values . erase(std::unique(values . begin(), values . end()), values . end());
                   std::vector <MenuItem> items{
                           {
                           "log.subsystem.all",
                           L"All subsystems",
                           [this, update]
                               {
                               log_subsystem . clear();
                               update();
                               }
                           }
                           };
                   for (std::size_t i = 0; i < values . size(); ++i)
                       {
                       items . push_back(
                                         {
                                         key("log.subsystem", i),
                                         values[i],
                                         [this, id = values[i], update]
                                             {
                                             log_subsystem = id;
                                             update();
                                             }
                                         }
                                        );
                       }
                   open_menu("menu.log.subsystem", {b . x + 116, b . y + 7, 119, 25}, std::move(items));
                   }
              );
        edit_field(
                   dock,
                   "log.search",
                   {242, 7, b . width - 440, 25},
                   L"Find in log",
                   log_search,
                   [this, update](std::wstring value)
                       {
                       log_search = std::move(value);
                       update();
                       },
                   true,
                   true
                  );
        button(
               dock,
               "log.follow",
               {b . width - 192, 7, 64, 25},
               L"Follow",
               [this]
                   {
                   pin_log = !pin_log;
                   if (pin_log)
                       log_y = static_cast <float>(visible_logs . size()) * 23;
                   request();
                   },
               true,
               pin_log,
               Role::Toggle
              );
        button(dock, "log.copy", {b . width - 122, 7, 52, 25}, L"Copy", [this] { copy_log(); }, log_selected != 0);
        button(
               dock,
               "log.clear",
               {b . width - 65, 7, 54, 25},
               L"Clear",
               [this]
                   {
                   log_clear_through = log_sequence;
                   log_selected      = 0;
                   logs . clear();
                   visible_logs . clear();
                   request();
                   },
               !visible_logs . empty()
              );
        label(dock, "log.columns", {13, 35, b . width - 26, 21}, L"Time (UTC)     Severity      Subsystem       Message", muted);
        const Box       bounds{8, 56, b . width - 21, std::max(0.0f, b . height - 63)};
        constexpr float row     = 23;
        const float     content = static_cast <float>(visible_logs . size()) * row;
        auto &          list    = scroll(dock, "log.records", bounds, L"Engine log records", log_y, content);
        auto            handler = list . on_input;
        list . on_input         = [this, handler = std::move(handler)](Item & self, const InputEvent & event)
            {
            if (event . type == InputType::Wheel)
                pin_log = false;
            return handler(self, event);
            };
        if (visible_logs . empty())
            label(list, "log.empty", {5, 1, bounds . width - 10, row}, L"No matching messages", muted);
        const auto range = visible_items(visible_logs . size(), row, log_y, bounds . height);
        for (std::size_t i = range . begin; i < range . end; ++i)
            {
            const auto & record = logs[visible_logs[i]];
            const auto   color  = record . level == core::LogLevel::Error ?
                                      rgb(0xe78284) :
                                      record . level == core::LogLevel::Warning ?
                                          warning :
                                          record . level == core::LogLevel::Info ?
                                              live :
                                              muted;
            const auto sequence = record . sequence;
            auto &     line     = button(
                                         list,
                                         key("log.record", sequence),
                                         {4, i * row - log_y, bounds . width - 8, row},
                                         log_line(record),
                                         [this, sequence]
                                             {
                                             log_selected = sequence;
                                             request();
                                             },
                                         true,
                                         sequence == log_selected,
                                         Role::TreeItem
                                        );
            auto dispatch   = line . on_input;
            line . on_input = [this, sequence, dispatch = std::move(dispatch)](Item & self, const InputEvent & event)
                {
                if (event . type == InputType::KeyDown && event . control && event . key == 'C')
                    {
                    log_selected = sequence;
                    copy_log();
                    request();
                    return InputReply::Handled;
                    }
                return dispatch(self, event);
                };
            line . on_paint = [color, active = sequence == log_selected](const Item & self, DrawList & out)
                {
                if (active || self . hovered)
                    surface(out, self . bounds, selected, self . focused);
                caption(out, self . bounds, self . label, color);
                };
            }
        scrollbar(dock, "log.scroll", {b . width - 12, bounds . y, 10, bounds . height}, log_y, content);
        }

    void Workspace::State::build_diagnostics(Item & root, Box b)
        {
        auto & dock = region(root, "dock.diagnostics", Role::Panel, b, L"Render diagnostics");
        label(dock, "diagnostics.title", {12, 6, b . width - 24, 24}, L"GPU pass timings", text, true);
        label(dock, "diagnostics.provider", {12, 33, b . width - 24, 24}, L"Provider: " + provider, muted);
        std::vector <unsigned> measured;
        for (unsigned i = 0; i < timings . available . size(); ++i)
            if (timings . available[i])
                measured . push_back(i);
        if (measured . empty())
            {
            label(dock, "diagnostics.empty", {12, 61, b . width - 24, 25}, L"Waiting for a completed render frame", muted);
            return;
            }
        const auto rows    = static_cast <unsigned>(std::max(1.0f, std::floor((b . height - 65) / 23)));
        const auto columns = static_cast <float>((measured . size() + rows - 1) / rows);
        const auto w       = (b . width - 24) / columns;
        for (unsigned i = 0; i < measured . size(); ++i)
            {
            const auto stage = measured[i];
            const auto x     = 12 + (i / rows) * w;
            const auto y     = 60 + (i % rows) * 23.0f;
            const auto ms    = timings . milliseconds[stage];
            label(dock, key("diagnostics.pass", stage), {x, y, w - 75, 23}, stage_names[stage]);
            label(dock, key("diagnostics.time", stage), {x + w - 73, y, 72, 23}, std::format(L"{:.2f} ms", ms), live);
            auto bar       = node(key("diagnostics.bar", stage), Role::None, {x, y + 22, w - 8, 1});
            bar . on_paint = [this, stage](const Item & self, DrawList & out)
                {
                const auto maximum = std::max(0.001, *std::ranges::max_element(timings . milliseconds));
                auto       fill    = self . bounds;
                fill . width       *= static_cast <float>(timings . milliseconds[stage] / maximum);
                surface(out, fill, accent);
                };
            dock . add(std::move(bar));
            }
        }

    void Workspace::State::render_setting_row(
            Item &                                             list,
            std::string                                        id,
            float                                              y,
            float                                              w,
            std::size_t                                        index,
            const scene::EffectiveRenderSettings &             settings,
            bool                                               overridden,
            std::function <void(std::optional <std::wstring>)> commit
            )
        {
        const auto & definition = scene::render_setting_schema()[index];
        const auto   scalar     = scene::render_setting_value(settings . values, index);
        const auto   title      = wide(definition . label) + (definition . unit . empty() ? L"" : L" (" + wide(definition . unit) + L")");
        const auto   value      = std::visit(
                                             [](auto value) -> std::wstring
                                                 {
                                                 if constexpr (std::is_same_v <decltype(value), bool>)
                                                     return value ? L"true" : L"false";
                                                 else
                                                     return std::format(L"{}", value);
                                                 },
                                             scalar
                                            );
        constexpr float value_width = 112;
        const Box       control{w - value_width, y, value_width, 26};
        label(list, id + ".label", {4, y, w - value_width - 9, 26}, title);
        tooltips[id + ".label"] = wide(definition . description);
        if (const auto * toggle = std::get_if <bool>(&scalar))
            {
            button(
                   list,
                   id + ".value",
                   control,
                   title,
                   [commit, on = *toggle] { commit(on ? L"false" : L"true"); },
                   true,
                   false,
                   Role::Toggle,
                   *toggle ? L"On" : L"Off"
                  );
            }
        else if (definition . key == "shadow_technique")
            {
            const auto technique = std::get <unsigned>(scalar);
            auto &     picker    = button(
                                         list,
                                         id + ".value",
                                         control,
                                         renderer::techniques[technique] . label,
                                         [this, id, commit]
                                             {
                                             const auto * widget = tree . find(id + ".value");
                                             if (!widget)
                                                 return;
                                             std::vector <MenuItem> choices;
                                             for (std::size_t i = 0; i < renderer::techniques . size(); ++i)
                                                 {
                                                 choices . push_back(
                                                                     {
                                                                     id + ".technique." + std::to_string(i),
                                                                     renderer::techniques[i] . label,
                                                                     [commit, i] { commit(std::to_wstring(i)); }
                                                                     }
                                                                    );
                                                 }
                                             open_menu("menu.render.technique", widget -> bounds, std::move(choices));
                                             }
                                        );
            style_button(picker, Icon::None, false, false, false, true);
            }
        else
            {
            const auto display = definition . unit == "m" ? scene::format_distance_meters(std::get <float>(scalar), meters) : value;
            edit_field(
                       list,
                       id + ".value",
                       control,
                       title,
                       display,
                       [commit](std::wstring input) { commit(std::move(input)); }
                      );
            }
        constexpr std::array scopes{L"Engine default", L"Project default", L"Quality profile", L"Level override"};
        const auto           scope             = scopes[static_cast <unsigned>(settings . scopes[index])];
        const auto           viewport_override = definition . key == "ambient_occlusion" && id . starts_with("level.render.") &&
                                                 std::get <bool>(scalar) != frame . ambient_occlusion;
        const auto source = std::wstring(scope) + (viewport_override ? L" · Viewport off" : L"");
        label(list, id + ".scope", {4, y + 27, w - 83, 20}, source, overridden ? accent : muted);
        button(
               list,
               id + ".override",
               {w - 76, y + 27, 76, 21},
               overridden ? L"Reset" : L"Override",
               [commit, overridden, value] { commit(overridden ? std::nullopt : std::optional(value)); }
              );
        }

    void Workspace::State::build_settings(Item & root, Box b)
        {
        using enum RenderParameter;
        auto & dock = region(root, "dock.settings", Role::Panel, b, L"Level settings");
        command(dock, {10, 7, 103, 26}, L"\u2039 Details", Action::Inspector);
        label(dock, "scene.settings.title", {121, 7, b . width - 130, 26}, L"Level settings", text, true);
        button(
               dock,
               "scene.settings.category",
               {10, 42, b . width - 20, 27},
               category_names[static_cast <unsigned>(category)],
               [this, b]
                   {
                   std::vector <MenuItem> items;
                   for (unsigned i = 0; i < category_names . size(); ++i)
                       {
                       items . push_back(
                                         {
                                         key("settings.category", i),
                                         category_names[i],
                                         [this, i]
                                             {
                                             category  = static_cast <Category>(i);
                                             details_y = 0;
                                             request();
                                             }
                                         }
                                        );
                       }
                   open_menu("menu.settings.category", {b . x + 10, b . y + 42, b . width - 20, 27}, std::move(items));
                   }
              );
        constexpr float render_row = 54, component_row = 36;
        const auto &    schema     = scene::render_setting_schema();
        const auto      group      = static_cast <unsigned>(category);
        const auto      count      = std::ranges::count_if(
                                                           schema,
                                                           [group](const auto & setting)
                                                               {
                                                               return static_cast <unsigned>(setting . group) == group;
                                                               }
                                                          );
        const Box  bounds{10, 80, b . width - 22, std::max(0.0f, b . height - 118)};
        const auto extent = render_row * static_cast <float>(count) +
                            (category == Category::Lighting ? 4 * component_row : category == Category::Camera ? 3 * component_row : 0);
        auto &     list = scroll(dock, "scene.settings.properties", bounds, L"Level rendering properties", details_y, extent);
        const auto w    = bounds . width - 8;
        float      y    = -details_y;
        for (std::size_t i = 0; i < schema . size(); ++i)
            {
            if (static_cast <unsigned>(schema[i] . group) != group)
                continue;
            render_setting_row(
                               list,
                               "level.render." + std::string(schema[i] . key),
                               y,
                               w,
                               i,
                               authored_render,
                               authored_render . scopes[i] == scene::RenderSettingScope::Level,
                               [this, i](std::optional <std::wstring> value)
                                   {
                                   const auto action = value ? Action::EditLevelSetting : Action::ResetLevelSetting;
                                   send({action, static_cast <int>(i), value ? std::move(*value) : std::wstring{}}, true);
                                   }
                              );
            y += render_row;
            }
        const auto param = [&](RenderParameter id, std::wstring title, float value, bool units = false, bool enabled = true)
            {
            const auto index = static_cast <unsigned>(id);
            label(list, key("setting.label", index), {4, y, w - 103, 28}, title);
            edit_field(
                       list,
                       key("settings.value", index),
                       {w - 99, y, 98, 27},
                       std::move(title),
                       units ? scene::format_distance_meters(value, meters) : number(value),
                       [this, index](std::wstring value)
                           {
                           send({Action::CommitRenderParameter, static_cast <int>(index), std::move(value)}, true);
                           },
                       enabled
                      );
            y += component_row;
            };
        if (category == Category::Lighting)
            {
            const auto * environment_record = native_assets . find(environment . texture);
            const bool   has_environment    = static_cast <bool>(environment . texture);
            label(
                  list,
                  "settings.environment",
                  {4, y, w - 8, 28},
                  environment_record ? wide(environment_record -> name) : L"HDR environment",
                  muted
                 );
            y += component_row;
            command(list, {0, y, w - 79, 28}, L"Choose HDR\u2026", Action::ChooseEnvironment);
            command(list, {w - 74, y, 74, 28}, L"Clear HDR", Action::ClearEnvironment, has_environment);
            y += component_row;
            param(EnvironmentStrength, L"HDR scale (cd/m\u00b2)", environment . strength, false, has_environment);
            param(EnvironmentYaw, L"HDR yaw (\u00b0)", environment . yaw_degrees, false, has_environment);
            }
        else if (category == Category::Camera)
            {
            param(CameraNear, L"Near clip", authored_camera . near_distance_m, true);
            param(CameraFar, L"Far clip", authored_camera . far_distance_m, true);
            command(list, {0, y, w, 28}, L"Set level camera from viewport", Action::UseCamera);
            }
        scrollbar(dock, "scene.settings.scroll", {b . width - 12, bounds . y, 10, bounds . height}, details_y, extent);
        command(
                dock,
                {10, b . height - 31, b . width - 20, 24},
                L"Reset render overrides",
                Action::ResetSettings,
                std::ranges::contains(authored_render . scopes, scene::RenderSettingScope::Level)
               );
        }

    void Workspace::show_prompt(
            std::wstring                   title,
            std::wstring                   message,
            std::function <void(unsigned)> respond,
            std::wstring                   accept,
            std::wstring                   alternate
            )
        {
        auto & s = *state_;
        s . commit_edit(true);
        s . tree . cancel();
        s . tree . focus({});
        s . close_menu();
        auto & modal             = s . modal . emplace();
        modal . title            = std::move(title);
        modal . message          = std::move(message);
        modal . accept_button    = std::move(accept);
        modal . alternate_button = std::move(alternate);
        modal . respond          = std::move(respond);
        s . request();
        }

    void Workspace::show_preferences(EditorPreferences value, std::function <void(EditorPreferences)> apply)
        {
        auto & s = *state_;
        s . commit_edit(false);
        s . tree . cancel();
        s . tree . focus({});
        s . close_menu();
        auto & modal  = s . modal . emplace();
        modal . title = L"Editor preferences";
        modal . draft = value;
        modal . apply = std::move(apply);
        s . request();
        }

    void Workspace::show_engine_preferences()
        {
        auto & s = *state_;
        s . commit_edit(false);
        s . tree . cancel();
        s . tree . focus({});
        s . close_menu();
        auto & modal      = s . modal . emplace();
        modal . title     = L"Engine preferences";
        const auto loaded = assets::load_derived_data_preferences();
        auto &     form   = modal . cache_preferences . emplace();
        form . draft      = loaded . preferences;
        form . budget     = budget_value(form . draft . budget_bytes);
        form . used_bytes = assets::derived_data_usage(assets::derived_data_options());
        if (!loaded . diagnostic . empty())
            modal . message = wide("Using default settings. " + loaded . diagnostic);
        s . request();
        }

    void Workspace::show_project_settings(
            scene::ProjectRenderSettings                       value,
            std::function <void(scene::ProjectRenderSettings)> apply
            )
        {
        auto & s = *state_;
        s . commit_edit(false);
        s . tree . cancel();
        s . tree . focus({});
        s . close_menu();
        auto & modal  = s . modal . emplace();
        modal . title = L"Project settings";
        modal . project_settings . emplace(Workspace::State::ProjectSettingsForm{std::move(value), std::move(apply)});
        s . request();
        }

    void Workspace::show_color_picker(DirectX::XMFLOAT3 value, std::function <void(DirectX::XMFLOAT3)> apply)
        {
        auto & s = *state_;
        s . commit_edit(false);
        s . tree . cancel();
        s . tree . focus({});
        s . close_menu();
        auto & modal        = s . modal . emplace();
        modal . title       = L"Material color";
        modal . color       = value;
        modal . apply_color = std::move(apply);
        s . request();
        }

    void Workspace::State::finish_modal(unsigned choice)
        {
        if (!modal)
            return;
        commit_edit(choice != 0);
        if (choice == 0 && modal -> cache_preferences)
            {
            try
                {
                auto &       form   = *modal -> cache_preferences;
                const auto & budget = assets::derived_data_setting_schema() . back();
                assets::set_derived_data_setting(form . draft, budget, read_budget(form . budget, form . draft . budget_bytes));
                auto effective = assets::effective_derived_data_options(form . draft);
                if (!form . draft . directory . empty() && !assets::derived_data_directory_override() &&
                    !assets::derived_data_directory_usable(effective))
                    {
                    throw std::invalid_argument("Choose an available directory for the cache.");
                    }
                assets::save_derived_data_preferences(form . draft);
                assets::set_derived_data_options(std::move(effective));
                }
            catch (const std::exception & error)
                {
                modal -> error = wide(error . what());
                request();
                return;
                }
            }
        else if (choice == 0 && !modal -> error . empty())
            {
            return;
            }
        tree . focus({});
        close_menu();
        auto finished = std::exchange(modal, std::nullopt);
        request();
        if (finished -> respond)
            finished -> respond(choice);
        else if (choice == 0 && finished -> apply)
            finished -> apply(finished -> draft);
        else if (choice == 0 && finished -> apply_color)
            finished -> apply_color(finished -> color);
        else if (choice == 0 && finished -> apply_text)
            finished -> apply_text(std::move(finished -> entry));
        else if (choice == 0 && finished -> project_settings)
            {
            auto & form = *finished -> project_settings;
            form . apply(std::move(form . draft));
            }
        }

    void Workspace::State::build_cache_preferences(Item & dialog, float w)
        {
        auto &       form                         = *modal -> cache_preferences;
        const auto & [enabled, directory, budget] = assets::derived_data_setting_schema();
        const auto   effective                    = assets::derived_data_options();
        const bool   usable                       = assets::derived_data_directory_usable(effective);
        const bool   overridden                   = assets::derived_data_directory_override() . has_value();
        label(dialog, "ddc.category", {16, 45, w - 32, 24}, L"Derived Data Cache", text, true);
        button(
               dialog,
               "ddc.enabled",
               {16, 76, w - 32, 27},
               wide(enabled . label),
               [this, setting = &enabled]
                   {
                   auto & draft = modal -> cache_preferences -> draft;
                   assets::set_derived_data_setting(draft, *setting, !draft . enabled);
                   request();
                   },
               true,
               false,
               Role::Toggle,
               form . draft . enabled ? L"On" : L"Off"
              );
        tooltips["ddc.enabled"] = wide(enabled . description);

        label(dialog, "ddc.budget.label", {17, 111, w - 145, 27}, wide(budget . label) + L" (GiB)");
        tooltips["ddc.budget.label"] = wide(budget . description);
        edit_field(
                   dialog,
                   "ddc.budget",
                   {w - 120, 111, 104, 27},
                   L"Disk budget in GiB",
                   form . budget,
                   [this](std::wstring value)
                       {
                       modal -> cache_preferences -> budget = std::move(value);
                       modal -> error . clear();
                       request();
                       }
                  );
        label(
              dialog,
              "ddc.directory.label",
              {17, 145, w - 34, 20},
              overridden ? L"Cache location set by TAJSENGINE_DERIVED_DATA" : wide(directory . label) + L" (blank uses the default)"
             );
        tooltips["ddc.directory.label"] = wide(directory . description);
        if (overridden)
            {
            label(dialog, "ddc.directory.override", {17, 167, w - 34, 27}, effective . directory . wstring(), muted);
            tooltips["ddc.directory.override"] = effective . directory . wstring();
            }
        else
            {
            edit_field(
                       dialog,
                       "ddc.directory",
                       {16, 167, w - 32, 27},
                       L"Cache location",
                       form . draft . directory . wstring(),
                       [this](std::wstring value)
                           {
                           modal -> cache_preferences -> draft . directory = std::filesystem::path(std::move(value));
                           modal -> error . clear();
                           request();
                           }
                      );
            }

        const auto details = !usable ?
                                 L"Cache location unavailable" :
                                 (effective . enabled ? L"Enabled · " : L"Disabled · ") + cache_size(form . used_bytes) +
                                 L" used of " + cache_size(effective . budget_bytes);
        label(dialog, "ddc.usage", {17, 201, w - 34, 22}, details, usable ? text : warning);
        if (!overridden)
            {
            const auto location = effective . directory . empty() ? L"No cache location" : effective . directory . wstring();
            label(dialog, "ddc.effective_directory", {17, 225, w - 34, 22}, location, muted);
            tooltips["ddc.effective_directory"] = location;
            }
        label(dialog, "ddc.eviction", {17, 248, w - 34, 22}, L"Least recently used products are evicted over budget.", muted);

        button(
               dialog,
               "ddc.clear",
               {16, 279, 110, 27},
               L"Clear cache",
               [this]
                   {
                   auto &     form    = *modal -> cache_preferences;
                   const auto current = assets::derived_data_options();
                   const auto removed = assets::clear_derived_data(current);
                   form . used_bytes  = assets::derived_data_usage(current);
                   form . status      = removed ?
                                            L"Removed " + cache_size(removed) :
                                            form . used_bytes == 0 ?
                                                L"Cache is empty" :
                                                L"Cache is busy or could not be cleared";
                   request();
                   },
               usable
              );
        button(
               dialog,
               "ddc.refresh",
               {133, 279, 115, 27},
               L"Refresh usage",
               [this]
                   {
                   modal -> cache_preferences -> used_bytes = assets::derived_data_usage(assets::derived_data_options());
                   modal -> cache_preferences -> status . clear();
                   request();
                   },
               usable
              );
        button(
               dialog,
               "ddc.reset",
               {255, 279, 136, 27},
               L"Reset to defaults",
               [this]
                   {
                   commit_edit(true);
                   auto & form = *modal -> cache_preferences;
                   for (const auto & setting : assets::derived_data_setting_schema())
                       {
                       assets::set_derived_data_setting(form . draft, setting, std::nullopt);
                       }
                   form . budget = budget_value(form . draft . budget_bytes);
                   modal -> error . clear();
                   request();
                   }
              );
        const auto & cache_message = form . status . empty() ? modal -> message : form . status;
        label(dialog, "ddc.status", {17, 309, w - 34, 23}, cache_message, form . status . empty() ? warning : muted);
        tooltips["ddc.status"] = cache_message;
        }

    void Workspace::State::build_project_settings(Item & dialog, float w, float h)
        {
        auto &     form         = *modal -> project_settings;
        const bool quality      = !form . layer . empty();
        const bool active       = form . layer == form . draft . selected_profile;
        const auto active_label = form . draft . selected_profile . empty() ?
                                      L"Active layer · Project defaults" :
                                      L"Active profile · " + wide(form . draft . selected_profile);
        label(dialog, "project.settings.active_layer", {16, 43, w - 34, 21}, active_label, muted);

        auto & layer_picker = button(
                                     dialog,
                                     "project.settings.layer",
                                     {16, 69, w - 153, 29},
                                     quality ? wide(form . layer) : L"Project defaults",
                                     [this]
                                         {
                                         const auto * anchor = tree . find("project.settings.layer");
                                         if (!anchor)
                                             return;
                                         const auto select = [this](std::string layer)
                                             {
                                             auto & form         = *modal -> project_settings;
                                             form . layer        = std::move(layer);
                                             form . profile_name = wide(form . layer);
                                             form . scroll_y     = 0;
                                             modal -> error . clear();
                                             request();
                                             };
                                         std::vector <MenuItem> layers{
                                                 {"project.settings.layer.default", L"Project defaults", [select] { select({}); }}
                                                 };
                                         for (const auto & [name, values] : modal -> project_settings -> draft . profiles)
                                             {
                                             static_cast <void>(values);
                                             layers . push_back(
                                                                {
                                                                key("project.settings.layer.profile", layers . size()),
                                                                wide(name),
                                                                [select, name] { select(name); }
                                                                }
                                                               );
                                             }
                                         open_menu("menu.project.settings.layer", anchor -> bounds, std::move(layers));
                                         }
                                    );
        style_button(layer_picker, Icon::None, false, false, false, true);
        button(
               dialog,
               "project.settings.activate",
               {w - 126, 69, 110, 29},
               active ? L"Active" : quality ? L"Use profile" : L"Use defaults",
               [this]
                   {
                   auto & form                     = *modal -> project_settings;
                   form . draft . selected_profile = form . layer;
                   request();
                   },
               !active
              );

        edit_field(
                   dialog,
                   "project.settings.profile_name",
                   {16, 108, w - 259, 27},
                   L"Quality profile name",
                   form . profile_name,
                   [this](std::wstring name)
                       {
                       modal -> project_settings -> profile_name = std::move(name);
                       modal -> error . clear();
                       request();
                       }
                  );
        const auto save_profile = [this](bool rename)
            {
            auto &     form = *modal -> project_settings;
            const auto name = utf8(form . profile_name);
            try
                {
                auto       candidate = form . draft;
                const auto existing  = candidate . profiles . find(form . layer);
                if (rename && name == form . layer)
                    return;
                const auto layer = rename ? existing -> second : scene::RenderSettingsLayer{};
                if (!candidate . profiles . emplace(name, layer) . second)
                    {
                    throw std::invalid_argument("A quality profile already uses that name.");
                    }
                if (rename)
                    {
                    if (candidate . selected_profile == form . layer)
                        candidate . selected_profile = name;
                    candidate . profiles . erase(existing);
                    }
                scene::validate_project_render_settings(candidate);
                form . draft    = std::move(candidate);
                form . layer    = name;
                form . scroll_y = 0;
                modal -> error . clear();
                }
            catch (const std::exception & error)
                {
                modal -> error = wide(error . what());
                }
            request();
            };
        button(dialog, "project.settings.add_profile", {w - 235, 108, 62, 27}, L"New", [save_profile] { save_profile(false); });
        button(
               dialog,
               "project.settings.rename_profile",
               {w - 166, 108, 73, 27},
               L"Rename",
               [save_profile] { save_profile(true); },
               quality
              );
        button(
               dialog,
               "project.settings.remove_profile",
               {w - 86, 108, 70, 27},
               L"Remove",
               [this]
                   {
                   auto & form = *modal -> project_settings;
                   if (form . draft . selected_profile == form . layer)
                       form . draft . selected_profile . clear();
                   form . draft . profiles . erase(form . layer);
                   form . layer . clear();
                   form . profile_name . clear();
                   modal -> error . clear();
                   form . scroll_y = 0;
                   request();
                   },
               quality
              );

        auto & group_picker = button(
                                     dialog,
                                     "project.settings.group",
                                     {16, 149, w - 32, 27},
                                     category_names[form . group],
                                     [this]
                                         {
                                         const auto * anchor = tree . find("project.settings.group");
                                         if (!anchor)
                                             return;
                                         std::vector <MenuItem> groups;
                                         for (unsigned i = 0; i < static_cast <unsigned>(Category::Camera); ++i)
                                             {
                                             groups . push_back(
                                                                {
                                                                key("project.settings.group", i),
                                                                category_names[i],
                                                                [this, i]
                                                                    {
                                                                    modal -> project_settings -> group    = i;
                                                                    modal -> project_settings -> scroll_y = 0;
                                                                    request();
                                                                    }
                                                                }
                                                               );
                                             }
                                         open_menu("menu.project.settings.group", anchor -> bounds, std::move(groups));
                                         }
                                    );
        style_button(group_picker, Icon::None, false, false, false, true);

        const auto & schema = scene::render_setting_schema();
        const auto   count  = std::ranges::count_if(
                                                    schema,
                                                    [&](const auto & setting)
                                                        {
                                                        return static_cast <unsigned>(setting . group) == form . group;
                                                        }
                                                   );
        constexpr float row = 54;
        const auto      extent = static_cast <float>(count) * row;
        const Box       bounds{16, 184, w - 43, std::max(0.f, h - 252)};
        auto &          list = scroll(dialog, "project.settings.render", bounds, L"Project render settings", form . scroll_y, extent);
        auto            displayed = form . draft;
        displayed . selected_profile = form . layer;
        const auto   resolved = scene::resolve_render_settings(displayed);
        const auto & layer = quality ? form . draft . profiles . at(form . layer) : form . draft . defaults;
        float        y = -form . scroll_y;
        for (std::size_t i = 0; i < schema . size(); ++i)
            {
            if (static_cast <unsigned>(schema[i] . group) != form . group)
                continue;
            const auto setting = schema[i] . key;
            render_setting_row(
                               list,
                               "project.render." + std::string(setting),
                               y,
                               bounds . width,
                               i,
                               resolved,
                               layer . fields . test(i),
                               [this, setting](std::optional <std::wstring> value)
                                   {
                                   auto & form  = *modal -> project_settings;
                                   auto & layer = form . layer . empty() ?
                                                      form . draft . defaults :
                                                      form . draft . profiles . at(form . layer);
                                   try
                                       {
                                       const auto parsed = value ? std::optional(utf8(*value)) : std::nullopt;
                                       scene::edit_render_setting(
                                                                  layer,
                                                                  setting,
                                                                  parsed ? std::optional <std::string_view>(*parsed) : std::nullopt
                                                                 );
                                       modal -> error . clear();
                                       }
                                   catch (const std::exception & error)
                                       {
                                       modal -> error = wide(error . what());
                                       }
                                   request();
                                   }
                              );
            y += row;
            }
        scrollbar(dialog, "project.settings.scroll", {w - 24, bounds . y, 9, bounds . height}, form . scroll_y, extent);
        }

    void Workspace::State::build_modal(Item & root)
        {
        if (!modal)
            return;
        const auto inactivate = [&](auto && self, Item & item) -> void
            {
            item . enabled   = false;
            item . focusable = false;
            item . actions . clear();
            item . on_action = {};
            item . on_input  = {};
            for (const auto & child : item . children)
                self(self, *child);
            };
        for (const auto & child : root . children)
            inactivate(inactivate, *child);
        auto backdrop          = node("modal.backdrop", Role::None, {0, 0, width, height});
        backdrop . block_input = true;
        backdrop . on_paint    = [](const Item & self, DrawList & out)
            {
            surface(out, self . bounds, ui::rgb(0x101019, .72f));
            };
        backdrop . on_input = [](Item &, const InputEvent &) { return InputReply::Handled; };
        root . add(std::move(backdrop));
        const bool options           = static_cast <bool>(modal -> apply);
        const bool cache_preferences = modal -> cache_preferences . has_value();
        const bool project_settings  = modal -> project_settings . has_value();
        const bool pick              = static_cast <bool>(modal -> apply_color);
        const bool text_prompt       = static_cast <bool>(modal -> apply_text);
        const bool confirm           = !modal -> confirm_button . empty();
        const auto w                 = std::min(project_settings ? 560.f : 490.f, width - 24);
        const auto h                 = project_settings ?
                                           std::min(555.f, height - 24) :
                                           cache_preferences ?
                                               400.f :
                                               options ?
                                                   358.f :
                                                   pick ?
                                                       208.f :
                                                       170.f;
        auto & dialog        = region(root, "modal", Role::Dialog, {(width - w) * .5f, (height - h) * .5f, w, h}, modal -> title);
        dialog . block_input = true;
        label(dialog, "modal.title", {16, 10, w - 32, 28}, modal -> title, accent, true);
        float y = 48;
        if (project_settings)
            {
            build_project_settings(dialog, w, h);
            }
        else if (cache_preferences)
            {
            build_cache_preferences(dialog, w);
            }
        else if (options)
            {
            for (const auto & setting : editor_setting_schema())
                {
                if (setting . presentation_key . empty())
                    continue;
                const auto id    = std::string(setting . presentation_key);
                const auto title = wide(setting . label) + (setting . unit . empty() ? L"" : L" (" + wide(setting . unit) + L")");
                const auto value = setting . get(modal -> draft);
                tooltips[id]     = wide(setting . description);
                if (const auto * enabled = std::get_if <bool>(&value))
                    {
                    button(
                           dialog,
                           id,
                           {16, y, w - 32, 27},
                           title,
                           [this, definition = &setting, enabled = *enabled]
                               {
                               edit_editor_setting(modal -> draft, *definition, enabled ? "false" : "true");
                               request();
                               },
                           true,
                           false,
                           Role::Toggle,
                           *enabled ? L"On" : L"Off"
                          );
                    }
                else
                    {
                    label(
                          dialog,
                          id + ".label",
                          {17, y, w - 145, 27},
                          setting . key == "frame_limit" ? title + L" · 0 is unlimited" : title
                         );
                    edit_field(
                               dialog,
                               id,
                               {w - 120, y, 104, 27},
                               title,
                               wide(core::format_setting_value(value)),
                               [this, definition = &setting](std::wstring input)
                                   {
                                   try
                                       {
                                       edit_editor_setting(modal -> draft, *definition, utf8(input));
                                       modal -> error . clear();
                                       }
                                   catch (const std::exception & error)
                                       {
                                       modal -> error = wide(error . what());
                                       }
                                   request();
                                   }
                              );
                    }
                y += 33;
                }
            button(
                   dialog,
                   "prefs.reset",
                   {17, y + 1, 144, 27},
                   L"Reset to defaults",
                   [this]
                       {
                       commit_edit(true);
                       for (const auto & setting : editor_setting_schema())
                           {
                           if (!setting . presentation_key . empty())
                               edit_editor_setting(modal -> draft, setting, std::nullopt);
                           }
                       modal -> error . clear();
                       request();
                       }
                  );
            }
        else if (pick)
            {
            const float             column = (w - 32) / 3;
            const std::array        channels{&DirectX::XMFLOAT3::x, &DirectX::XMFLOAT3::y, &DirectX::XMFLOAT3::z};
            const std::array        names{L"Red", L"Green", L"Blue"};
            const float             scale = std::max({1.0f, modal -> color . x, modal -> color . y, modal -> color . z});
            const DirectX::XMFLOAT3 normalized{modal -> color . x / scale, modal -> color . y / scale, modal -> color . z / scale};
            auto                    swatch = node("color.preview", Role::Image, {17, y, w - 34, 34}, L"Color preview");
            const auto              hex    = color_code(normalized);
            swatch . value                 = hex;
            swatch . on_paint              = [fill = ui::rgb(static_cast <unsigned>(std::wcstoul(hex . c_str() + 1, nullptr, 16)))](
                            const Item & self,
                            DrawList &   out
                            )
                        {
                        surface(out, self . bounds, fill, true);
                        };
            dialog . add(std::move(swatch));
            y += 41;
            for (unsigned i = 0; i < channels . size(); ++i)
                {
                const auto channel = channels[i];
                const auto x       = 16 + column * i;
                label(dialog, key("color.label", i), {x, y, column - 5, 20}, names[i]);
                edit_field(
                           dialog,
                           key("color.linear", i),
                           {x, y + 20, column - 5, 26},
                           names[i],
                           number(modal -> color .* channel),
                           [this, channel](std::wstring value)
                               {
                               wchar_t *  end       = nullptr;
                               const auto component = std::wcstof(value . c_str(), &end);
                               if (end == value . c_str() || *end || !std::isfinite(component) || component < 0)
                                   {
                                   modal -> error = L"Color channels must be finite and nonnegative.";
                                   }
                               else
                                   {
                                   modal -> color .* channel = component;
                                   modal -> error . clear();
                                   }
                               request();
                               }
                          );
                }
            }
        else if (text_prompt)
            {
            edit_field(
                       dialog,
                       "modal.asset_value",
                       {17, 52, w - 34, 29},
                       modal -> title,
                       modal -> entry,
                       [this](std::wstring value) { modal -> entry = std::move(value); }
                      );
            }
        else
            {
            label(dialog, "modal.message", {17, y, w - 34, 62}, modal -> message);
            }
        label(dialog, "modal.error", {17, h - 63, w - 34, 23}, modal -> error, warning);
        const auto button_y = h - 37;
        if (confirm)
            {
            button(
                   dialog,
                   "modal.confirm",
                   {w - 169, button_y, 74, 27},
                   modal -> confirm_button,
                   [this] { finish_modal(0); },
                   true,
                   true
                  );
            }
        else if (!options && !cache_preferences && !project_settings && !pick && !text_prompt)
            {
            button(dialog, "modal.save", {w - 247, button_y, 70, 27}, modal -> accept_button, [this] { finish_modal(0); }, true, true);
            button(dialog, "modal.discard", {w - 170, button_y, 75, 27}, modal -> alternate_button, [this] { finish_modal(1); });
            }
        else
            {
            button(dialog, "modal.apply", {w - 169, button_y, 74, 27}, L"Apply", [this] { finish_modal(0); }, true, true);
            }
        button(dialog, "modal.cancel", {w - 87, button_y, 72, 27}, L"Cancel", [this] { finish_modal(2); });
        }
    } // namespace tajs::editor
