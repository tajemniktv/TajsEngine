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

namespace tajs::editor
    {
    using namespace ui;
    using assets::AssetId;
    using assets::AssetKind;
    using assets::AssetRecord;

    namespace
        {
        std::wstring_view kind_label(AssetKind kind)
            {
            constexpr std::array labels{
                    L"Static mesh",
                    L"Material",
                    L"Material instance",
                    L"Texture 2D",
                    L"Environment texture",
                    L"Blueprint"
                    };
            return labels . at(static_cast <unsigned>(kind));
            }

        std::wstring_view kind_label(AssetRecord const & record)
            {
            return record . composition_role() == assets::CompositionRole::Scene ? L"Scene" : kind_label(record . kind());
            }

        bool material_kind(AssetKind kind)
            {
            return kind == AssetKind::Material || kind == AssetKind::MaterialInstance;
            }

        bool placeable_kind(AssetKind kind)
            {
            return kind == AssetKind::StaticMesh || kind == AssetKind::Composition;
            }

        std::wstring asset_name(assets::AssetDatabase const & database, AssetId id, std::wstring_view const empty)
            {
            if (auto const * record = database . find(id))
                {
                return wide(record -> name);
                }
            return id ? L"Missing asset" : std::wstring(empty);
            }

        Color display_color(DirectX::XMFLOAT3 color)
            {
            auto const channel = [](float value)
                {
                value = std::clamp(value, 0.F, 1.F);
                return value <= .0031308F ? 12.92F * value : 1.055F * std::pow(value, 1.F / 2.4F) - .055F;
                };
            return {.r = channel(color . x), .g = channel(color . y), .b = channel(color . z), .a = 1.0F};
            }
        } // namespace

    std::vector <AssetEvent> Workspace::take_asset_events()
        {
        return std::exchange(state_ -> asset_events, {});
        }

    void Workspace::State::send_asset(AssetEvent event)
        {
        event . scene_session = session;
        asset_events . push_back(std::move(event));
        }

    void Workspace::set_project_levels(std::span <scene::NativeLevelEntry const> levels)
        {
        state_ -> project_levels . assign(levels . begin(), levels . end());
        state_ -> request();
        }

    AssetId Workspace::reference_target() const
        {
        return state_ -> show_asset_references ? state_ -> active_asset : AssetId{};
        }

    void Workspace::set_project_references(AssetId target, std::optional <std::vector <scene::ProjectReference>> references)
        {
        auto & s = *state_;
        if (s . show_asset_references && s . active_asset == target)
            {
            s . project_references = std::move(references);
            s . request();
            }
        }

    void Workspace::set_native_assets(assets::AssetDatabase const & database, AssetId selected, bool const reset_selection)
        {
        auto & s = *state_;
        if (reset_selection)
            {
            s . native_asset_filter = State::AssetFilter::All;
            s . active_asset        = {};
            s . assets_y            = 0.0F;
            s . asset_details_y     = 0.0F;
            s . image_metadata_source . reset();
            s . show_asset_references = false;
            s . project_references . reset();
            if (s . page == Panel::AssetInspector)
                {
                s . page = Panel::Inspector;
                }
            }
        s . native_assets = database;
        std::erase_if(s . asset_thumbnails, [&](auto const & entry) { return !database . find(entry . first); });
        for (auto const & record : database . records())
            {
            if (!s . asset_thumbnails . contains(record . id))
                {
                s . asset_thumbnails . emplace(record . id, s . next_asset_thumbnail++);
                }
            }
        if (!database . find(s . active_asset))
            {
            s . active_asset = {};
            if (s . page == Panel::AssetInspector)
                {
                s . page = Panel::Inspector;
                }
            }
        if (selected && database . find(selected))
            {
            if (s . active_asset != selected)
                {
                s . native_asset_filter = State::AssetFilter::All;
                s . asset_search . clear();
                s . inspect_asset(selected);
                }
            }
        s . request();
        }

    TextureId Workspace::State::asset_thumbnail(AssetId id) const
        {
        auto const token = asset_thumbnails . find(id);
        return token != asset_thumbnails . end() ? token -> second : 0ULL;
        }

    TextureId Workspace::native_asset_thumbnail(AssetId id) const
        {
        return state_ -> asset_thumbnail(id);
        }

    void Workspace::State::inspect_asset(AssetId id)
        {
        if (!native_assets . find(id))
            {
            return;
            }
        if (active_asset != id)
            {
            asset_details_y       = 0.0F;
            show_asset_references = false;
            project_references . reset();
            }
        active_asset           = id;
        focus_viewport         = false;
        auto next              = layout;
        next . details_visible = true;
        next . scene_settings  = false;
        if (next . details_dock == DockSide::Left)
            {
            next . left_dock_tab = DockPanel::Details;
            }
        else
            {
            next . right_dock_tab = DockPanel::Details;
            }
        apply_layout(next);
        page = Panel::AssetInspector;
        request();
        }

    void Workspace::State::ask_asset_text(std::wstring title, std::wstring initial, std::function <void(std::wstring)> apply)
        {
        commit_edit(false);
        tree . cancel();
        tree . focus({});
        close_menu();
        auto & prompt       = modal . emplace();
        prompt . title      = std::move(title);
        prompt . entry      = std::move(initial);
        prompt . apply_text = std::move(apply);
        pending_focus       = "modal.asset_value";
        request();
        }

    void Workspace::State::open_asset_choices(
            std::string                               popup_id,
            std::string_view const                    anchor,
            std::function <bool(AssetRecord const &)> const & filter,
            std::function <void(AssetId)> const &     choose,
            std::vector <MenuItem>                    extra
            )
        {
        for (auto const & record : native_assets . records())
            {
            if (!filter(record))
                {
                continue;
                }
            extra . push_back(
                              {
                              .id = "asset.choice." + assets::asset_id_string(record . id),
                              .label = wide(record . name),
                              .choose = [choose, id = record . id] { choose(id); }
                              }
                             );
            }
        if (extra . empty())
            {
            extra . push_back({.id = "asset.choice.empty", .label = L"No compatible assets", .choose = {}, .enabled = false});
            }
        auto const * item = tree . find(anchor);
        open_menu(std::move(popup_id), item ? item -> bounds : Box{.x = width * .5F, .y = height * .25F, .width = 0.0F, .height = 0.0F}, std::move(extra), true);
        }

    void Workspace::State::open_asset_actions(AssetRecord const & record, Box at)
        {
        auto const             id          = record . id;
        auto const             name        = wide(record . name);
        auto const             folder      = record . folder . generic_wstring();
        auto const             kind        = record . kind();
        auto const             send_intent = [this, id](AssetAction action) { send_asset({.action = action, .asset = id}); };
        std::vector <MenuItem> items;
        if (placeable_kind(kind))
            {
            items . push_back(
                              {
                              .id = "asset.place",
                              .label = kind == AssetKind::Composition ? L"Place editable copy" : L"Place in level",
                              .choose = [send_intent] { send_intent(AssetAction::Place); }
                              }
                             );
            }
        if (kind == AssetKind::Composition)
            {
            auto const entity = object ? object -> id : 0ULL;
            items . push_back(
                              {
                              .id = "asset.update_prefab",
                              .label = L"Update from selected hierarchy",
                              .choose = [this, id, entity]
                                  {
                                  send_asset({.action = AssetAction::UpdateComposition, .asset = id, .entity = entity});
                                  },
                              .enabled = entity != 0ULL
                              }
                             );
            }
        if (kind == AssetKind::EnvironmentTexture)
            {
            items . push_back(
                              {
                              .id = "asset.environment",
                              .label = L"Use as level environment",
                              .choose = [send_intent] { send_intent(AssetAction::SetEnvironment); }
                              }
                             );
            }
        if (material_kind(kind))
            {
            items . push_back(
                              {
                              .id = "asset.instance",
                              .label = L"Create material instance",
                              .choose = [this, id, name]
                                  {
                                  ask_asset_text(
                                                 L"Create material instance",
                                                 name + L" Instance",
                                                 [this, id](std::wstring value)
                                                     {
                                                     send_asset(
                                                                {
                                                                .action    = AssetAction::Create,
                                                                .reference = id,
                                                                .kind      = AssetKind::MaterialInstance,
                                                                .value     = std::move(value)
                                                                }
                                                               );
                                                     }
                                                );
                                  }
                              }
                             );
            }
        auto const prompt_value = [this, id](AssetAction action, std::wstring title, std::wstring initial)
            {
            ask_asset_text(
                           std::move(title),
                           std::move(initial),
                           [this, id, action](std::wstring value)
                               {
                               send_asset({.action = action, .asset = id, .value = std::move(value)});
                               }
                          );
            };
        items . push_back(
                          {
                          .id = "asset.duplicate",
                          .label = L"Duplicate",
                          .choose = [prompt_value, name]
                              {
                              prompt_value(AssetAction::Duplicate, L"Duplicate asset", name + L" Copy");
                              }
                          }
                         );
        items . push_back(
                          {
                          .id = "asset.rename",
                          .label = L"Rename",
                          .choose = [prompt_value, name]
                              {
                              prompt_value(AssetAction::Rename, L"Rename asset", name);
                              }
                          }
                         );
        items . push_back(
                          {
                          .id = "asset.move",
                          .label = L"Move to folder",
                          .choose = [prompt_value, folder]
                              {
                              prompt_value(AssetAction::Move, L"Project folder (blank for root)", folder);
                              }
                          }
                         );
        if (!record . source . empty())
            {
            items . push_back({
                    .id = "asset.reimport",
                    .label = L"Reimport",
                    .choose = [send_intent] { send_intent(AssetAction::Reimport); },
                    .enabled = !assets_busy
                    });
            items . push_back({
                    .id = "asset.relink",
                    .label = L"Relink source",
                    .choose = [send_intent] { send_intent(AssetAction::Relink); },
                    .enabled = !assets_busy
                    });
            }
        items . push_back(
                          {
                          .id = "asset.references",
                          .label = L"Find references",
                          .choose = [this, id]
                              {
                              inspect_asset(id);
                              show_asset_references = true;
                              asset_details_y       = 0.0F;
                              send_asset({.action = AssetAction::FindReferences, .asset = id});
                              request();
                              }
                          }
                         );
        items . push_back(
                          {
                          .id = "asset.delete",
                          .label = L"Delete asset",
                          .choose = [this, name, send_intent]
                              {
                              auto & prompt           = modal . emplace();
                              prompt . title          = L"Delete asset";
                              prompt . message        = std::format(L"Delete \"{}\" from the project?", name);
                              prompt . confirm_button = L"Delete";
                              prompt . respond        = [send_intent](unsigned const choice)
                                  {
                                  if (!choice)
                                      {
                                      send_intent(AssetAction::Delete);
                                      }
                                  };
                              request();
                              }
                          }
                         );
        open_menu("menu.asset.actions", at, std::move(items));
        }

    void Workspace::State::build_native_assets(Item & root, Box b)
        {
        auto &               dock          = region(root, "dock.content", Role::Panel, b, L"Content");
        bool const           docked_below  = layout . content_dock == DockSide::Bottom;
        bool const           grid          = asset_grid . value_or(docked_below);
        float const          toolbar_y     = docked_below ? 7.F : 35.F;
        bool const           sidebar       = b . width >= 560.0F && b . height - toolbar_y >= 155.0F;
        float const          sidebar_width = sidebar ? 130.F : 0.0F;
        float const          start         = sidebar_width + 9.0F;
        constexpr std::array categories{L"All assets", L"Meshes", L"Materials", L"Textures", L"Scenes & Blueprints", L"Levels"};
        constexpr std::array category_icons{Icon::Folder, Icon::Box, Icon::Material, Icon::Image, Icon::Hierarchy, Icon::Log};
        auto const           select_category = [this](unsigned index)
            {
            native_asset_filter = static_cast <AssetFilter>(index);
            assets_y            = 0.0F;
            request();
            };
        if (!docked_below)
            {
            label(dock, "content.title", {.x = 9.0F, .y = 3.0F, .width = b . width - 20.0F, .height = 28.0F}, L"Project assets", text, true);
            }

        float      search_y       = toolbar_y;
        auto const current_filter = static_cast <unsigned>(native_asset_filter);
        if (sidebar)
            {
            auto & groups = region(
                                   dock,
                                   "content.asset_categories",
                                   Role::TabList,
                                   {.x = 7.0F, .y = toolbar_y, .width = sidebar_width - 6.0F, .height = b . height - toolbar_y - 7.0F},
                                   L"Asset types",
                                   header
                                  );
            for (unsigned i = 0U; i < categories . size(); ++i)
                {
                auto & tab = button(
                                    groups,
                                    key("content.asset_type", i),
                                    {.x = 4.0F, .y = 3.0F + static_cast <float>(i * 21U), .width = sidebar_width - 14.0F, .height = 21.0F},
                                    categories[i],
                                    [select_category, i] { select_category(i); },
                                    true,
                                    current_filter == i,
                                    Role::Tab
                                   );
                style_button(tab, category_icons[i], current_filter == i, false, true);
                }
            }
        else
            {
            style_button(
                         button(
                                dock,
                                "content.asset_types",
                                {.x = start, .y = toolbar_y, .width = b . width - start - 10.0F, .height = 25.0F},
                                categories[current_filter],
                                [this, b, toolbar_y, select_category, categories]
                                    {
                                    std::vector <MenuItem> items;
                                    for (unsigned i = 0U; i < categories . size(); ++i)
                                        {
                                        items . push_back(
                                                          {
                                                          .id = key("content.asset_type", i),
                                                          .label = categories[i],
                                                          .choose = [select_category, i] { select_category(i); }
                                                          }
                                                         );
                                        }
                                    open_menu(
                                              "menu.content.asset_types",
                                              {.x = b . x + 9.0F, .y = b . y + toolbar_y, .width = b . width - 19.0F, .height = 25.0F},
                                              std::move(items)
                                             );
                                    }
                               ),
                         Icon::Folder,
                         false,
                         false,
                         true,
                         true
                        );
            search_y += 31.0F;
            }
        constexpr float control_width = 28.0F;
        float const     controls_x    = b . width - 10.0F - control_width * 4.0F;
        edit_field(
                   dock,
                   "content.asset_search",
                   {.x = start, .y = search_y, .width = controls_x - start - 5.0F, .height = 25.0F},
                   L"Search project assets",
                   asset_search,
                   [this](std::wstring value)
                       {
                       asset_search = std::move(value);
                       assets_y     = 0.0F;
                       request();
                       },
                   true,
                   true
                  );
        auto const tool = [&](std::string id, std::wstring name, unsigned const index, Icon icon, std::function <void()> act, bool const active = false)
            {
            auto & widget = button(
                                   dock,
                                   std::move(id),
                                   {.x = controls_x + static_cast <float>(index) * control_width, .y = search_y, .width = 26.0F, .height = 25.0F},
                                   std::move(name),
                                   std::move(act),
                                   true,
                                   active
                                  );
            style_button(widget, icon, active, true, true);
            };
        tool(
             "content.asset_create",
             L"Create or import asset",
             0U,
             Icon::Plus,
             [this, b, controls_x, search_y]
                 {
                 auto const entity = object ? object -> id : 0ULL;
                 auto const create = [this, entity](
                         AssetKind               kind,
                         std::wstring            name,
                         assets::CompositionRole role = assets::CompositionRole::Blueprint
                         )
                     {
                     auto const label = role == assets::CompositionRole::Scene ? L"Scene" : kind_label(kind);
                     ask_asset_text(
                                    L"Create " + std::wstring(label),
                                    std::move(name),
                                    [this, kind, entity, role](std::wstring value)
                                        {
                                        send_asset(
                                                   {
                                                   .action           = AssetAction::Create,
                                                   .kind             = kind,
                                                   .value            = std::move(value),
                                                   .entity           = entity,
                                                   .composition_role = role
                                                   }
                                                  );
                                        }
                                   );
                     };
                 std::vector <MenuItem> items{
                         {.id = "content.asset_new.material", .label = L"New material", .choose = [create] { create(AssetKind::Material, L"Material"); }},
                         {
                         .id = "content.asset_new.composition",
                         .label = L"Blueprint from selected hierarchy",
                         .choose = [create] { create(AssetKind::Composition, L"Blueprint"); },
                         .enabled = entity != 0ULL
                         },
                         {
                         .id = "content.asset_new.scene",
                         .label = L"Scene from selected hierarchy",
                         .choose = [create]
                             {
                             create(AssetKind::Composition, L"Scene", assets::CompositionRole::Scene);
                             },
                         .enabled = entity != 0ULL && active_scene . extension() == L".tlevel"
                         },
                         {
                         .id = "content.asset_import.mesh",
                         .label = L"Import glTF / GLB",
                         .choose = [this] { send_asset({.action = AssetAction::Import}); },
                         .enabled = !assets_busy
                         },
                         {
                         .id = "content.asset_import.image",
                         .label = L"Import texture",
                         .choose = [this]
                             {
                             send_asset({.action = AssetAction::Import, .kind = AssetKind::Texture2D});
                             },
                         .enabled = !assets_busy
                         },
                         {
                         .id = "content.asset_import.hdr",
                         .label = L"Import environment map",
                         .choose = [this]
                             {
                             send_asset({.action = AssetAction::Import, .kind = AssetKind::EnvironmentTexture});
                             },
                         .enabled = !assets_busy
                         },
                         {
                         .id = "content.asset_import.managed_mesh",
                         .label = L"Import glTF / GLB with managed source",
                         .choose = [this]
                             {
                             send_asset({.action = AssetAction::Import, .managed_source = true});
                             },
                         .enabled = project_open && !assets_busy
                         },
                         {
                         .id = "content.asset_import.managed_image",
                         .label = L"Import texture with managed source",
                         .choose = [this]
                             {
                             send_asset({.action = AssetAction::Import, .kind = AssetKind::Texture2D, .managed_source = true});
                             },
                         .enabled = project_open && !assets_busy
                         },
                         {
                         .id = "content.asset_import.managed_hdr",
                         .label = L"Import environment map with managed source",
                         .choose = [this]
                             {
                             send_asset({.action = AssetAction::Import, .kind = AssetKind::EnvironmentTexture, .managed_source = true});
                             },
                         .enabled = project_open && !assets_busy
                         },
                         };
                 open_menu("menu.content.asset_create", {.x = b . x + controls_x, .y = b . y + search_y, .width = 26.0F, .height = 25.0F}, std::move(items));
                 }
            );
        tool("content.asset_save", L"Save project assets", 1U, Icon::Save, [this] { send_asset({.action = AssetAction::Save}); });
        tool(
             "content.asset_grid",
             L"Grid view",
             2U,
             Icon::Grid,
             [this]
                 {
                 asset_grid = true;
                 assets_y   = 0.0F;
                 request();
                 },
             grid
            );
        tool(
             "content.asset_list",
             L"List view",
             3U,
             Icon::List,
             [this]
                 {
                 asset_grid = false;
                 assets_y   = 0.0F;
                 request();
                 },
             !grid
            );

        if (native_asset_filter == AssetFilter::Levels)
            {
            Box const area{.x = start, .y = search_y + 31.0F, .width = b . width - start - 15.0F, .height = std::max(0.F, b . height - search_y - 38.0F)};
            std::vector <scene::NativeLevelEntry const *> matching;
            for (auto const & entry : project_levels)
                {
                if (matches(wide(entry . metadata . name), asset_search))
                    {
                    matching . push_back(&entry);
                    }
                }
            constexpr float row  = 28.0F;
            auto const      content_height = static_cast <float>(matching . size()) * row;
            auto &          list   = scroll(dock, "content.levels", area, L"Project levels", assets_y, content_height);
            if (matching . empty())
                {
                label(list, "content.levels.empty", {.x = 4.0F, .y = 0.0F, .width = area . width - 8.0F, .height = row}, L"No matching levels", muted);
                }
            for (std::size_t i = 0ULL; i < matching . size(); ++i)
                {
                auto const & entry = *matching[i];
                auto &       open  = button(
                                     list,
                                     "content.level." + assets::asset_id_string(entry . metadata . id),
                                       {.x = 0.0F, .y = static_cast <float>(i) * row - assets_y, .width = area . width - 5.0F, .height = row - 2.0F},
                                     wide(entry . metadata . name),
                                     [this, id = entry . metadata . id]
                                         {
                                         send_asset({.action = AssetAction::OpenLevel, .asset = id});
                                         },
                                     true,
                                     entry . path == active_scene
                                    );
                style_button(open, Icon::Log, entry . path == active_scene, false, true);
                }
            return;
            }

        auto const fits_filter = [&](AssetKind kind)
            {
            switch (native_asset_filter)
                {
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
        std::vector <AssetRecord const *> matching;
        for (auto const & record : native_assets . records())
            {
            if (fits_filter(record . kind()) && (matches(wide(record . name), asset_search) ||
                                                 matches(record . folder . generic_wstring(), asset_search) || matches(
                                                      kind_label(record),
                                                      asset_search
                                                     )))
                {
                matching . push_back(&record);
                }
            }
        std::ranges::sort(
                          matching,
                          [](AssetRecord const * left, AssetRecord const * right)
                              {
                              if (left -> folder != right -> folder)
                                  {
                                  return left -> folder < right -> folder;
                                  }
                              return left -> name < right -> name;
                              }
                         );
        Box const   area{.x = start, .y = search_y + 31.0F, .width = b . width - start - 15.0F, .height = std::max(0.F, b . height - search_y - 38.0F)};
        auto const  columns = grid ? std::max(1U, static_cast <unsigned>(std::max(0.F, area . width) / 132.0F)) : 1U;
        float const row     = grid ? 89.F : 28.F;
        auto const  rows    = (matching . size() + columns - 1ULL) / columns;
        auto const  extent  = static_cast <float>(rows) * row;
        auto &      list    = scroll(dock, "content.native_assets", area, L"Project assets", assets_y, extent);
        list . role         = grid ? Role::Grid : Role::Tree;
        if (matching . empty())
            {
            label(
                  list,
                  "content.native_assets.empty",
                  {.x = 4.0F, .y = 3.0F, .width = area . width - 8.0F, .height = 28.0F},
                  native_assets . records() . empty() ? L"Create or import an asset." : L"No matching assets",
                  muted
                 );
            }
        auto const  range = visible_items(rows, row, assets_y, area . height);
        float const cell  = area . width / static_cast <float>(columns);
        for (std::size_t i = range . begin * columns; i < std::min(matching . size(), range . end * columns); ++i)
            {
            auto const & record         = *matching[i];
            auto const   id             = record . id;
            auto const   kind           = record . kind();
            bool const   selected_asset = id == active_asset;
            auto const   column         = i % columns;
            auto const   line           = i / columns;
            Box const    tile{
                    .x = static_cast <float>(column) * cell,
                    .y = static_cast <float>(line) * row - assets_y,
                    .width = cell - 5.0F,
                    .height = row - 5.0F
                    };
            auto &       widget = button(
                                   list,
                                   "content.asset." + assets::asset_id_string(id),
                                   tile,
                                   wide(record . name),
                                   [this, id] { inspect_asset(id); },
                                   true,
                                   selected_asset,
                                   grid ? Role::GridItem : Role::TreeItem
                                  );
            widget . value    = std::wstring(kind_label(record));
            auto original     = widget . on_input;
            widget . on_input = [this, id, kind, original = std::move(original)](Item & self, InputEvent const & event)
                {
                if (event . type == InputType::PointerDown && event . button == PointerButton::Right)
                    {
                    inspect_asset(id);
                    if (auto const * current = native_assets . find(id))
                        {
                        open_asset_actions(*current, self . bounds);
                        }
                    return InputReply::Handled;
                    }
                if (event . type == InputType::PointerDown && event . button == PointerButton::Left && event . clicks > 1U)
                    {
                    if (placeable_kind(kind))
                        {
                        send_asset({.action = AssetAction::Place, .asset = id});
                        }
                    }
                return original(self, event);
                };
            auto const preview = asset_thumbnail(id);
            auto const icon    = material_kind(kind) ?
                                  Icon::Material :
                                  kind == AssetKind::StaticMesh ?
                                      Icon::Box :
                                      kind == AssetKind::Composition ?
                                          Icon::Hierarchy :
                                          Icon::Image;
            widget . on_paint = [grid, selected_asset, icon, preview](Item const & item, DrawList & out)
                {
                auto const tile = item . bounds;
                if (grid || selected_asset || item . hovered || item . focused)
                    {
                    out . rectangle(
                                    tile,
                                    selected_asset || item . hovered ? selected : header,
                                    7.0F,
                                    selected_asset || item . focused ? accent : border
                                   );
                    }
                if (grid)
                    {
                    Box const thumb{.x = tile . x + tile . width * .5F - 24.0F, .y = tile . y + 5.0F, .width = 48.0F, .height = 44.0F};
                    draw_icon(out, thumb, icon, muted, 24.0F);
                    if (preview)
                        {
                        out . image(thumb, preview, {.x = 0.0F, .y = 0.0F, .width = 1.0F, .height = 1.0F}, {.r = 1.0F, .g = 1.0F, .b = 1.0F, .a = 1.0F}, 6.0F);
                        }
                    caption(out, {.x = tile . x + 8.0F, .y = tile . y + 47.0F, .width = tile . width - 16.0F, .height = 20.0F}, item . label);
                    caption(out, {.x = tile . x + 8.0F, .y = tile . y + 65.0F, .width = tile . width - 16.0F, .height = 16.0F}, item . value, muted);
                    }
                else
                    {
                    draw_icon(out, {.x = tile . x + 4.0F, .y = tile . y, .width = 24.0F, .height = tile . height}, icon, muted, 15.0F);
                    caption(out, {.x = tile . x + 35.0F, .y = tile . y, .width = tile . width * .65F - 40.0F, .height = tile . height}, item . label);
                    caption(out, {.x = tile . x + tile . width * .65F, .y = tile . y, .width = tile . width * .35F - 7.0F, .height = tile . height}, item . value, muted);
                    }
                };
            }
        scrollbar(dock, "content.native_assets.scroll", {.x = b . width - 11.0F, .y = area . y, .width = 9.0F, .height = area . height}, assets_y, extent);
        }

    float Workspace::State::entity_components_height(scene::SceneObject const & object)
        {
        auto const &   components = object . components;
        unsigned const count      = static_cast <unsigned>(components . static_mesh . has_value()) +
                               static_cast <unsigned>(components . light . has_value()) + static_cast <unsigned>(components . camera .
                                   has_value()) +
                               static_cast <unsigned>(components . environment . has_value()) + static_cast <unsigned>(components .
                                   collider
                                 . has_value()) +
                               static_cast <unsigned>(components . script . has_value());
        return 36.0F + 32.0F * static_cast <float>(count);
        }

    void Workspace::State::build_entity_components(Item & parent, Box area, scene::SceneObject const & selected_object)
        {
        auto &       card       = region(parent, "details.components", Role::Group, area, L"Components", header);
        auto const   entity     = selected_object . id;
        auto const & components = selected_object . components;
        label(card, "details.components.title", {.x = 7.0F, .y = 2.0F, .width = area . width - 43.0F, .height = 26.0F}, L"Components", text, true);
        style_button(
                     button(
                            card,
                            "details.components.add",
                            {.x = area . width - 32.0F, .y = 2.0F, .width = 26.0F, .height = 26.0F},
                            L"Add component",
                            [this, entity, components]
                                {
                                auto const add = [this, entity](std::string property)
                                    {
                                    send_asset({.action = AssetAction::AddComponent, .property = std::move(property), .entity = entity});
                                    };
                                auto const * anchor = tree . find("details.components.add");
                                if (!anchor)
                                    {
                                    return;
                                    }
                                open_menu(
                                          "menu.entity.add_component",
                                          anchor -> bounds,
                                          {
                                          {
                                          .id = "component.add.static-mesh",
                                          .label = components . static_mesh ? L"Replace static mesh asset" : L"Static Mesh Component",
                                          .choose = [this, entity]
                                              {
                                              open_asset_choices(
                                                                 "menu.entity.mesh_asset",
                                                                 "details.components.add",
                                                                 [](AssetRecord const & candidate)
                                                                     {
                                                                     return candidate . kind() == AssetKind::StaticMesh;
                                                                     },
                                                                 [this, entity](AssetId mesh)
                                                                     {
                                                                     send_asset(
                                                                                {
                                                                                .action    = AssetAction::AddComponent,
                                                                                .reference = mesh,
                                                                                .property  = "static-mesh",
                                                                                .entity    = entity
                                                                                }
                                                                               );
                                                                     }
                                                                );
                                              },
                                          .enabled = std::ranges::any_of(
                                                              native_assets . records(),
                                                              [](AssetRecord const & record)
                                                                  {
                                                                  return record . kind() == AssetKind::StaticMesh;
                                                                  }
                                                             )
                                          },
                                          {
                                          .id = "component.add.point-light",
                                          .label = L"Point light",
                                          .choose = [add] { add("point-light"); },
                                          .enabled = !components . light
                                          },
                                          {
                                          .id = "component.add.spot-light",
                                          .label = L"Spot light",
                                          .choose = [add] { add("spot-light"); },
                                          .enabled = !components . light
                                          },
                                          {
                                          .id = "component.add.directional-light",
                                          .label = L"Directional light",
                                          .choose = [add] { add("directional-light"); },
                                          .enabled = !components . light
                                          },
                                          {
                                          .id = "component.add.camera",
                                          .label = L"Camera",
                                          .choose = [add] { add("camera"); },
                                          .enabled = !components . camera
                                          },
                                          {
                                          .id = "component.add.environment",
                                          .label = L"Environment",
                                          .choose = [add] { add("environment"); },
                                          .enabled = !components . environment
                                          },
                                          {
                                          .id = "component.add.collider",
                                          .label = L"Collider",
                                          .choose = [add] { add("collider"); },
                                          .enabled = !components . collider
                                          },
                                          {
                                          .id = "component.add.script",
                                          .label = L"Script reference",
                                          .choose = [this, entity]
                                              {
                                              ask_asset_text(
                                                             L"Script source path",
                                                             {},
                                                             [this, entity](std::wstring value)
                                                                 {
                                                                 send_asset(
                                                                            {
                                                                            .action   = AssetAction::AddComponent,
                                                                            .property = "script",
                                                                            .value    = std::move(value),
                                                                            .entity   = entity
                                                                            }
                                                                           );
                                                                 }
                                                            );
                                              },
                                          .enabled = !components . script
                                          }
                                          }
                                         );
                                }
                           ),
                     Icon::Plus,
                     false,
                     true,
                     true
                    );
        float      y        = 32.0F;
        auto const attached = [&](
                std::string const &  component,
                std::wstring const & title,
                std::wstring information,
                Icon         icon,
                bool const   selectable = false,
                bool         active     = false
                )
            {
            auto const id    = "details.component." + component;
            auto &     entry = label(card, id, {.x = 6.0F, .y = y, .width = area . width - 63.0F, .height = 26.0F}, title, active ? accent : text);
            entry . value    = std::move(information);
            entry . on_paint = [icon, active](Item const & item, DrawList & out)
                {
                auto const b = item . bounds;
                draw_icon(out, {.x = b . x, .y = b . y, .width = 20.0F, .height = b . height}, icon, active ? accent : muted, 14.0F);
                caption(out, {.x = b . x + 25.0F, .y = b . y - 2.0F, .width = b . width - 27.0F, .height = 16.0F}, item . label, active ? accent : text, true);
                caption(out, {.x = b . x + 25.0F, .y = b . y + 15.0F, .width = b . width - 27.0F, .height = 13.0F}, item . value, muted);
                };
            if (selectable)
                {
                style_button(
                             button(
                                    card,
                                    id + ".active",
                                    {.x = area . width - 56.0F, .y = y, .width = 24.0F, .height = 24.0F},
                                    active ? L"Active " + title : L"Make active " + title,
                                    [this, entity, component]
                                        {
                                        send_asset({.action = AssetAction::MakeActive, .property = component, .entity = entity});
                                        },
                                    !active,
                                    active
                                   ),
                             Icon::Check,
                             active,
                             true,
                             true
                            );
                }
            style_button(
                         button(
                                card,
                                id + ".remove",
                                {.x = area . width - 30.0F, .y = y, .width = 24.0F, .height = 24.0F},
                                L"Remove " + title,
                                [this, entity, component]
                                    {
                                    send_asset({.action = AssetAction::RemoveComponent, .property = component, .entity = entity});
                                    }
                               ),
                         Icon::Close,
                         false,
                         true,
                         true
                        );
            y += 32.0F;
            };
        if (components . static_mesh)
            {
            attached(
                     "static-mesh",
                     L"Static Mesh Component",
                     asset_name(native_assets, components . static_mesh -> mesh, L"No mesh assigned"),
                     Icon::Box
                    );
            }
        if (components . light)
            {
            auto const & light       = *components . light;
            bool const   directional = light . kind == scene::LightKind::Directional;
            bool const   spot        = light . kind == scene::LightKind::Spot;
            attached(
                     directional ? "directional-light" : spot ? "spot-light" : "point-light",
                     directional ? L"Directional light" : spot ? L"Spot light" : L"Point light",
                     number(light . properties . intensity) + (directional ? L" lx" : L" cd"),
                     directional ? Icon::Sun : spot ? Icon::Spot : Icon::Light,
                     directional,
                     active_sun_entity == entity
                    );
            }
        if (components . camera)
            {
            attached(
                     "camera",
                     L"Camera",
                     number(components . camera -> vertical_fov_degrees) + L"\u00b0 vertical FOV",
                     Icon::Camera,
                     true,
                     active_camera_entity == entity
                    );
            }
        if (components . environment)
            {
            auto const configured = asset_name(native_assets, components . environment -> texture, L"Default environment");
            attached("environment", L"Environment", configured, Icon::Globe, true, active_environment_entity == entity);
            }
        if (components . collider)
            {
            constexpr std::array shapes{L"Box", L"Sphere", L"Mesh"};
            attached("collider", L"Collider", shapes . at(static_cast <unsigned>(components . collider -> kind)), Icon::Box);
            }
        if (components . script)
            {
            attached("script", L"Script reference", components . script -> source . generic_wstring(), Icon::Log);
            }
        }

    void Workspace::State::build_mesh_slots(Item & parent, Box area, scene::SceneObject const & selected_object)
        {
        auto const & component = *selected_object . components . static_mesh;
        auto const * record    = native_assets . find(component . mesh);
        if (!record)
            {
            return;
            }
        auto const * mesh = record -> get <assets::StaticMeshAsset>();
        if (!mesh)
            {
            return;
            }
        auto const mesh_id = component . mesh;
        auto const entity  = selected_object . id;
        auto &     slots   = region(parent, "details.mesh_component", Role::Group, area, L"Static Mesh Component", header);
        style_button(
                     button(
                            slots,
                            "details.mesh_component.open",
                            {.x = 4.0F, .y = 2.0F, .width = area . width - 8.0F, .height = 26.0F},
                            wide(record -> name),
                            [this, mesh_id] { inspect_asset(mesh_id); },
                            true,
                            false,
                            Role::Button,
                            L"Inspect mesh asset"
                           ),
                     Icon::Box,
                     false,
                     false,
                     true
                    );
        for (unsigned i = 0U; i < mesh -> slots . size(); ++i)
            {
            auto const & slot      = mesh -> slots[i];
            auto const   current   = std::ranges::find(component . materials, slot . identifier(), &scene::MaterialSlotOverride::slot);
            bool const   inherited = current == component . materials . end();
            auto const   material  = inherited ? slot . material : current -> material;
            float const  y         = 29.0F + static_cast <float>(i) * 28.0F;
            auto const   field_id  = key("details.mesh_component.material", i);
            label(slots, field_id + ".label", {.x = 6.0F, .y = y, .width = area . width * .42F - 10.0F, .height = 24.0F}, wide(slot . name));
            auto & choose = button(
                                   slots,
                                   field_id,
                                   {.x = area . width * .42f, .y = y, .width = area . width * .58f - 6.0F, .height = 24.0F},
                                   asset_name(native_assets, material, L"Default material"),
                                   [this, field_id, i, entity, material, slot_id = slot . identifier()]
                                       {
                                       auto const assign = [this, i, entity, slot_id](AssetId reference)
                                           {
                                           send_asset(
                                                      {
                                                      .action    = AssetAction::AssignMaterial,
                                                      .asset     = reference,
                                                      .reference = reference,
                                                      .property  = slot_id,
                                                      .slot      = i,
                                                      .entity    = entity
                                                      }
                                                     );
                                           };
                                       open_asset_choices(
                                                          "menu.details.mesh_material",
                                                          field_id,
                                                          [](AssetRecord const & candidate) { return material_kind(candidate . kind()); },
                                                          assign,
                                                          {
                                                          {
                                                          .id = "asset.choice.inspect_material",
                                                          .label = L"Open assigned material",
                                                          .choose = [this, material] { inspect_asset(material); },
                                                          .enabled = static_cast <bool>(material)
                                                          },
                                                          {
                                                          .id = "asset.choice.create_slot_instance",
                                                          .label = L"Create and assign Material Instance",
                                                          .choose = [this, entity, slot_id, material]
                                                              {
                                                              ask_asset_text(
                                                                             L"Create Material Instance",
                                                                             asset_name(native_assets, material, L"Material") +
                                                                             L" Instance",
                                                                             [this, entity, slot_id, material](std::wstring name)
                                                                                 {
                                                                                 send_asset(
                                                                                            {
                                                                                            .action   = AssetAction::CreateSlotInstance,
                                                                                            .asset    = material,
                                                                                            .property = slot_id,
                                                                                            .value    = std::move(name),
                                                                                            .entity   = entity
                                                                                            }
                                                                                           );
                                                                                 }
                                                                            );
                                                              },
                                                          .enabled = static_cast <bool>(material)
                                                          },
                                                          {.id = "asset.choice.mesh_default", .label = L"Use mesh default", .choose = [assign] { assign({}); }}
                                                          }
                                                         );
                                       },
                                   true,
                                   false,
                                   Role::Button,
                                   inherited ? L"Inherits slot material from the mesh" : L"Entity material override"
                                  );
            style_button(choose, Icon::None, false, false, false, true);
            }
        float y = 29.0F + static_cast <float>(mesh -> slots . size()) * 28.0F;
        for (auto const & property : scene::static_mesh_properties)
            {
            bool const current = component .* property . field;
            style_button(
                         button(
                                slots,
                                "details." + std::string(property . key),
                                {.x = 4.0F, .y = y, .width = area . width - 8.0F, .height = 26.0F},
                                wide(property . label),
                                [this, entity, key = property . key, current]
                                    {
                                    send_asset(
                                               {
                                               .action   = AssetAction::SetEntityProperty,
                                               .property = std::string(key),
                                               .value    = current ? L"false" : L"true",
                                               .entity   = entity
                                               }
                                              );
                                    },
                                true,
                                current,
                                Role::Toggle,
                                current ? L"On" : L"Off"
                               ),
                         Icon::Check,
                         current,
                         false,
                         true
                        );
            y += 28.0F;
            }
        }

    void Workspace::State::build_asset_inspector(Item & root, Box b)
        {
        auto const * record = native_assets . find(active_asset);
        if (!record)
            {
            return;
            }
        auto const id   = record -> id;
        auto &     dock = region(root, "dock.asset_inspector", Role::Panel, b, L"Asset inspector");
        label(dock, "asset_inspector.title", {.x = 11.0F, .y = 4.0F, .width = b . width - 141.0F, .height = 28.0F}, L"Asset", text, true);
        style_button(
                     button(
                            dock,
                            "asset_inspector.entity",
                            {.x = b . width - 122.0F, .y = 5.0F, .width = 80.0F, .height = 25.0F},
                            L"Entity",
                            [this]
                                {
                                page = Panel::Inspector;
                                request();
                                }
                           ),
                     Icon::List,
                     false,
                     false,
                     true
                    );
        style_button(
                     button(
                            dock,
                            "asset_inspector.actions",
                            {.x = b . width - 38.0F, .y = 5.0F, .width = 27.0F, .height = 25.0F},
                            L"Asset actions",
                            [this, id]
                                {
                                auto const * current = native_assets . find(id);
                                auto const * anchor  = tree . find("asset_inspector.actions");
                                if (current && anchor)
                                    {
                                    open_asset_actions(*current, anchor -> bounds);
                                    }
                                }
                           ),
                     Icon::More,
                     false,
                     true,
                     true
                    );

        auto const            kind     = record -> kind();
        bool const            material = material_kind(kind);
        assets::MaterialAsset authored;
        try
            {
            static_cast <void>(record -> payload_data());
            if (material)
                {
                authored = native_assets . resolve_authored_material(id);
                }
            }
        catch (std::exception const & error)
            {
            auto const detail = wide(error . what());
            label(dock, "asset_inspector.unavailable", {.x = 11.0F, .y = 42.0F, .width = b . width - 22.0F, .height = 24.0F}, L"Asset payload unavailable", warning, true);
            label(dock, "asset_inspector.load_error", {.x = 11.0F, .y = 72.0F, .width = b . width - 22.0F, .height = 24.0F}, detail, muted);
            tooltips["asset_inspector.load_error"] = detail;
            return;
            }
        auto const *    mesh              = record -> get <assets::StaticMeshAsset>();
        auto const *    instance          = record -> get <assets::MaterialInstanceAsset>();
        auto const *    image             = record -> get <assets::Texture2DAsset>();
        auto const *    environment_asset = record -> get <assets::EnvironmentTextureAsset>();
        auto const *    composition       = record -> get <assets::CompositionAsset>();
        auto const      record_name       = wide(record -> name);
        auto const      preview           = asset_thumbnail(id);
        auto const      kind_text         = std::wstring(kind_label(*record));
        Box const       area{.x = 9.0F, .y = 37.0F, .width = b . width - 22.0F, .height = std::max(0.f, b . height - 44.0F)};
        constexpr float row         = 28.0F;
        auto const      section_for = [](unsigned const index)
            {
            if (index >= static_cast <unsigned>(scene::MaterialProperty::BaseColorTexture))
                {
                return 2U;
                }
            if (index <= static_cast <unsigned>(scene::MaterialProperty::DoubleSided) ||
                index == static_cast <unsigned>(scene::MaterialProperty::Unlit))
                {
                return 0U;
                }
            return 1U;
            };
        auto const dependencies = record -> dependencies();
        bool const can_act      = placeable_kind(kind) || environment_asset;
        float      extent       = 71.0F + row * (2.f + (!record -> source . empty() ? 1.f : 0.f) + (can_act ? 1.f : 0.f));
        if (show_asset_references)
            {
            extent += row * static_cast <float>(
                project_references ? std::max <std::size_t>(1, project_references -> size()) : 1ULL);
            }
        if (mesh)
            {
            extent += row * (4.f + (mesh -> collision == assets::SharedCollision::Bounds ? 1.f : 0.f) +
                             static_cast <float>(mesh -> slots . size()));
            }
        if (material)
            {
            extent += row * (4.f + (instance ? 1.f : 0.f));
            for (unsigned i = 0U; i < scene::material_property_count; ++i)
                {
                auto const group = section_for(i);
                if (asset_material_sections[group])
                    {
                    extent += group == 2U ? 39.0F : row;
                    }
                }
            }
        if (image)
            {
            extent += row * 5;
            }
        if (environment_asset || composition)
            {
            extent += row;
            }
        if (!dependencies . empty())
            {
            extent += row * static_cast <float>(dependencies . size() + 1ULL);
            }

        auto &      list   = scroll(dock, "asset_inspector.properties", area, L"Asset properties", asset_details_y, extent);
        float       y      = -asset_details_y;
        float const w      = area . width - 7;
        auto &      card   = region(list, "asset_inspector.identity", Role::Group, {.x = 0.0F, .y = y, .width = w, .height = 64.0F}, record_name, header);
        auto const  swatch = material ? std::optional(display_color(authored . surface . base_color)) : std::nullopt;
        auto        visual = node("asset_inspector.preview", Role::Image, {.x = 6.0F, .y = 6.0F, .width = 51.0F, .height = 51.0F}, kind_text + L" preview");
        visual . on_paint  = [swatch, preview, kind](Item const & item, DrawList & out)
            {
            auto const b     = item . bounds;
            auto const glyph = swatch ?
                                   Icon::Material :
                                   kind == AssetKind::StaticMesh ?
                                       Icon::Box :
                                       kind == AssetKind::Composition ?
                                           Icon::Hierarchy :
                                           Icon::Image;
            surface(out, b, panel, true);
            draw_icon(out, b, glyph, swatch . value_or(muted), 25.0F);
            if (preview)
                {
                out . image(b, preview, {.x = 0.0F, .y = 0.0F, .width = 1.0F, .height = 1.0F}, {.r = 1.0F, .g = 1.0F, .b = 1.0F, .a = 1.0F}, 8.0F);
                }
            };
        card . add(std::move(visual));
        label(card, "asset_inspector.name", {.x = 65.0F, .y = 7.0F, .width = w - 73.0F, .height = 26.0F}, record_name, text, true);
        label(card, "asset_inspector.kind", {.x = 65.0F, .y = 35.0F, .width = w - 73.0F, .height = 21.0F}, kind_text, muted);
        y                  += 71.0F;
        auto const readout = [&](std::string key, std::wstring title, std::wstring value)
            {
            label(list, key + ".title", {.x = 5.0F, .y = y, .width = w * .43f - 8.0F, .height = 25.0F}, std::move(title));
            auto const & entry   = label(list, std::move(key), {.x = w * .43f, .y = y, .width = w * .57f - 4.0F, .height = 25.0F}, std::move(value), muted);
            tooltips[entry . id] = entry . label;
            y                    += row;
            };
        readout("asset_inspector.folder", L"Folder", record -> folder . empty() ? L"Project root" : record -> folder . generic_wstring());
        if (!record -> source . empty())
            {
            readout("asset_inspector.source", L"Import source", record -> source . filename() . wstring());
            tooltips["asset_inspector.source"] = record -> source . wstring();
            }
        if (can_act)
            {
            auto const action = environment_asset ? AssetAction::SetEnvironment : AssetAction::Place;
            style_button(
                         button(
                                list,
                                "asset_inspector.primary",
                                {.x = 0.0F, .y = y, .width = w, .height = 25.0F},
                                environment_asset ?
                                    L"Use as level environment" :
                                    composition ?
                                        L"Place editable copy" :
                                        L"Place in level",
                                [this, action, id] { send_asset({.action = action, .asset = id}); }
                               ),
                         Icon::Plus
                        );
            y += row;
            }
        style_button(
                     button(
                            list,
                            "asset_inspector.references",
                            {.x = 0.0F, .y = y, .width = w, .height = 25.0F},
                            show_asset_references ? L"Hide references" : L"Find references",
                            [this, id]
                                {
                                show_asset_references = !show_asset_references;
                                if (show_asset_references)
                                    {
                                    send_asset({.action = AssetAction::FindReferences, .asset = id});
                                    }
                                request();
                                }
                           ),
                     Icon::Link,
                     show_asset_references,
                     false,
                     true
                    );
        y += row;
        if (show_asset_references)
            {
            if (!project_references || project_references -> empty())
                {
                label(
                      list,
                      "asset_inspector.references.none",
                      {.x = 5.0F, .y = y, .width = w - 10.0F, .height = 25.0F},
                      project_references ? L"No references in this project" : L"References unavailable",
                      muted
                     );
                y += row;
                }
            if (project_references)
                {
                for (auto const & ref : *project_references)
                    {
                    auto const name = wide(ref . name);
                    Box const  entry{.x = 0.0F, .y = y, .width = w, .height = 25.0F};
                    if (ref . kind == scene::ProjectReferenceKind::Asset)
                        {
                        style_button(
                                     button(
                                            list,
                                            "asset_inspector.ref." + assets::asset_id_string(ref . owner),
                                            entry,
                                            name,
                                            [this, owner = ref . owner] { inspect_asset(owner); }
                                           ),
                                     Icon::Box,
                                     false,
                                     false,
                                     true
                                    );
                        }
                    else if (ref . entity)
                        {
                        style_button(
                                     button(
                                            list,
                                            key("asset_inspector.entity_ref", ref . entity),
                                            entry,
                                            name,
                                            [this, entity = ref . entity]
                                                {
                                                page = Panel::Inspector;
                                                send({.action = Action::SelectObject, .entity = entity}, true);
                                                request();
                                                }
                                           ),
                                     Icon::Hierarchy,
                                     false,
                                     false,
                                     true
                                    );
                        }
                    else
                        {
                        style_button(
                                     button(
                                            list,
                                            "asset_inspector.level_ref." + assets::asset_id_string(ref . owner),
                                            entry,
                                            name + L" (Level)",
                                            [this, owner = ref . owner] { send_asset({.action = AssetAction::OpenLevel, .asset = owner}); }
                                           ),
                                     Icon::Log,
                                     false,
                                     false,
                                     true
                                    );
                        }
                    y += row;
                    }
                }
            }

        if (mesh)
            {
            std::size_t triangles = 0;
            for (auto const & primitive : mesh -> primitives)
                {
                if (primitive . mesh)
                    {
                    triangles += primitive . mesh -> indices . size() / 3ULL;
                    }
                }
            readout("asset_inspector.triangles", L"Triangles", std::to_wstring(triangles));
            static constexpr std::array collision_modes{L"None", L"Mesh bounds", L"Mesh triangles"};
            label(list, "asset_inspector.collision.label", {.x = 4.0F, .y = y, .width = w * .40f - 8.0F, .height = 25.0F}, L"Shared collision");
            style_button(
                         button(
                                list,
                                "asset_inspector.collision",
                                {.x = w * .40F, .y = y, .width = w * .60F, .height = 25.0F},
                                collision_modes . at(static_cast <unsigned>(mesh -> collision)),
                                [this, id]
                                    {
                                    auto const * anchor = tree . find("asset_inspector.collision");
                                    if (!anchor)
                                        {
                                        return;
                                        }
                                    std::vector <MenuItem> choices;
                                    for (unsigned mode = 0U; mode < collision_modes . size(); ++mode)
                                        {
                                        choices . push_back(
                                                            {
                                                            .id = key("asset.mesh.collision", mode),
                                                            .label = collision_modes[mode],
                                                            .choose = [this, id, mode]
                                                                {
                                                                send_asset(
                                                                           {
                                                                           .action = AssetAction::SetMeshCollision,
                                                                           .asset  = id,
                                                                           .slot   = mode
                                                                           }
                                                                          );
                                                                }
                                                            }
                                                           );
                                        }
                                    open_menu("menu.asset.mesh_collision", anchor -> bounds, std::move(choices));
                                    }
                               ),
                         Icon::None,
                         false,
                         false,
                         false,
                         true
                        );
            y += row;
            button(
                   list,
                   "asset_inspector.weld_vertices",
                   {.x = 0.0F, .y = y, .width = w, .height = 25.0F},
                   L"Weld identical vertices on reimport",
                   [this, id, weld = mesh -> weld_vertices]
                       {
                       send_asset(
                                  {
                                  .action   = AssetAction::SetMeshBuildSetting,
                                  .asset    = id,
                                  .property = "geometry.weld_vertices",
                                  .value    = weld ? L"false" : L"true"
                                  }
                                 );
                       },
                   !record -> source . empty(),
                   false,
                   Role::Toggle,
                   mesh -> weld_vertices ? L"On" : L"Off"
                  );
            y += row;
            if (mesh -> collision == assets::SharedCollision::Bounds)
                {
                label(list, "asset_inspector.collision_padding.label", {.x = 3.0F, .y = y, .width = w * .5f - 6.0F, .height = 25.0F}, L"Bounds padding");
                edit_field(
                           list,
                           "asset_inspector.collision_padding",
                           {.x = w * .5f, .y = y, .width = w * .5f, .height = 25.0F},
                           L"Bounds padding",
                           scene::format_distance_meters(mesh -> collision_padding_m, meters),
                           [this, id](std::wstring value)
                               {
                               send_asset(
                                          {
                                          .action   = AssetAction::SetMeshBuildSetting,
                                          .asset    = id,
                                          .property = "collision.bounds_padding_m",
                                          .value    = std::move(value)
                                          }
                                         );
                               }
                          );
                y += row;
                }
            label(list, "asset_inspector.slots", {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 25.0F}, L"Default materials", text, true);
            y += row;
            for (unsigned i = 0U; i < mesh -> slots . size(); ++i)
                {
                auto const & slot      = mesh -> slots[i];
                auto const   widget_id = key("asset_inspector.slot", i);
                label(list, widget_id + ".label", {.x = 3.0F, .y = y, .width = w * .40f - 7.0F, .height = 25.0F}, wide(slot . name));
                style_button(
                             button(
                                    list,
                                    widget_id,
                                    {.x = w * .40F, .y = y, .width = w * .60F, .height = 25.0F},
                                    asset_name(native_assets, slot . material, L"None"),
                                    [this, id, i, widget_id]
                                        {
                                        auto const choose = [this, id, i](AssetId reference)
                                            {
                                            send_asset(
                                                       {
                                                       .action    = AssetAction::SetMeshSlotMaterial,
                                                       .asset     = id,
                                                       .reference = reference,
                                                       .slot      = i
                                                       }
                                                      );
                                            };
                                        open_asset_choices(
                                                           "menu.asset.mesh_slot",
                                                           widget_id,
                                                           [](AssetRecord const & candidate) { return material_kind(candidate . kind()); },
                                                           choose,
                                                           {{.id = "asset.choice.clear", .label = L"None", .choose = [choose] { choose({}); }}}
                                                          );
                                        }
                                   ),
                             Icon::None,
                             false,
                             false,
                             false,
                             true
                            );
                y += row;
                }
            }
        if (material)
            {
            readout("asset_inspector.shading", L"Shading model", authored . surface . unlit ? L"Unlit" : L"Standard PBR");
            if (instance)
                {
                style_button(
                             button(
                                    list,
                                    "asset_inspector.parent",
                                    {.x = 0.0F, .y = y, .width = w, .height = 25.0F},
                                    L"Parent  " + asset_name(native_assets, instance -> parent, L"None"),
                                    [this, id]
                                        {
                                        open_asset_choices(
                                                           "menu.asset.parent",
                                                           "asset_inspector.parent",
                                                           [id](AssetRecord const & candidate)
                                                               {
                                                               return candidate . id != id && material_kind(candidate . kind());
                                                               },
                                                           [this, id](AssetId reference)
                                                               {
                                                               send_asset(
                                                                          {
                                                                          .action    = AssetAction::SetMaterialParent,
                                                                          .asset     = id,
                                                                          .reference = reference
                                                                          }
                                                                         );
                                                               }
                                                          );
                                        }
                                   ),
                             Icon::Link,
                             false,
                             false,
                             false,
                             true
                            );
                y += row;
                }
            constexpr std::array section_names{L"Surface", L"Optics", L"Textures"};
            for (unsigned group = 0U; group < section_names . size(); ++group)
                {
                bool const open    = asset_material_sections[group];
                auto &     section = button(
                                        list,
                                        key("asset_inspector.section", group),
                                        {.x = 0.0F, .y = y, .width = w, .height = 25.0F},
                                        section_names[group],
                                        [this, group]
                                            {
                                            asset_material_sections[group] = !asset_material_sections[group];
                                            request();
                                            },
                                        true,
                                        false,
                                        Role::Toggle,
                                        open ? L"Expanded" : L"Collapsed"
                                       );
                style_button(section, open ? Icon::ChevronDown : Icon::ChevronRight);
                y += row;
                if (!open)
                    {
                    continue;
                    }
                for (unsigned i = 0U; i < scene::material_property_count; ++i)
                    {
                    if (section_for(i) != group)
                        {
                        continue;
                        }
                    auto const   property_id = static_cast <scene::MaterialProperty>(i);
                    auto const & metadata    = scene::material_properties[i];
                    auto const   property    = std::string(metadata . name);
                    auto const   widget_id   = "asset_inspector.material." + property;
                    bool const   inherited   = instance && !instance -> overridden . test(i);
                    auto const   value_color = inherited ? muted : instance ? accent : text;
                    auto const   title       = std::wstring(metadata . label) +
                                       (metadata . unit == scene::MaterialPropertyUnit::Luminance ? L" (cd/m\u00b2)" : L"");
                    if (group == 2)
                        {
                        constexpr auto first   = static_cast <unsigned>(scene::MaterialProperty::BaseColorTexture);
                        auto const     binding = authored . textures . at(i - first);
                        label(list, widget_id + ".title", {.x = 4.0F, .y = y, .width = w - 4.0F, .height = 15.0F}, title, value_color);
                        style_button(
                                     button(
                                            list,
                                            widget_id,
                                            {.x = 0.0F, .y = y + 16.0F, .width = w, .height = 22.0F},
                                            asset_name(native_assets, binding . texture, L"None"),
                                            [this, widget_id, id, property, binding, inherited]
                                                {
                                                auto const apply = [this, id, property](assets::AssetTextureBinding value)
                                                    {
                                                    send_asset(
                                                               {
                                                               .action          = AssetAction::SetMaterialTexture,
                                                               .asset           = id,
                                                               .reference       = value . texture,
                                                               .property        = property,
                                                               .value           = std::wstring{},
                                                               .texture_binding = value
                                                               }
                                                              );
                                                    };
                                                std::vector <MenuItem> options{
                                                        {.id = "asset.binding.clear", .label = L"Clear texture", .choose = [apply] { apply({}); }},
                                                        {
                                                        .id = "asset.binding.reset",
                                                        .label = L"Reset texture binding",
                                                        .choose = [this, id, property]
                                                            {
                                                            send_asset(
                                                                       {
                                                                       .action   = AssetAction::SetMaterialTexture,
                                                                       .asset    = id,
                                                                       .property = property
                                                                       }
                                                                      );
                                                            },
                                                        .enabled = !inherited
                                                        },
                                                        };
                                                if (binding . texture)
                                                    {
                                                    for (unsigned channel = 0U; channel < 2U; ++channel)
                                                        {
                                                        auto mapped       = binding;
                                                        mapped . texcoord = channel;
                                                        options . push_back(
                                                                            {
                                                                            .id = key("asset.binding.uv", channel),
                                                                            .label = L"Use UV " + std::to_wstring(channel),
                                                                            .choose = [apply, mapped] { apply(mapped); },
                                                                            .enabled = binding . texcoord != channel
                                                                            }
                                                                           );
                                                        }
                                                    constexpr std::array address_modes{L"Repeat", L"Clamp", L"Mirror"};
                                                    for (unsigned mode = 0U; mode < address_modes . size(); ++mode)
                                                        {
                                                        auto const address = static_cast <assets::TextureAddress>(mode);
                                                        auto       u       = binding;
                                                        auto       v       = binding;
                                                        u . address_u      = address;
                                                        v . address_v      = address;
                                                        options . push_back(
                                                                            {
                                                                            .id = key("asset.binding.u", mode),
                                                                            .label = std::wstring(L"U wrap: ") + address_modes[mode],
                                                                            .choose = [apply, u] { apply(u); },
                                                                            .enabled = address != binding . address_u
                                                                            }
                                                                           );
                                                        options . push_back(
                                                                            {
                                                                            .id = key("asset.binding.v", mode),
                                                                            .label = std::wstring(L"V wrap: ") + address_modes[mode],
                                                                            .choose = [apply, v] { apply(v); },
                                                                            .enabled = address != binding . address_v
                                                                            }
                                                                           );
                                                        }
                                                    }
                                                open_asset_choices(
                                                                   "menu.asset.texture_binding",
                                                                   widget_id,
                                                                   [](AssetRecord const & candidate)
                                                                       {
                                                                       return candidate . kind() == AssetKind::Texture2D;
                                                                       },
                                                                   [apply, binding](AssetId reference)
                                                                       {
                                                                       auto value      = binding;
                                                                       value . texture = reference;
                                                                       apply(value);
                                                                       },
                                                                   std::move(options)
                                                                  );
                                                },
                                            true,
                                            false,
                                            Role::Button,
                                            (inherited ? L"Inherited" : L"Authored") + std::wstring(L" | UV ") +
                                            std::to_wstring(binding . texcoord)
                                           ),
                                     Icon::Image,
                                     false,
                                     false,
                                     false,
                                     true
                                    );
                        y += 39.0F;
                        continue;
                        }
                    auto const change = [this, id, property](std::optional <std::wstring> value)
                        {
                        send_asset(
                                   {
                                   .action   = AssetAction::SetMaterialParameter,
                                   .asset    = id,
                                   .property = property,
                                   .value    = std::move(value)
                                   }
                                  );
                        };
                    auto const  value       = scene::material_property_value(authored . surface, property_id);
                    float const reset_width = instance && !inherited ? 27.F : 0.f;
                            float const label_width = w * .49F - 6.0F;
                    Box const   row_field{.x = w * .49F, .y = y, .width = w * .51F - reset_width, .height = 25.0F};
                    if (auto const * enabled = std::get_if <bool>(&value))
                        {
                        button(
                               list,
                               widget_id,
                               {.x = 0.0F, .y = y, .width = w - reset_width, .height = 25.0F},
                               title,
                               [change, enabled_value = *enabled]
                                   {
                                   change(enabled_value ? std::optional <std::wstring>{L"false"} : std::optional <std::wstring>{L"true"});
                                   },
                               true,
                               false,
                               Role::Toggle,
                               *enabled ? L"On" : L"Off"
                              );
                        }
                    else if (auto const * color = std::get_if <DirectX::XMFLOAT3>(&value))
                        {
                        label(list, widget_id + ".title", {.x = 4.0F, .y = y, .width = label_width, .height = 25.0F}, title, value_color);
                        auto const rgb_text = std::format(L"{:.6g}, {:.6g}, {:.6g}", color -> x, color -> y, color -> z);
                        auto &     pick     = button(
                                             list,
                                             widget_id,
                                             row_field,
                                             title,
                                             [this, change, rgb_text, title]
                                                 {
                                                 ask_asset_text(
                                                                title + L" (linear RGB)",
                                                                rgb_text,
                                                                [change](std::wstring result) { change(std::move(result)); }
                                                               );
                                                 },
                                             true,
                                             false,
                                             Role::Button,
                                             inherited ? L"Inherited: " + rgb_text : rgb_text
                                            );
                        pick . on_paint = [fill = display_color(*color), rgb_text](Item const & item, DrawList & out)
                            {
                            auto const b = item . bounds;
                            surface(out, b, item . hovered ? selected : State::field, item . focused);
                            out . rectangle({.x = b . x + 4.0F, .y = b . y + 4.0F, .width = 20.0F, .height = b . height - 8.0F}, fill, 4.0F, border);
                            caption(out, {.x = b . x + 29.0F, .y = b . y, .width = b . width - 34.0F, .height = b . height}, rgb_text);
                            };
                        }
                    else if (auto const * numeric = std::get_if <float>(&value))
                        {
                        label(list, widget_id + ".title", {.x = 4.0F, .y = y, .width = label_width, .height = 25.0F}, title, value_color);
                        auto const value_text = metadata . unit == scene::MaterialPropertyUnit::Meters ?
                                                    scene::format_distance_meters(*numeric, meters) :
                                                    number(*numeric);
                        edit_field(
                                   list,
                                   widget_id,
                                   row_field,
                                   title,
                                   value_text,
                                   [change](std::wstring result) { change(std::move(result)); }
                                  );
                        if (inherited)
                            {
                            tooltips[widget_id] = L"Inherited from the parent material";
                            }
                        }
                    if (reset_width > 0)
                        {
                        style_button(
                                     button(
                                            list,
                                            widget_id + ".reset",
                                            {.x = w - 25.0F, .y = y, .width = 25.0F, .height = 25.0F},
                                            L"Reset " + title,
                                            [change] { change(std::nullopt); }
                                           ),
                                     Icon::Reset,
                                     false,
                                     true,
                                     true
                                    );
                        }
                    y += row;
                    }
                }
            }
        if (image)
            {
            if (image_metadata_source . lock() != image -> image || image_dimensions . empty())
                {
                image_metadata_source = image -> image;
                image_dimensions      = L"Unavailable";
                image_width           = image_height = 0;
                if (image -> extent . width)
                    {
                    image_width      = image -> extent . width;
                    image_height     = image -> extent . height;
                    image_dimensions = std::format(L"{} \u00d7 {}", image_width, image_height);
                    }
                else if (image -> image)
                    {
                    try
                        {
                        auto const dimensions = platform::texture_image_dimensions(image -> image -> encoded);
                        image_width           = dimensions . width;
                        image_height          = dimensions . height;
                        image_dimensions      = std::format(L"{} \u00d7 {}", dimensions . width, dimensions . height);
                        }
                    catch (std::exception const &)
                        {
                        // Keep other import settings inspectable even if the preview cannot be decoded.
                        }
                    }
                }
            readout("asset_inspector.image_dimensions", L"Resolution", image_dimensions);
            readout(
                    "asset_inspector.texture_size",
                    L"Encoded size",
                    image -> image ? std::to_wstring(image -> image -> encoded . size()) + L" bytes" : L"No image"
                   );
            auto const texture_setting = [&](
                    std::string const & key,
                    std::wstring label_text,
                    auto         names,
                    auto         values,
                    unsigned     setting,
                    AssetAction  action
                    )
                {
                label(list, key + ".label", {.x = 4.0F, .y = y, .width = w * .40f - 8.0F, .height = 25.0F}, std::move(label_text));
                style_button(
                             button(
                                    list,
                                    key,
                                    {w * .40F, y, w * .60F, 25.0F},
                                    names . at(setting),
                                    [this, key, names, values, action, id]
                                        {
                                        std::vector <MenuItem> items;
                                        for (unsigned i = 0U; i < names . size(); ++i)
                                            {
                                            items . push_back(
                                                              {
                                                              State::key("asset.texture.option", i),
                                                              names[i],
                                                              [this, id, action, value = values[i]]
                                                                  {
                                                                  send_asset({.action = action, .asset = id, .value = std::wstring(value)});
                                                                  }
                                                              }
                                                             );
                                            }
                                        if (auto const * anchor = tree . find(key))
                                            {
                                            open_menu("menu.asset.texture_setting", anchor -> bounds, std::move(items));
                                            }
                                        }
                                   ),
                             Icon::None,
                             false,
                             false,
                             false,
                             true
                            );
                y += row;
                };
            texture_setting(
                            "asset_inspector.color_space",
                            L"Color space",
                            std::array{L"Automatic", L"sRGB", L"Linear"},
                            std::array{L"automatic", L"srgb", L"linear"},
                            static_cast <unsigned>(image -> color_space),
                            AssetAction::SetTextureColorSpace
                           );
            constexpr std::array compressions{L"None (RGBA8)", L"BC1", L"BC3", L"BC5", L"BC7"};
            auto const           supports_blocks = image_width > 0U && image_height > 0U && image_width % 4U == 0U && image_height % 4U == 0U;
            label(list, "asset_inspector.compression.label", {.x = 4.0F, .y = y, .width = w * .40f - 8.0F, .height = 25.0F}, L"Compression");
            style_button(
                         button(
                                list,
                                "asset_inspector.compression",
                                {.x = w * .40F, .y = y, .width = w * .60F, .height = 25.0F},
                                compressions . at(static_cast <unsigned>(image -> compression)),
                                [this, id, supports_blocks, color_space = image -> color_space]
                                    {
                                    auto const set_compression = [this, id](std::wstring value)
                                        {
                                        send_asset({.action = AssetAction::SetTextureCompression, .asset = id, .value = std::move(value)});
                                        };
                                    auto const * anchor = tree . find("asset_inspector.compression");
                                    if (!anchor)
                                        {
                                        return;
                                        }
                                    bool const linear = color_space == assets::TextureColorSpace::Linear;
                                    open_menu(
                                              "menu.asset.texture_compression",
                                              anchor -> bounds,
                                              {
                                              {
                                              .id = "asset.compression.none",
                                              .label = L"None (RGBA8)",
                                              .choose = [set_compression] { set_compression(L"none"); }
                                              },
                                              {
                                              .id = "asset.compression.bc1",
                                              .label = L"BC1",
                                              .choose = [set_compression] { set_compression(L"bc1"); },
                                              .enabled = supports_blocks,
                                              .keywords = {},
                                              .tooltip = L"Requires dimensions that are multiples of four"
                                              },
                                              {
                                              .id = "asset.compression.bc3",
                                              .label = L"BC3",
                                              .choose = [set_compression] { set_compression(L"bc3"); },
                                              .enabled = supports_blocks,
                                              .keywords = {},
                                              .tooltip = L"Requires dimensions that are multiples of four"
                                              },
                                              {
                                              .id = "asset.compression.bc5",
                                              .label = L"BC5 (linear normal maps)",
                                              .choose = [set_compression] { set_compression(L"bc5"); },
                                              .enabled = supports_blocks && linear,
                                              .keywords = {},
                                              .tooltip = L"Requires linear color space and dimensions that are multiples of four"
                                              },
                                              {
                                              .id = "asset.compression.bc7",
                                              .label = L"BC7",
                                              .choose = [set_compression] { set_compression(L"bc7"); },
                                              .enabled = supports_blocks,
                                              .keywords = {},
                                              .tooltip = L"Requires dimensions that are multiples of four"
                                              },
                                              }
                                             );
                                    }
                               ),
                         Icon::None,
                         false,
                         false,
                         false,
                         true
                        );
            y += row;
            button(
                   list,
                   "asset_inspector.mipmaps",
                   {.x = 0.0F, .y = y, .width = w, .height = 25.0F},
                   L"Generate mipmaps",
                   [this, id, next = !image -> generate_mips]
                       {
                       send_asset(
                                  {.action = AssetAction::SetTextureMipmaps, .asset = id, .value = std::wstring(next ? L"true" : L"false")}
                                 );
                       },
                   true,
                   false,
                   Role::Toggle,
                   image -> generate_mips ? L"On" : L"Off"
                  );
            y += row;
            }
        if (environment_asset)
            {
            readout("asset_inspector.environment_bytes", L"HDR data", std::to_wstring(environment_asset -> encoded . size()) + L" bytes");
            }
        if (composition)
            {
            readout("asset_inspector.prefab_refs", L"Asset references", std::to_wstring(composition -> references . size()));
            }
        if (!dependencies . empty())
            {
            label(list, "asset_inspector.dependencies", {.x = 4.0F, .y = y, .width = w - 8.0F, .height = 25.0F}, L"Dependencies", text, true);
            y += row;
            for (auto const dependency : dependencies)
                {
                style_button(
                             button(
                                    list,
                                    "asset_inspector.dep." + assets::asset_id_string(dependency),
                                    {.x = 0.0F, .y = y, .width = w, .height = 25.0F},
                                    asset_name(native_assets, dependency, L"Missing asset"),
                                    [this, dependency] { inspect_asset(dependency); }
                                   ),
                             Icon::Link,
                             false,
                             false,
                             true
                            );
                y += row;
                }
            }
        scrollbar(dock, "asset_inspector.scroll", {.x = b . width - 11.0F, .y = area . y, .width = 9.0F, .height = area . height}, asset_details_y, extent);
        }
    } // namespace tajs::editor
