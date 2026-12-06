#include "editor/workspace_internal.h"

#include "editor/scene_tools.h"
#include "engine/scene/authoring.h"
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
        constexpr std::uint64_t mebibyte = 1024ULL * 1024ULL;
        constexpr std::uint64_t gibibyte = 1024ULL * mebibyte;

        std::wstring budget_value(std::uint64_t const bytes)
            {
            return std::format(L"{:.9g}", static_cast <double>(bytes) / static_cast <double>(gibibyte));
            }

        std::wstring cache_size(std::uint64_t const bytes)
            {
            if (!bytes)
                {
                return L"0 MiB";
                }
            if (bytes < mebibyte)
                {
                return std::format(L"{:.1f} KiB", static_cast <double>(bytes) / 1024.0);
                }
            if (bytes < gibibyte)
                {
                return std::format(L"{:.1f} MiB", static_cast <double>(bytes) / static_cast <double>(mebibyte));
                }
            return std::format(L"{:.2f} GiB", static_cast <double>(bytes) / static_cast <double>(gibibyte));
            }

        std::uint64_t read_budget(std::wstring_view const value, std::uint64_t const original)
            {
            if (value == budget_value(original))
                {
                return original;
                }
            std::wstring const text(value);
            wchar_t *          end   = nullptr;
            auto const         bytes = std::wcstold(text . c_str(), &end) * static_cast <long double>(gibibyte);
            if (end == text . c_str() || *end || !std::isfinite(bytes) || bytes < 1.0L || bytes >= std::ldexp(1.0L, 64))
                {
                throw std::invalid_argument("Enter a positive cache budget in GiB.");
                }
            return static_cast <std::uint64_t>(bytes);
            }

        scene::LocalLight const * light_properties(scene::SceneObject const & object)
            {
            return object . components . light ? &object . components . light -> properties : nullptr;
            }

        std::optional <scene::LightKind> light_kind(scene::SceneObject const & object)
            {
            return object . components . light ? std::optional(object . components . light -> kind) : std::nullopt;
            }

        wchar_t const * entity_kind_name(scene::SceneObject const & object)
            {
            if (object . components . static_mesh)
                {
                return L"Static mesh";
                }
            if (auto const kind = light_kind(object))
                {
                if (*kind == scene::LightKind::Directional)
                    {
                    return L"Directional light";
                    }
                return *kind == scene::LightKind::Spot ? L"Spotlight" : L"Point light";
                }
            if (object . components . camera)
                {
                return L"Camera";
                }
            if (object . components . environment)
                {
                return L"Environment";
                }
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
                scene::local_position_properties[0ULL],
                scene::local_position_properties[1ULL],
                scene::local_position_properties[2ULL],
                scene::mesh_scale_properties[0ULL],
                scene::mesh_scale_properties[1ULL],
                scene::mesh_scale_properties[2ULL],
                scene::light_color_properties[0ULL],
                scene::light_color_properties[1ULL],
                scene::light_color_properties[2ULL],
                "light.intensity",
                "light.range",
                scene::light_direction_properties[0ULL],
                scene::light_direction_properties[1ULL],
                scene::light_direction_properties[2ULL],
                "light.inner_angle",
                "light.outer_angle",
                scene::local_rotation_properties[0ULL],
                scene::local_rotation_properties[1ULL],
                scene::local_rotation_properties[2ULL],
                scene::local_scale_properties[0ULL],
                scene::local_scale_properties[1ULL],
                scene::local_scale_properties[2ULL]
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
            auto const convert = [](float linear)
                {
                linear             = std::clamp(linear, 0.0F, 1.0F);
                auto const display = linear > .0031308F ? (1.055F * std::pow(linear, 1.0F / 2.4F) - .055F) : (linear * 12.92F);
                return static_cast <unsigned>(std::lround(display * 255.0F));
                };
            return std::format(L"#{:02X}{:02X}{:02X}", convert(color . x), convert(color . y), convert(color . z));
            }

        std::wstring level_label(core::LogLevel level)
            {
            constexpr std::array labels{L"Debug", L"Info", L"Warning", L"Error", L"Off"};
            return labels[static_cast <unsigned>(level)];
            }

        std::wstring log_line(core::LogRecord const & record)
            {
            auto const minutes  = std::chrono::floor <std::chrono::seconds>(record . time);
            auto       contents = wide(record . message);
            std::ranges::replace_if(contents, [](wchar_t c) { return c == L'\r' || c == L'\n' || c == L'\t'; }, L' ');
            return std::format(L"{:%T}   {:7}   {:12}   {}", minutes, level_label(record . level), wide(record . subsystem), contents);
            }
        } // namespace

    void Workspace::State::refresh_outliner()
        {
        visible_objects . clear();
        for (std::size_t i = 0ULL; i < outliner . size(); ++i)
            {
            auto const & row = outliner[i];
            if (outliner_filter == OutlinerFilter::Visible && row . hidden)
                {
                continue;
                }
            if (outliner_filter == OutlinerFilter::Hidden && !row . hidden)
                {
                continue;
                }
            if (matches(row . name, outliner_search))
                {
                visible_objects . push_back(i);
                }
            }
        request();
        }

    void Workspace::set_scene(scene::LevelDocument const & document, std::span <std::uint8_t const> hidden)
        {
        auto & s = *state_;
        s . outliner . clear();
        s . active_camera_entity      = document . active_camera;
        s . active_environment_entity = document . active_environment;
        s . active_sun_entity         = document . active_sun;
        s . outliner . reserve(document . objects . size());
        for (auto const & entry : scene_outliner(document))
            {
            auto const & object = document . objects[entry . object];
            auto         title  = object . name . empty() ?
                                      std::wstring(entity_kind_name(object)) + L" " + std::to_wstring(entry . object + 1ULL) :
                                      wide(object . name);
            auto glyph = State::Icon::Group;
            if (object . components . static_mesh)
                {
                glyph = State::Icon::Mesh;
                }
            else if (auto const kind = light_kind(object))
                {
                glyph = *kind == scene::LightKind::Directional ?
                            State::Icon::Sun :
                            *kind == scene::LightKind::Spot ?
                                State::Icon::Spot :
                                State::Icon::Light;
                }
            else if (object . components . camera)
                {
                glyph = State::Icon::Camera;
                }
            else if (object . components . environment)
                {
                glyph = State::Icon::Globe;
                }
            s . outliner . push_back(
                                     {
                                     .entity = object . id,
                                     .object = static_cast <int>(entry . object),
                                     .depth  = entry . depth,
                                     .name   = std::move(title),
                                     .glyph  = glyph,
                                     .hidden = entry . object < hidden . size() && hidden[entry . object] != 0U
                                     }
                                    );
            }
        s . refresh_outliner();
        }

    void Workspace::State::build_outliner(Item & root, Box b)
        {
        auto & dock        = region(root, "dock.outliner", Role::Panel, b, L"Outliner");
        auto & heading     = label(dock, "outliner.title", {.x = 10.0F, .y = 5.0F, .width = b . width - 51.0F, .height = 29.0F}, L"Outliner", text, true);
        heading . on_paint = [](Item const & self, DrawList & out)
            {
            auto const b = self . bounds;
            draw_icon(out, {.x = b . x, .y = b . y, .width = 18.0F, .height = b . height}, Icon::Hierarchy, muted);
            caption(out, {.x = b . x + 26.0F, .y = b . y, .width = b . width - 26.0F, .height = b . height}, self . label, text, true);
            };
        auto & more = button(
                             dock,
                             "outliner.more",
                             {.x = b . width - 36.0F, .y = 6.0F, .width = 26.0F, .height = 26.0F},
                             L"Outliner actions",
                             [this, b]
                                 {
                                 open_menu(
                                           "menu.outliner.actions",
                                           {.x = b . right() - 36.0F, .y = b . y + 6.0F, .width = 26.0F, .height = 26.0F},
                                           {
                                           {.id = "outliner.action.add", .label = L"Add object", .choose = [this] { send({.action = Action::AddMenu}); }},
                                           {
                                           .id = "outliner.action.show_all",
                                           .label = L"Show all objects",
                                           .choose = [this] { send({.action = Action::ShowAllObjects}); }
                                           },
                                           }
                                          );
                                 }
                            );
        style_button(more, Icon::More, false, true, true);
        tooltips[more . id]    = more . label;
        auto search_icon       = node("", Role::None, {.x = 9.0F, .y = 39.0F, .width = 18.0F, .height = 26.0F});
        search_icon . on_paint = [](Item const & self, DrawList & out) { draw_icon(out, self . bounds, Icon::Search, muted, 14.0F); };
        dock . add(std::move(search_icon));
        edit_field(
                   dock,
                   "outliner.search",
                   {.x = 29.0F, .y = 39.0F, .width = b . width - 66.0F, .height = 26.0F},
                   L"Find objects",
                   outliner_search,
                   [this](std::wstring value)
                       {
                       outliner_search = std::move(value);
                       outliner_y      = 0.0F;
                       expand_objects  = true;
                       refresh_outliner();
                       },
                   true,
                   true
                  );
        auto & filter = button(
                               dock,
                               "outliner.filter",
                               {.x = b . width - 35.0F, .y = 39.0F, .width = 26.0F, .height = 26.0F},
                               L"Filter by viewport visibility",
                               [this, b]
                                   {
                                   std::vector <MenuItem> items;
                                   constexpr std::array   names{L"All objects", L"Visible objects", L"Hidden objects"};
                                   for (unsigned i = 0U; i < names . size(); ++i)
                                       {
                                       auto const choice = static_cast <OutlinerFilter>(i);
                                       items . push_back(
                                                         {
                                                         .id = key("outliner.filter", i),
                                                         .label = names[i],
                                                         .choose = [this, choice]
                                                             {
                                                             outliner_filter = choice;
                                                             outliner_y      = 0.0F;
                                                             expand_objects  = true;
                                                             refresh_outliner();
                                                             }
                                                         }
                                                        );
                                       }
                                   open_menu("menu.outliner.filter", {.x = b . right() - 35.0F, .y = b . y + 39.0F, .width = 26.0F, .height = 26.0F}, std::move(items));
                                   }
                              );
        style_button(filter, Icon::Filter, outliner_filter != OutlinerFilter::All, true);
        tooltips[filter . id] = filter . label;

        auto & scene_root = button(
                                   dock,
                                   "outliner.root",
                                   {.x = 8.0F, .y = 72.0F, .width = b . width - 16.0F, .height = 27.0F},
                                   L"Level",
                                   [this]
                                       {
                                       expand_objects = !expand_objects;
                                       outliner_y     = 0.0F;
                                       request();
                                       },
                                   true,
                                   false,
                                   Role::Toggle,
                                   expand_objects ? L"Expanded" : L"Collapsed"
                                  );
        scene_root . actions . push_back(ui::Action::Expand);
        scene_root . actions . push_back(ui::Action::Collapse);
        auto const activate_root = scene_root . on_action;
        scene_root . on_action   = [this, activate_root](Item & self, ui::Action action, std::wstring_view const value)
            {
            if (action != ui::Action::Expand && action != ui::Action::Collapse)
                {
                return activate_root(self, action, value);
                }
            expand_objects = action == ui::Action::Expand;
            outliner_y     = 0.0F;
            request();
            return true;
            };
        scene_root . on_paint = [open = expand_objects](Item const & self, DrawList & out)
            {
            auto const b = self . bounds;
            if (self . hovered || self . focused)
                {
                surface(out, b, field, self . focused);
                }
            draw_icon(out, {.x = b . x, .y = b . y, .width = 22.0F, .height = b . height}, open ? Icon::ChevronDown : Icon::ChevronRight, muted, 12.0F);
            caption(out, {.x = b . x + 24.0F, .y = b . y, .width = 51.0F, .height = b . height}, self . label);
            };
        auto const shown = visible_objects . size();
        auto       count = shown == outliner . size() ?
                               std::format(L"{} objects", shown) :
                               std::format(L"{} of {} objects", shown, outliner . size());
        label(dock, "outliner.count", {.x = 74.0F, .y = 72.0F, .width = b . width - 86.0F, .height = 27.0F}, std::move(count), muted);
        constexpr float row_height = 28.0F;
        Box const       view{.x = 6.0F, .y = 102.0F, .width = b . width - 17.0F, .height = std::max(0.0F, b . height - 145.0F)};
        auto const      count_rows = expand_objects ? shown : 0ULL;
        float const     content    = static_cast <float>(count_rows) * row_height;
        auto &          list       = scroll(dock, "outliner.entities", view, L"Entity hierarchy", outliner_y, content);
        list . role                = Role::Tree;
        if (expand_objects && shown == 0ULL)
            {
            label(
                                                list,
                                                "outliner.empty",
                                                {.x = 18.0F, .y = 0.0F, .width = view . width - 26.0F, .height = row_height},
                                                L"No matching objects",
                                                muted
                                               );
            }
        auto const range = visible_items(count_rows, row_height, outliner_y, view . height);
        for (std::size_t i = range . begin; i < range . end; ++i)
            {
            auto const & row    = outliner[visible_objects[i]];
            float const  y      = static_cast <float>(i) * row_height - outliner_y;
            auto const   indent = static_cast <float>(std::min(row . depth, 9U)) * 12.0F;
            auto const   inset  = 15.0F + std::clamp(indent, 0.0F, std::max(0.0F, view . width - 115.0F));
            auto const   select = [this, index = row . object, id = row . entity](Action action)
                {
                send({.action = action, .index = index, .entity = id}, true);
                };
            auto & widget = button(
                                   list,
                                   key("outliner.entity", row . entity),
                                   {.x = inset, .y = y, .width = view . width - inset, .height = row_height - 2.0F},
                                   row . name,
                                   [select] { select(Action::SelectObject); },
                                   true,
                                   selection == row . object,
                                   Role::TreeItem,
                                   row . hidden ? L"Hidden" : L"Visible"
                                  );
            auto handler      = widget . on_input;
            widget . on_input = [this, select, row, handler = std::move(handler)](Item & self, InputEvent const & event)
                {
                if (event . type == InputType::PointerDown && event . button == PointerButton::Right)
                    {
                    std::vector <MenuItem> items;
                    if (row . object >= 0)
                        {
                        items . push_back(
                                          {
                                          .id = "outliner.context.frame",
                                          .label = L"Frame selection",
                                          .choose = [select]
                                              {
                                              select(Action::SelectObject);
                                              select(Action::FrameSelection);
                                              }
                                          }
                                         );
                        }
                    items . push_back(
                                      {
                                      .id = "outliner.context.visibility",
                                      .label = row . hidden ? L"Show in viewport" : L"Hide in viewport",
                                      .choose = [select] { select(Action::ToggleObjectVisibility); }
                                      }
                                     );
                    items . push_back({.id = "outliner.context.all", .label = L"Show all objects", .choose = [this] { send({.action = Action::ShowAllObjects}); }});
                    if (row . object >= 0)
                        {
                        items . push_back(
                                          {
                                          .id = "outliner.context.parent",
                                          .label = L"Set parent\u2026",
                                          .choose = [select]
                                              {
                                              select(Action::SelectObject);
                                              select(Action::ChooseParent);
                                              }
                                          }
                                         );
                        items . push_back(
                                          {
                                          .id = "outliner.context.delete",
                                          .label = L"Delete object",
                                          .choose = [select]
                                              {
                                              select(Action::SelectObject);
                                              select(Action::DeleteObject);
                                              }
                                          }
                                         );
                        }
                    open_menu("menu.outliner", {.x = event . position . x, .y = event . position . y, .width = 0.0F, .height = 0.0F}, std::move(items));
                    return InputReply::Handled;
                    }
                if (event . type == InputType::PointerDown && event . button == PointerButton::Left && event . clicks > 1U)
                    {
                    select(Action::FrameSelection);
                    return InputReply::Handled;
                    }
                return handler(self, event);
                };
            auto const glyph  = row . glyph;
            widget . on_paint = [current = selection == row . object, glyph](Item const & self, DrawList & out)
                {
                auto const b = self . bounds;
                if (current || self . hovered || self . focused)
                    {
                    surface(out, b, current ? selected : field, current || self . focused);
                    }
                draw_icon(out, {.x = b . x + 4.0F, .y = b . y, .width = 22.0F, .height = b . height}, glyph, muted, 15.0F);
                caption(out, {.x = b . x + 32.0F, .y = b . y, .width = b . width - 64.0F, .height = b . height}, self . label, self . value == L"Hidden" ? muted : text);
                };
            auto & visibility = button(
                                       list,
                                       key("outliner.visibility", row . entity),
                                       {.x = view . width - 29.0F, .y = y, .width = 26.0F, .height = row_height - 2.0F},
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
        scrollbar(dock, "outliner.scroll", {.x = b . width - 11.0F, .y = view . y, .width = 10.0F, .height = view . height}, outliner_y, content);
        command(dock, {.x = 9.0F, .y = b . height - 34.0F, .width = 68.0F, .height = 25.0F}, L"Add", Action::AddMenu);
        command(dock, {.x = 83.0F, .y = b . height - 34.0F, .width = 61.0F, .height = 25.0F}, L"Parent", Action::ChooseParent, selection >= 0);
        command(dock, {.x = b . width - 60.0F, .y = b . height - 34.0F, .width = 51.0F, .height = 25.0F}, L"Delete", Action::DeleteObject, selection >= 0);
        }

    void Workspace::set_inspector(scene::LevelDocument const & document, int const selection)
        {
        auto &       s      = *state_;
        bool const   valid  = selection >= 0 && static_cast <std::size_t>(selection) < document . objects . size();
        auto const * object = valid ? &document . objects[static_cast <std::size_t>(selection)] : nullptr;
        auto const selected = valid ? selection : no_selection;
        if (s . selection != selected || (object && (!s . object || object -> id != s . object -> id)))
            {
            s . commit_edit(true);
            s . tree . focus({});
            s . tree . cancel();
            s . details_y = 0.0F;
            if (s . page == Panel::AssetInspector)
                {
                s . page = Panel::Inspector;
                }
            }
        s . selection = selected;
        s . object    = object ? std::optional(*object) : std::nullopt;
        s . fields . fill({});
        auto const put      = [&s](Field field, std::wstring value) { s . fields[static_cast <unsigned>(field)] = std::move(value); };
        auto const distance = [&s](float const value) { return scene::format_distance_meters(value, s . meters); };
        constexpr auto n    = State::number;
        if (object)
            {
            put(Field::Name, wide(object -> name));
            }
        if (object)
            {
            s . set_transform_fields(*object);
            if (auto const & mesh = object -> components . static_mesh)
                {
                put(Field::Width, n(mesh -> scale . x));
                put(Field::Height, n(mesh -> scale . y));
                put(Field::Depth, n(mesh -> scale . z));
                }
            }
        if (auto const * light = object ? light_properties(*object) : nullptr)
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

    void Workspace::State::set_transform_fields(scene::SceneObject const & value)
        {
        auto const put = [this](Field index, std::wstring field_value)
            {
            fields[static_cast <unsigned>(index)] = std::move(field_value);
            };
        auto const transform = scene::local_transform_values(value);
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

    void Workspace::update_drag(scene::SceneObject const & object, bool const dirty)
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
        auto & heading     = label(dock, "details.title", {.x = 10.0F, .y = 5.0F, .width = b . width - 22.0F, .height = 29.0F}, L"Details", text, true);
        heading . on_paint = [](Item const & self, DrawList & out)
            {
            auto const b = self . bounds;
            draw_icon(out, {.x = b . x, .y = b . y, .width = 18.0F, .height = b . height}, Icon::List, muted);
            caption(out, {.x = b . x + 26.0F, .y = b . y, .width = b . width - 26.0F, .height = b . height}, self . label, text, true);
            };
        if (native_assets . find(active_asset))
            {
            style_button(
                         button(
                                dock,
                                "details.show_asset",
                                {.x = b . width - 93.0F, .y = 6.0F, .width = 81.0F, .height = 25.0F},
                                L"Asset",
                                [this] { inspect_asset(active_asset); }
                               ),
                         Icon::Box,
                         false,
                         false,
                         true
                        );
            }
        if (!object . has_value())
            {
            label(dock, "details.empty", {.x = 12.0F, .y = 42.0F, .width = b . width - 24.0F, .height = 27.0F}, L"Select an object to inspect it.", muted);
            return;
            }
        auto const entity = object -> id;
        bool const mesh = object -> components . static_mesh . has_value();
        auto const kind = light_kind(*object);
        auto const * light = light_properties(*object);
        bool const directional = kind == scene::LightKind::Directional;
        bool const local_light = kind . has_value() && !directional;
        bool const spot = kind == scene::LightKind::Spot;
        constexpr float row = 28.0F;
        constexpr float disclosure = 33.0F;
        constexpr float identity = 32.0F;
        auto const light_rows = 2 + (local_light ? 1 : 0) + (light != nullptr ? 1 : 0) + (directional || spot ? 1 : 0) + (spot ? 2 : 0);
        constexpr float transform_header = 18.0F;
        std::array <float, 3> const body{transform_header + 3.0F * row, row, row * static_cast <float>(light_rows)};
        auto const section_height = [&](unsigned const section) { return disclosure + (sections[section] ? body[section] : 0.0F); };
        auto const * mesh_record = mesh ?
                                       native_assets . find(object -> components . static_mesh -> mesh) :
                                       nullptr;
        auto const * asset_mesh   = mesh_record != nullptr ? mesh_record -> get <assets::StaticMeshAsset>() : nullptr;
        float const  slots_height = asset_mesh != nullptr ?
                                        row * static_cast <float>(asset_mesh -> slots . size() + 1ULL + scene::static_mesh_properties . size())
                                        + 6.0F :
                                        0.0F;
        float const components_height = entity_components_height(*object);
        float       extent            = identity + section_height(0U) + components_height + slots_height;
        if (mesh)
            {
            extent += section_height(1U);
            }
        if (light != nullptr)
            {
            extent += section_height(2U);
            }
        Box const   view{.x = 10.0F, .y = 42.0F, .width = b . width - 22.0F, .height = std::max(0.0F, b . height - 48.0F)};
        auto &      list           = scroll(dock, "details.properties", view, L"Properties", details_y, extent);
        float const w              = view . width - 8.0F;
        float       y              = -details_y;
        auto const  tag            = entity_kind_name(*object);
        auto const  property_field = [&](Field id, Box bounds, std::wstring title = {})
            {
            auto const index = static_cast <unsigned>(id);
            if (title . empty())
                {
                title = field_names[index];
                }
            edit_field(
                       list,
                       key("details.field", index),
                       bounds,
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
        float const tag_limit = std::max(0.0F, w * .50F);
        float const tag_width = std::clamp(TextLine(tag, 24.0F) . width() + 14.0F, std::min(48.0F, tag_limit), tag_limit);
        property_field(Field::Name, {1.0F, y, w - tag_width - 7.0F, 25.0F});
        auto & type_label     = label(list, "details.kind", {w - tag_width, y, tag_width, 25.0F}, tag, muted);
        type_label . on_paint = [](Item const & self, DrawList & out)
            {
            auto const bounds = self . bounds;
            surface(out, bounds, header, true);
            caption(out, {bounds . x + 7.0F, bounds . y, bounds . width - 13.0F, bounds . height}, self . label, muted);
            };
        y                  += identity;
        auto const section = [&](unsigned index, std::wstring title)
            {
            auto card       = node("", Role::None, {.x = 0.0F, .y = y, .width = w, .height = section_height(index) - 4.0F});
            card . on_paint = [](Item const & self, DrawList & out) { surface(out, self . bounds, header, true); };
            list . add(std::move(card));
            auto & widget = button(
                                   list,
                                   key("details.disclosure", index),
                                   {.x = 2.0F, .y = y + 2.0F, .width = w - 4.0F, .height = 25.0F},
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
            widget . on_paint = [open = sections[index]](Item const & self, DrawList & out)
                {
                auto const b = self . bounds;
                surface(out, b, self . hovered || self . focused ? selected : field, self . focused);
                draw_icon(out, {.x = b . x + 2.0F, .y = b . y, .width = 22.0F, .height = b . height}, open ? Icon::ChevronDown : Icon::ChevronRight, text, 12.0F);
                caption(out, {.x = b . x + 25.0F, .y = b . y, .width = b . width - 31.0F, .height = b . height}, self . label, text, true);
                };
            widget . actions . push_back(ui::Action::Expand);
            widget . actions . push_back(ui::Action::Collapse);
            auto const normal  = widget . on_action;
            widget . on_action = [this, index, normal](Item & self, ui::Action action, std::wstring_view const value)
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
        auto const three_fields = [&](std::array <Field, 3> ids, std::wstring_view const prefix, bool const third = true)
            {
            auto const       third_width = (w - 12.0F) / 3.0F;
            constexpr std::array axes{L"X", L"Y", L"Z"};
            for (unsigned i = 0U; i < (third ? 3U : 2U); ++i)
                {
                property_field(ids[i], {.x = 3.0F + static_cast <float>(i) * third_width, .y = y, .width = third_width - 4.0F, .height = 24.0F}, std::wstring(prefix) + L" " + axes[i]);
                }
            y += row;
            };
        if (section(0U, object -> parent != 0ULL ? L"Local transform" : L"Transform"))
            {
            constexpr std::array axes{L"X", L"Y", L"Z"};
            auto const       labels_width = std::min(77.F, .32F * w);
            auto const       column       = (w - labels_width - 3.0F) / 3.0F;
            for (unsigned i = 0U; i < axes . size(); ++i)
                {
                label(
                      list,
                      key("transform.axis", i),
                      {.x = labels_width + static_cast <float>(i) * column + 6.0F, .y = y, .width = column - 6.0F, .height = transform_header},
                      axes[i],
                      muted
                     );
                }
            y                        += transform_header;
            auto const transform_row = [&](std::wstring const & name, std::array <Field, 3> ids)
                {
                label(list, key("transform.row", static_cast <unsigned>(ids[0ULL])), {.x = 3.0F, .y = y, .width = labels_width - 4.0F, .height = 24.0F}, name, muted);
                for (unsigned i = 0U; i < axes . size(); ++i)
                    {
                    property_field(ids[i], {.x = labels_width + static_cast <float>(i) * column, .y = y, .width = column - 4.0F, .height = 24.0F}, name + L" " + axes[i]);
                    }
                y += row;
                };
            transform_row(L"Position", {Field::X, Field::Y, Field::Z});
            transform_row(L"Rotation (°)", {Field::RotationX, Field::RotationY, Field::RotationZ});
            transform_row(L"Scale", {Field::ScaleX, Field::ScaleY, Field::ScaleZ});
            }
        build_entity_components(list, {1.0F, y, w - 2.0F, components_height}, *object);
        y += components_height;
        if (asset_mesh != nullptr)
            {
            build_mesh_slots(list, {.x = 1.0F, .y = y, .width = w - 2.0F, .height = slots_height}, *object);
            y += slots_height;
            }
        if (mesh && section(1U, L"Mesh-local scale"))
            {
            three_fields({Field::Width, Field::Height, Field::Depth}, L"Mesh scale");
            }
        if (light != nullptr && section(2U, L"Lighting"))
            {
            auto const light_row = [&](Field id, std::wstring const & title)
                {
                label(list, key("light.label", static_cast <unsigned>(id)), {.x = 3.0F, .y = y, .width = w * .56F, .height = 25.0F}, title);
                property_field(id, {.x = w * .57F, .y = y, .width = w * .42F, .height = 25.0F}, title);
                y += row;
                };
            three_fields({Field::LightRed, Field::LightGreen, Field::LightBlue}, L"Color");
            light_row(Field::LightIntensity, directional ? L"Intensity (lx)" : L"Intensity (cd)");
            if (local_light)
                {
                light_row(Field::LightRange, L"Range");
                }
            if (light)
                {
                button(
                       list,
                       "details.light.shadows",
                       {.x = 0.0F, .y = y, .width = w, .height = 25.0F},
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
                {
                three_fields({Field::LightDirectionX, Field::LightDirectionY, Field::LightDirectionZ}, L"Direction");
                }
            if (spot)
                {
                light_row(Field::SpotInner, L"Inner cone (\u00b0)");
                light_row(Field::SpotOuter, L"Outer cone (\u00b0)");
                }
            }
        scrollbar(dock, "details.scroll", {.x = b . width - 12.0F, .y = view . y, .width = 10.0F, .height = view . height}, details_y, std::max(extent, y + details_y));
        }


    void Workspace::set_assets_busy(bool const busy)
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
        auto new_history = core::read_log_history(log_sequence);
        if (new_history)
            {
            logs = std::move(new_history -> records);
            std::erase_if(logs, [this](core::LogRecord const & record) { return record . sequence <= log_clear_through; });
            log_sequence = new_history -> sequence;
            }
        else
            {
            return;
            }
        visible_logs . clear();
        for (std::size_t i = 0ULL; i < logs . size(); ++i)
            {
            auto const & r = logs[i];
            if ((severity == All || static_cast <unsigned>(severity) == static_cast <unsigned>(r . level) + 1U) &&
                (log_subsystem . empty() || wide(r . subsystem) == log_subsystem) &&
                (matches(wide(r . message), log_search) || matches(wide(r . subsystem), log_search)))
                {
                visible_logs . push_back(i);
                }
            }
        if (pin_log)
            {
            log_y = static_cast <float>(visible_logs . size()) * 23.0F;
            }
        if (std::ranges::none_of(visible_logs, [this](auto i) { return logs[i] . sequence == log_selected; }))
            {
            log_selected = 0ULL;
            }
        request();
        }

    void Workspace::State::copy_log()
        {
        auto const record = std::ranges::find(logs, log_selected, &core::LogRecord::sequence);
        if (record == logs . end())
            {
            return;
            }
        auto const time = std::chrono::floor <std::chrono::milliseconds>(record -> time);
        auto const contents = std::format(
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
        auto const update = [this]
            {
            log_sequence = 0ULL;
            refresh_log();
            request();
            };
        button(
               dock,
               "log.severity",
               {.x = 8.0F, .y = 7.0F, .width = 103.0F, .height = 25.0F},
               severity == All ? L"All severity" : level_label(static_cast <core::LogLevel>(severity - 1)),
               [this, b, update]
                   {
                   std::vector <MenuItem> items;
                   for (unsigned i = 0U; i <= static_cast <unsigned>(Error); ++i)
                       {
                       items . push_back(
                                         {
                                         .id = key("log.severity", i),
                                         .label = i == 0U ? L"All severity" : level_label(static_cast <core::LogLevel>(i - 1U)),
                                         .choose = [this, update, i]
                                             {
                                             severity = static_cast <LogLevel>(i);
                                             update();
                                             }
                                         }
                                        );
                       }
                   open_menu("menu.log.severity", {.x = b . x + 8.0F, .y = b . y + 7.0F, .width = 103.0F, .height = 25.0F}, std::move(items));
                   }
              );
        button(
               dock,
               "log.subsystem",
               {.x = 116.0F, .y = 7.0F, .width = 119.0F, .height = 25.0F},
               log_subsystem . empty() ? L"All subsystems" : log_subsystem,
               [this, b, update]
                   {
                   std::vector <std::wstring> values;
                   for (auto const & r : logs)
                       {
                       values . push_back(wide(r . subsystem));
                       }
                   std::ranges::sort(values);
                   auto const duplicates = std::ranges::unique(values);
                   values . erase(duplicates . begin(), duplicates . end());
                   std::vector <MenuItem> items{
                           {
                           .id = "log.subsystem.all",
                           .label = L"All subsystems",
                           .choose = [this, update]
                               {
                               log_subsystem . clear();
                               update();
                               }
                           }
                           };
                   for (std::size_t i = 0ULL; i < values . size(); ++i)
                       {
                       items . push_back(
                                         {
                                         .id = key("log.subsystem", i),
                                         .label = values[i],
                                         .choose = [this, id = values[i], update]
                                             {
                                             log_subsystem = id;
                                             update();
                                             }
                                         }
                                        );
                       }
                   open_menu("menu.log.subsystem", {.x = b . x + 116.0F, .y = b . y + 7.0F, .width = 119.0F, .height = 25.0F}, std::move(items));
                   }
              );
        edit_field(
                   dock,
                   "log.search",
                   {.x = 242.0F, .y = 7.0F, .width = b . width - 440.0F, .height = 25.0F},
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
               {.x = b . width - 192.0F, .y = 7.0F, .width = 64.0F, .height = 25.0F},
               L"Follow",
               [this]
                   {
                   pin_log = !pin_log;
                   if (pin_log)
                       {
                       log_y = static_cast <float>(visible_logs . size()) * 23.0F;
                       }
                   request();
                   },
               true,
               pin_log,
               Role::Toggle
              );
        button(dock, "log.copy", {.x = b . width - 122.0F, .y = 7.0F, .width = 52.0F, .height = 25.0F}, L"Copy", [this] { copy_log(); }, log_selected != 0ULL);
        button(
               dock,
               "log.clear",
               {.x = b . width - 65.0F, .y = 7.0F, .width = 54.0F, .height = 25.0F},
               L"Clear",
               [this]
                   {
                   log_clear_through = log_sequence;
                   log_selected      = 0ULL;
                   logs . clear();
                   visible_logs . clear();
                   request();
                   },
               !visible_logs . empty()
              );
        label(dock, "log.columns", {.x = 13.0F, .y = 35.0F, .width = b . width - 26.0F, .height = 21.0F}, L"Time (UTC)     Severity      Subsystem       Message", muted);
        Box const       bounds{.x = 8.0F, .y = 56.0F, .width = b . width - 21.0F, .height = std::max(0.0F, b . height - 63.0F)};
        constexpr float row     = 23.0F;
        float const     content = static_cast <float>(visible_logs . size()) * row;
        auto &          list    = scroll(dock, "log.records", bounds, L"Engine log records", log_y, content);
        auto            handler = list . on_input;
        list . on_input         = [this, handler = std::move(handler)](Item & self, InputEvent const & event)
            {
            if (event . type == InputType::Wheel)
                {
                pin_log = false;
                }
            return handler(self, event);
            };
        if (visible_logs . empty())
            {
            label(list, "log.empty", {.x = 5.0F, .y = 1.0F, .width = bounds . width - 10.0F, .height = row}, L"No matching messages", muted);
            }
        auto const range = visible_items(visible_logs . size(), row, log_y, bounds . height);
        for (std::size_t i = range . begin; i < range . end; ++i)
            {
            auto const & record = logs[visible_logs[i]];
            auto const   color  = record . level == core::LogLevel::Error ?
                                      ui::rgb(0xe78284U) :
                                      record . level == core::LogLevel::Warning ?
                                          warning :
                                          record . level == core::LogLevel::Info ?
                                              live :
                                              muted;
            auto const sequence = record . sequence;
            auto &     line     = button(
                                         list,
                                         key("log.record", sequence),
                                         {.x = 4.0F, .y = static_cast <float>(i) * row - log_y, .width = bounds . width - 8.0F, .height = row},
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
            line . on_input = [this, sequence, dispatch = std::move(dispatch)](Item & self, InputEvent const & event)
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
            line . on_paint = [color, active = sequence == log_selected](Item const & self, DrawList & out)
                {
                if (active || self . hovered)
                    {
                    surface(out, self . bounds, selected, self . focused);
                    }
                caption(out, self . bounds, self . label, color);
                };
            }
        scrollbar(dock, "log.scroll", {.x = b . width - 12.0F, .y = bounds . y, .width = 10.0F, .height = bounds . height}, log_y, content);
        }

    void Workspace::State::build_diagnostics(Item & root, Box b)
        {
        auto & dock = region(root, "dock.diagnostics", Role::Panel, b, L"Render diagnostics");
        label(dock, "diagnostics.title", {.x = 12.0F, .y = 6.0F, .width = b . width - 24.0F, .height = 24.0F}, L"GPU pass timings", text, true);
        label(dock, "diagnostics.provider", {.x = 12.0F, .y = 33.0F, .width = b . width - 24.0F, .height = 24.0F}, L"Provider: " + provider, muted);
        std::vector <unsigned> measured;
        for (unsigned i = 0U; i < timings . available . size(); ++i)
            {
            if (timings . available[i])
                {
                measured . push_back(i);
                }
            }
        if (measured . empty())
            {
            label(dock, "diagnostics.empty", {.x = 12.0F, .y = 61.0F, .width = b . width - 24.0F, .height = 25.0F}, L"Waiting for a completed render frame", muted);
            return;
            }
        auto const rows    = static_cast <unsigned>(std::max(1.0F, std::floor((b . height - 65.0F) / 23.0F)));
        auto const columns = (measured . size() + rows - 1ULL) / rows;
        auto const w       = (b . width - 24.0F) / static_cast <float>(columns);
        for (unsigned i = 0U; i < measured . size(); ++i)
            {
            auto const stage = measured[i];
            auto const column = i / rows;
            auto const row    = i % rows;
            auto const x     = 12.0F + static_cast <float>(column) * w;
            auto const y     = 60.0F + static_cast <float>(row) * 23.0F;
            auto const ms    = timings . milliseconds[stage];
            label(dock, key("diagnostics.pass", stage), {.x = x, .y = y, .width = w - 75.0F, .height = 23.0F}, stage_names[stage]);
            label(dock, key("diagnostics.time", stage), {.x = x + w - 73.0F, .y = y, .width = 72.0F, .height = 23.0F}, std::format(L"{:.2f} ms", ms), live);
            auto bar       = node(key("diagnostics.bar", stage), Role::None, {.x = x, .y = y + 22.0F, .width = w - 8.0F, .height = 1.0F});
            bar . on_paint = [this, stage](Item const & self, DrawList & out)
                {
                auto const maximum = std::max(0.001, *std::ranges::max_element(timings . milliseconds));
                auto       fill    = self . bounds;
                fill . width       *= static_cast <float>(timings . milliseconds[stage] / maximum);
                surface(out, fill, accent);
                };
            dock . add(std::move(bar));
            }
        }

    void Workspace::State::render_setting_row(
            Item &                                             list,
            std::string const &                                id,
            float const                                        y,
            float const                                        w,
            std::size_t const                                  index,
            scene::EffectiveRenderSettings const &             settings,
            bool                                               overridden,
            std::function <void(std::optional <std::wstring>)> commit
            )
        {
        auto const & definition = scene::render_setting_schema()[index];
        auto const   scalar     = scene::render_setting_value(settings . values, index);
        auto const   title      = wide(definition . label) + (definition . unit . empty() ? L"" : L" (" + wide(definition . unit) + L")");
        auto const   value      = std::visit(
                                             [](auto value) -> std::wstring
                                                 {
                                                 if constexpr (std::is_same_v <decltype(value), bool>)
                                                     {
                                                     return value ? L"true" : L"false";
                                                     }
                                                 else
                                                     {
                                                     return std::format(L"{}", value);
                                                     }
                                                 },
                                             scalar
                                            );
        constexpr float value_width = 112.0F;
        Box const       control{.x = w - value_width, .y = y, .width = value_width, .height = 26.0F};
        label(list, id + ".label", {.x = 4.0F, .y = y, .width = w - value_width - 9.0F, .height = 26.0F}, title);
        tooltips[id + ".label"] = wide(definition . description);
        if (auto const * toggle = std::get_if <bool>(&scalar))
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
            auto const technique = std::get <unsigned>(scalar);
            auto &     picker    = button(
                                         list,
                                         id + ".value",
                                         control,
                                         renderer::techniques[technique] . label,
                                         [this, id, commit]
                                             {
                                             auto const * widget = tree . find(id + ".value");
                                             if (!widget)
                                                 {
                                                 return;
                                                 }
                                             std::vector <MenuItem> choices;
                                             for (std::size_t i = 0ULL; i < renderer::techniques . size(); ++i)
                                                 {
                                                 choices . push_back(
                                                                     {
                                                                     .id = id + ".technique." + std::to_string(i),
                                                                     .label = renderer::techniques[i] . label,
                                                                     .choose = [commit, i] { commit(std::to_wstring(i)); }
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
            auto const display = definition . unit == "m" ? scene::format_distance_meters(std::get <float>(scalar), meters) : value;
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
        auto const           scope             = scopes[static_cast <unsigned>(settings . scopes[index])];
        auto const           viewport_override = definition . key == "ambient_occlusion" && id . starts_with("level.render.") &&
                                                 std::get <bool>(scalar) != frame . ambient_occlusion;
        auto const source = std::wstring(scope) + (viewport_override ? L" · Viewport off" : L"");
        label(list, id + ".scope", {.x = 4.0F, .y = y + 27.0F, .width = w - 83.0F, .height = 20.0F}, source, overridden ? accent : muted);
        button(
               list,
               id + ".override",
               {.x = w - 76.0F, .y = y + 27.0F, .width = 76.0F, .height = 21.0F},
               overridden ? L"Reset" : L"Override",
               [commit = std::move(commit), overridden, value] { commit(overridden ? std::nullopt : std::optional(value)); }
              );
        }

    void Workspace::State::build_settings(Item & root, Box b)
        {
        using enum RenderParameter;
        auto & dock = region(root, "dock.settings", Role::Panel, b, L"Level settings");
        command(dock, {.x = 10.0F, .y = 7.0F, .width = 103.0F, .height = 26.0F}, L"\u2039 Details", Action::Inspector);
        label(dock, "scene.settings.title", {.x = 121.0F, .y = 7.0F, .width = b . width - 130.0F, .height = 26.0F}, L"Level settings", text, true);
        button(
               dock,
               "scene.settings.category",
               {.x = 10.0F, .y = 42.0F, .width = b . width - 20.0F, .height = 27.0F},
               category_names[static_cast <unsigned>(category)],
               [this, b]
                   {
                   std::vector <MenuItem> items;
                   for (unsigned i = 0U; i < category_names . size(); ++i)
                       {
                       items . push_back(
                                         {
                                         .id = key("settings.category", i),
                                         .label = category_names[i],
                                         .choose = [this, i]
                                             {
                                             category  = static_cast <Category>(i);
                                             details_y = 0.0F;
                                             request();
                                             }
                                         }
                                        );
                       }
                   open_menu("menu.settings.category", {.x = b . x + 10.0F, .y = b . y + 42.0F, .width = b . width - 20.0F, .height = 27.0F}, std::move(items));
                   }
              );
        constexpr float render_row = 54.0F, component_row = 36.0F;
        auto const &    schema     = scene::render_setting_schema();
        auto const      group      = static_cast <unsigned>(category);
        auto const      count      = std::ranges::count_if(
                                                           schema,
                                                           [group](auto const & setting)
                                                               {
                                                               return static_cast <unsigned>(setting . group) == group;
                                                               }
                                                          );
        Box const  bounds{.x = 10.0F, .y = 80.0F, .width = b . width - 22.0F, .height = std::max(0.0F, b . height - 118.0F)};
        auto const extent = render_row * static_cast <float>(count) +
                            (category == Category::Lighting ? 4.0F * component_row : category == Category::Camera ? 3.0F * component_row : 0.0F);
        auto &     list = scroll(dock, "scene.settings.properties", bounds, L"Level rendering properties", details_y, extent);
        auto const w    = bounds . width - 8.0F;
        float      y    = -details_y;
        for (std::size_t i = 0ULL; i < schema . size(); ++i)
            {
            if (static_cast <unsigned>(schema[i] . group) != group)
                {
                continue;
                }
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
                                   auto const action = value ? Action::EditLevelSetting : Action::ResetLevelSetting;
                                   send({.action = action, .index = static_cast <int>(i), .value = value ? std::move(*value) : std::wstring{}}, true);
                                   }
                              );
            y += render_row;
            }
        auto const param = [&](RenderParameter id, std::wstring title, float const value, bool const units = false, bool const enabled = true)
            {
            auto const index = static_cast <unsigned>(id);
            label(list, key("setting.label", index), {.x = 4.0F, .y = y, .width = w - 103.0F, .height = 28.0F}, title);
            edit_field(
                       list,
                       key("settings.value", index),
                       {.x = w - 99.0F, .y = y, .width = 98.0F, .height = 27.0F},
                       std::move(title),
                       units ? scene::format_distance_meters(value, meters) : number(value),
                       [this, index](std::wstring value)
                           {
                           send({.action = Action::CommitRenderParameter, .index = static_cast <int>(index), .value = std::move(value)}, true);
                           },
                       enabled
                      );
            y += component_row;
            };
        if (category == Category::Lighting)
            {
            auto const * environment_record = native_assets . find(environment . texture);
            bool const   has_environment    = static_cast <bool>(environment . texture);
            label(
                  list,
                  "settings.environment",
                  {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 28.0F},
                  environment_record ? wide(environment_record -> name) : L"HDR environment",
                  muted
                 );
            y += component_row;
            command(list, {.x = 0.0F, .y = y, .width = w - 79.0F, .height = 28.0F}, L"Choose HDR\u2026", Action::ChooseEnvironment);
            command(list, {.x = w - 74.0F, .y = y, .width = 74.0F, .height = 28.0F}, L"Clear HDR", Action::ClearEnvironment, has_environment);
            y += component_row;
            param(EnvironmentStrength, L"HDR scale (cd/m\u00b2)", environment . strength, false, has_environment);
            param(EnvironmentYaw, L"HDR yaw (\u00b0)", environment . yaw_degrees, false, has_environment);
            }
        else if (category == Category::Camera)
            {
            param(CameraNear, L"Near clip", authored_camera . near_distance_m, true);
            param(CameraFar, L"Far clip", authored_camera . far_distance_m, true);
            command(list, {.x = 0.0F, .y = y, .width = w, .height = 28.0F}, L"Set level camera from viewport", Action::UseCamera);
            }
        scrollbar(dock, "scene.settings.scroll", {.x = b . width - 12.0F, .y = bounds . y, .width = 10.0F, .height = bounds . height}, details_y, extent);
        command(
                dock,
                {.x = 10.0F, .y = b . height - 31.0F, .width = b . width - 20.0F, .height = 24.0F},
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
        auto const loaded = assets::load_derived_data_preferences();
        auto &     form   = modal . cache_preferences . emplace();
        form . draft      = loaded . preferences;
        form . budget     = budget_value(form . draft . budget_bytes);
        form . used_bytes = assets::derived_data_usage(assets::derived_data_options());
        if (!loaded . diagnostic . empty())
            {
            modal . message = wide("Using default settings. " + loaded . diagnostic);
            }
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
        modal . project_settings . emplace(Workspace::State::ProjectSettingsForm{.draft = std::move(value), .apply = std::move(apply)});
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

    void Workspace::State::finish_modal(unsigned const choice)
        {
        if (!modal)
            {
            return;
            }
        commit_edit(choice != 0U);
        if (choice == 0U && modal -> cache_preferences)
            {
            try
                {
                auto &       form   = *modal -> cache_preferences;
                auto const & budget = assets::derived_data_setting_schema() . back();
                assets::set_derived_data_setting(form . draft, budget, read_budget(form . budget, form . draft . budget_bytes));
                auto effective = assets::effective_derived_data_options(form . draft);
                if (!form . draft . directory . empty() && !assets::derived_data_directory_override() &&
                    !assets::derived_data_directory_usable(effective))
                    {
                    throw std::invalid_argument("Choose an available directory for the cache.");
                    }
                assets::save_derived_data_preferences(form . draft);
                assets::set_derived_data_options(effective);
                }
            catch (std::exception const & error)
                {
                modal -> error = wide(error . what());
                request();
                return;
                }
            }
        else if (choice == 0U && !modal -> error . empty())
            {
            return;
            }
        tree . focus({});
        close_menu();
        auto finished = std::exchange(modal, std::nullopt);
        request();
        if (finished -> respond)
            {
            finished -> respond(choice);
            }
        else if (choice == 0U && finished -> apply)
            {
            finished -> apply(finished -> draft);
            }
        else if (choice == 0U && finished -> apply_color)
            {
            finished -> apply_color(finished -> color);
            }
        else if (choice == 0U && finished -> apply_text)
            {
            finished -> apply_text(std::move(finished -> entry));
            }
        else if (choice == 0U && finished -> project_settings)
            {
            auto & form = *finished -> project_settings;
            form . apply(std::move(form . draft));
            }
        }

    void Workspace::State::build_cache_preferences(Item & dialog, float const w)
        {
        auto const & form                         = *modal -> cache_preferences;
        auto const & [enabled, directory, budget] = assets::derived_data_setting_schema();
        auto const   effective                    = assets::derived_data_options();
        bool const   usable                       = assets::derived_data_directory_usable(effective);
        bool const   overridden                   = assets::derived_data_directory_override() . has_value();
        label(dialog, "ddc.category", {.x = 16.0F, .y = 45.0F, .width = w - 32.0F, .height = 24.0F}, L"Derived Data Cache", text, true);
        button(
               dialog,
               "ddc.enabled",
               {.x = 16.0F, .y = 76.0F, .width = w - 32.0F, .height = 27.0F},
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

        label(dialog, "ddc.budget.label", {.x = 17.0F, .y = 111.0F, .width = w - 145.0F, .height = 27.0F}, wide(budget . label) + L" (GiB)");
        tooltips["ddc.budget.label"] = wide(budget . description);
        edit_field(
                   dialog,
                   "ddc.budget",
                   {.x = w - 120.0F, .y = 111.0F, .width = 104.0F, .height = 27.0F},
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
              {.x = 17.0F, .y = 145.0F, .width = w - 34.0F, .height = 20.0F},
              overridden ? L"Cache location set by TAJSENGINE_DERIVED_DATA" : wide(directory . label) + L" (blank uses the default)"
             );
        tooltips["ddc.directory.label"] = wide(directory . description);
        if (overridden)
            {
            label(dialog, "ddc.directory.override", {.x = 17.0F, .y = 167.0F, .width = w - 34.0F, .height = 27.0F}, effective . directory . wstring(), muted);
            tooltips["ddc.directory.override"] = effective . directory . wstring();
            }
        else
            {
            edit_field(
                       dialog,
                       "ddc.directory",
                       {.x = 16.0F, .y = 167.0F, .width = w - 32.0F, .height = 27.0F},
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

        auto const details = !usable ?
                                 L"Cache location unavailable" :
                                 (effective . enabled ? L"Enabled · " : L"Disabled · ") + cache_size(form . used_bytes) +
                                 L" used of " + cache_size(effective . budget_bytes);
        label(dialog, "ddc.usage", {.x = 17.0F, .y = 201.0F, .width = w - 34.0F, .height = 22.0F}, details, usable ? text : warning);
        if (!overridden)
            {
            auto const location = effective . directory . empty() ? L"No cache location" : effective . directory . wstring();
            label(dialog, "ddc.effective_directory", {.x = 17.0F, .y = 225.0F, .width = w - 34.0F, .height = 22.0F}, location, muted);
            tooltips["ddc.effective_directory"] = location;
            }
        label(dialog, "ddc.eviction", {.x = 17.0F, .y = 248.0F, .width = w - 34.0F, .height = 22.0F}, L"Least recently used products are evicted over budget.", muted);

        button(
               dialog,
               "ddc.clear",
               {.x = 16.0F, .y = 279.0F, .width = 110.0F, .height = 27.0F},
               L"Clear cache",
               [this]
                   {
                   auto &     form    = *modal -> cache_preferences;
                   auto const current = assets::derived_data_options();
                   auto const removed = assets::clear_derived_data(current);
                   form . used_bytes  = assets::derived_data_usage(current);
                   form . status      = removed ?
                                            L"Removed " + cache_size(removed) :
                                            form . used_bytes == 0ULL ?
                                                L"Cache is empty" :
                                                L"Cache is busy or could not be cleared";
                   request();
                   },
               usable
              );
        button(
               dialog,
               "ddc.refresh",
               {.x = 133.0F, .y = 279.0F, .width = 115.0F, .height = 27.0F},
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
               {.x = 255.0F, .y = 279.0F, .width = 136.0F, .height = 27.0F},
               L"Reset to defaults",
               [this]
                   {
                   commit_edit(true);
                   auto & form = *modal -> cache_preferences;
                   for (auto const & setting : assets::derived_data_setting_schema())
                       {
                       assets::set_derived_data_setting(form . draft, setting, std::nullopt);
                       }
                   form . budget = budget_value(form . draft . budget_bytes);
                   modal -> error . clear();
                   request();
                   }
              );
        auto const & cache_message = form . status . empty() ? modal -> message : form . status;
        label(dialog, "ddc.status", {.x = 17.0F, .y = 309.0F, .width = w - 34.0F, .height = 23.0F}, cache_message, form . status . empty() ? warning : muted);
        tooltips["ddc.status"] = cache_message;
        }

    void Workspace::State::build_project_settings(Item & dialog, float w, float h)
        {
        auto &     form         = *modal -> project_settings;
        bool const quality      = !form . layer . empty();
        bool const active       = form . layer == form . draft . selected_profile;
        auto const active_label = form . draft . selected_profile . empty() ?
                                      L"Active layer · Project defaults" :
                                      L"Active profile · " + wide(form . draft . selected_profile);
        label(dialog, "project.settings.active_layer", {.x = 16.0F, .y = 43.0F, .width = w - 34.0F, .height = 21.0F}, active_label, muted);

        auto & layer_picker = button(
                                     dialog,
                                     "project.settings.layer",
                                     {.x = 16.0F, .y = 69.0F, .width = w - 153.0F, .height = 29.0F},
                                     quality ? wide(form . layer) : L"Project defaults",
                                     [this]
                                         {
                                         auto const * anchor = tree . find("project.settings.layer");
                                         if (!anchor)
                                             {
                                             return;
                                             }
                                         auto const select = [this](std::string layer)
                                             {
                                             auto & form         = *modal -> project_settings;
                                             form . layer        = std::move(layer);
                                             form . profile_name = wide(form . layer);
                                             form . scroll_y     = 0.0F;
                                             modal -> error . clear();
                                             request();
                                             };
                                         std::vector <MenuItem> layers{
                                                 {.id = "project.settings.layer.default", .label = L"Project defaults", .choose = [select] { select({}); }}
                                                 };
                                         for (auto const & [name, values] : modal -> project_settings -> draft . profiles)
                                             {
                                             static_cast <void>(values);
                                             layers . push_back(
                                                                {
                                                                .id = key("project.settings.layer.profile", layers . size()),
                                                                .label = wide(name),
                                                                .choose = [select, name] { select(name); }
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
               {.x = w - 126.0F, .y = 69.0F, .width = 110.0F, .height = 29.0F},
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
                   {.x = 16.0F, .y = 108.0F, .width = w - 259.0F, .height = 27.0F},
                   L"Quality profile name",
                   form . profile_name,
                   [this](std::wstring name)
                       {
                       modal -> project_settings -> profile_name = std::move(name);
                       modal -> error . clear();
                       request();
                       }
                  );
        auto const save_profile = [this](bool const rename)
            {
            auto &     form = *modal -> project_settings;
            auto const name = utf8(form . profile_name);
            try
                {
                auto       candidate = form . draft;
                auto const existing  = candidate . profiles . find(form . layer);
                if (rename && name == form . layer)
                    {
                    return;
                    }
                auto const layer = rename ? existing -> second : scene::RenderSettingsLayer{};
                if (!candidate . profiles . emplace(name, layer) . second)
                    {
                    throw std::invalid_argument("A quality profile already uses that name.");
                    }
                if (rename)
                    {
                    if (candidate . selected_profile == form . layer)
                        {
                        candidate . selected_profile = name;
                        }
                    candidate . profiles . erase(existing);
                    }
                scene::validate_project_render_settings(candidate);
                form . draft    = std::move(candidate);
                form . layer    = name;
                form . scroll_y = 0.0F;
                modal -> error . clear();
                }
            catch (std::exception const & error)
                {
                modal -> error = wide(error . what());
                }
            request();
            };
        button(dialog, "project.settings.add_profile", {.x = w - 235.0F, .y = 108.0F, .width = 62.0F, .height = 27.0F}, L"New", [save_profile] { save_profile(false); });
        button(
               dialog,
               "project.settings.rename_profile",
               {.x = w - 166.0F, .y = 108.0F, .width = 73.0F, .height = 27.0F},
               L"Rename",
               [save_profile] { save_profile(true); },
               quality
              );
        button(
               dialog,
               "project.settings.remove_profile",
               {.x = w - 86.0F, .y = 108.0F, .width = 70.0F, .height = 27.0F},
               L"Remove",
               [this]
                   {
                   auto & form = *modal -> project_settings;
                   if (form . draft . selected_profile == form . layer)
                       {
                       form . draft . selected_profile . clear();
                       }
                   form . draft . profiles . erase(form . layer);
                   form . layer . clear();
                   form . profile_name . clear();
                   modal -> error . clear();
                   form . scroll_y = 0.0F;
                   request();
                   },
               quality
              );

        auto & group_picker = button(
                                     dialog,
                                     "project.settings.group",
                                     {.x = 16.0F, .y = 149.0F, .width = w - 32.0F, .height = 27.0F},
                                     category_names[form . group],
                                     [this]
                                         {
                                         auto const * anchor = tree . find("project.settings.group");
                                         if (!anchor)
                                             {
                                             return;
                                             }
                                         std::vector <MenuItem> groups;
                                         for (unsigned i = 0U; i < static_cast <unsigned>(Category::Camera); ++i)
                                             {
                                             groups . push_back(
                                                                {
                                                                .id = key("project.settings.group", i),
                                                                .label = category_names[i],
                                                                .choose = [this, i]
                                                                    {
                                                                    modal -> project_settings -> group    = i;
                                                                    modal -> project_settings -> scroll_y = 0.0F;
                                                                    request();
                                                                    }
                                                                }
                                                               );
                                             }
                                         open_menu("menu.project.settings.group", anchor -> bounds, std::move(groups));
                                         }
                                    );
        style_button(group_picker, Icon::None, false, false, false, true);

        auto const & schema = scene::render_setting_schema();
        auto const   count  = std::ranges::count_if(
                                                    schema,
                                                    [&](auto const & setting)
                                                        {
                                                        return static_cast <unsigned>(setting . group) == form . group;
                                                        }
                                                   );
        constexpr float row = 54.0F;
        auto const      extent = static_cast <float>(count) * row;
        Box const       bounds{.x = 16.0F, .y = 184.0F, .width = w - 43.0F, .height = std::max(0.F, h - 252.0F)};
        auto &          list = scroll(dialog, "project.settings.render", bounds, L"Project render settings", form . scroll_y, extent);
        auto            displayed = form . draft;
        displayed . selected_profile = form . layer;
        auto const   resolved = scene::resolve_render_settings(displayed);
        auto const & layer = quality ? form . draft . profiles . at(form . layer) : form . draft . defaults;
        float        y = -form . scroll_y;
        for (std::size_t i = 0ULL; i < schema . size(); ++i)
            {
            if (static_cast <unsigned>(schema[i] . group) != form . group)
                {
                continue;
                }
            auto const setting = schema[i] . key;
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
                                       auto const parsed = value ? std::optional(utf8(*value)) : std::nullopt;
                                       scene::edit_render_setting(
                                                                  layer,
                                                                  setting,
                                                                  parsed ? std::optional <std::string_view>(*parsed) : std::nullopt
                                                                 );
                                       modal -> error . clear();
                                       }
                                   catch (std::exception const & error)
                                       {
                                       modal -> error = wide(error . what());
                                       }
                                   request();
                                   }
                              );
            y += row;
            }
        scrollbar(dialog, "project.settings.scroll", {.x = w - 24.0F, .y = bounds . y, .width = 9.0F, .height = bounds . height}, form . scroll_y, extent);
        }

    void Workspace::State::build_modal(Item & root)
        {
        if (!modal)
            {
            return;
            }
        auto const inactivate = [&](auto && self, Item & item) -> void
            {
            item . enabled   = false;
            item . focusable = false;
            item . actions . clear();
            item . on_action = {};
            item . on_input  = {};
            for (auto const & child : item . children)
                {
                self(self, *child);
                }
            };
        for (auto const & child : root . children)
            {
            inactivate(inactivate, *child);
            }
        auto backdrop          = node("modal.backdrop", Role::None, {.x = 0.0F, .y = 0.0F, .width = width, .height = height});
        backdrop . block_input = true;
        backdrop . on_paint    = [](Item const & self, DrawList & out)
            {
            surface(out, self . bounds, ui::rgb(0x101019, .72F));
            };
        backdrop . on_input = [](Item &, InputEvent const &) { return InputReply::Handled; };
        root . add(std::move(backdrop));
        bool const options           = static_cast <bool>(modal -> apply);
        bool const cache_preferences = modal -> cache_preferences . has_value();
        bool const project_settings  = modal -> project_settings . has_value();
        bool const pick              = static_cast <bool>(modal -> apply_color);
        bool const text_prompt       = static_cast <bool>(modal -> apply_text);
        bool const confirm           = !modal -> confirm_button . empty();
        auto const w                 = std::min(project_settings ? 560.F : 490.F, width - 24.0F);
        auto const h                 = project_settings ?
                                           std::min(555.F, height - 24.0F) :
                                           cache_preferences ?
                                               400.F :
                                               options ?
                                                   358.F :
                                                   pick ?
                                                       208.F :
                                                       170.F;
        auto & dialog        = region(root, "modal", Role::Dialog, {.x = (width - w) * .5F, .y = (height - h) * .5F, .width = w, .height = h}, modal -> title);
        dialog . block_input = true;
        label(dialog, "modal.title", {.x = 16.0F, .y = 10.0F, .width = w - 32.0F, .height = 28.0F}, modal -> title, accent, true);
        float y = 48.0F;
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
            for (auto const & setting : editor_setting_schema())
                {
                if (setting . presentation_key . empty())
                    {
                    continue;
                    }
                auto const id    = std::string(setting . presentation_key);
                auto const title = wide(setting . label) + (setting . unit . empty() ? L"" : L" (" + wide(setting . unit) + L")");
                auto const value = setting . get(modal -> draft);
                tooltips[id]     = wide(setting . description);
                if (auto const * enabled = std::get_if <bool>(&value))
                    {
                    button(
                           dialog,
                           id,
                           {.x = 16.0F, .y = y, .width = w - 32.0F, .height = 27.0F},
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
                          {.x = 17.0F, .y = y, .width = w - 145.0F, .height = 27.0F},
                          setting . key == "frame_limit" ? title + L" · 0 is unlimited" : title
                         );
                    edit_field(
                               dialog,
                               id,
                               {.x = w - 120.0F, .y = y, .width = 104.0F, .height = 27.0F},
                               title,
                               wide(core::format_setting_value(value)),
                               [this, definition = &setting](std::wstring const & input)
                                   {
                                   try
                                       {
                                       edit_editor_setting(modal -> draft, *definition, utf8(input));
                                       modal -> error . clear();
                                       }
                                   catch (std::exception const & error)
                                       {
                                       modal -> error = wide(error . what());
                                       }
                                   request();
                                   }
                              );
                    }
                y += 33.0F;
                }
            button(
                   dialog,
                   "prefs.reset",
                   {.x = 17.0F, .y = y + 1.0F, .width = 144.0F, .height = 27.0F},
                   L"Reset to defaults",
                   [this]
                       {
                       commit_edit(true);
                       for (auto const & setting : editor_setting_schema())
                           {
                           if (!setting . presentation_key . empty())
                               {
                               edit_editor_setting(modal -> draft, setting, std::nullopt);
                               }
                           }
                       modal -> error . clear();
                       request();
                       }
                  );
            }
        else if (pick)
            {
            float const             column = (w - 32.0F) / 3.0F;
            std::array const        channels{&DirectX::XMFLOAT3::x, &DirectX::XMFLOAT3::y, &DirectX::XMFLOAT3::z};
            std::array const        names{L"Red", L"Green", L"Blue"};
            float const             scale = std::max({1.0F, modal -> color . x, modal -> color . y, modal -> color . z});
            DirectX::XMFLOAT3 const normalized{modal -> color . x / scale, modal -> color . y / scale, modal -> color . z / scale};
            auto                    swatch = node("color.preview", Role::Image, {.x = 17.0F, .y = y, .width = w - 34.0F, .height = 34.0F}, L"Color preview");
            auto const              hex    = color_code(normalized);
            swatch . value                 = hex;
            swatch . on_paint              = [fill = ui::rgb(static_cast <unsigned>(std::wcstoul(hex . c_str() + 1, nullptr, 16)))](
                            Item const & self,
                            DrawList &   out
                            )
                        {
                        surface(out, self . bounds, fill, true);
                        };
            dialog . add(std::move(swatch));
            y += 41.0F;
            for (unsigned i = 0U; i < channels . size(); ++i)
                {
                auto const channel = channels[i];
                auto const x       = 16.0F + column * static_cast <float>(i);
                label(dialog, key("color.label", i), {.x = x, .y = y, .width = column - 5.0F, .height = 20.0F}, names[i]);
                edit_field(
                           dialog,
                           key("color.linear", i),
                           {.x = x, .y = y + 20.0F, .width = column - 5.0F, .height = 26.0F},
                           names[i],
                           number(modal -> color .* channel),
                           [this, channel](std::wstring const & value)
                               {
                               wchar_t *  end       = nullptr;
                               auto const component = std::wcstof(value . c_str(), &end);
                               if (end == value . c_str() || *end || !std::isfinite(component) || component < 0.0F)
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
                       {.x = 17.0F, .y = 52.0F, .width = w - 34.0F, .height = 29.0F},
                       modal -> title,
                       modal -> entry,
                       [this](std::wstring value) { modal -> entry = std::move(value); }
                      );
            }
        else
            {
            label(dialog, "modal.message", {.x = 17.0F, .y = y, .width = w - 34.0F, .height = 62.0F}, modal -> message);
            }
        label(dialog, "modal.error", {.x = 17.0F, .y = h - 63.0F, .width = w - 34.0F, .height = 23.0F}, modal -> error, warning);
        auto const button_y = h - 37.0F;
        if (confirm)
            {
            button(
                   dialog,
                   "modal.confirm",
                   {.x = w - 169.0F, .y = button_y, .width = 74.0F, .height = 27.0F},
                   modal -> confirm_button,
                   [this] { finish_modal(0U); },
                   true,
                   true
                  );
            }
        else if (!options && !cache_preferences && !project_settings && !pick && !text_prompt)
            {
            button(dialog, "modal.save", {.x = w - 247.0F, .y = button_y, .width = 70.0F, .height = 27.0F}, modal -> accept_button, [this] { finish_modal(0U); }, true, true);
            button(dialog, "modal.discard", {.x = w - 170.0F, .y = button_y, .width = 75.0F, .height = 27.0F}, modal -> alternate_button, [this] { finish_modal(1U); });
            }
        else
            {
            button(dialog, "modal.apply", {.x = w - 169.0F, .y = button_y, .width = 74.0F, .height = 27.0F}, L"Apply", [this] { finish_modal(0U); }, true, true);
            }
        button(dialog, "modal.cancel", {.x = w - 87.0F, .y = button_y, .width = 72.0F, .height = 27.0F}, L"Cancel", [this] { finish_modal(2U); });
        }
    } // namespace tajs::editor
