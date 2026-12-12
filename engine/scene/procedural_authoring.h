#pragma once

#include "engine/scene/authoring.h"

namespace tajs::scene {
assets::StaticMeshAsset create_terrain_data();
assets::AssetId create_terrain_asset(assets::AssetDatabase& database, std::string name);
assets::AssetId create_sky_asset(assets::AssetDatabase& database, std::string name);
void edit_sky_parameter(assets::ProceduralSkyParameters& parameters, std::string_view property, std::optional<std::string> const& value);
AssetEditResult edit_terrain_asset(assets::AssetDatabase& database, AssetEdit const& edit);
void export_terrain_heightmap(assets::AssetDatabase const& database, assets::AssetId asset, std::filesystem::path const& path);
void export_terrain_heightmap(assets::StaticMeshAsset const& mesh, std::filesystem::path const& path);
void export_terrain_paint_weights(assets::AssetDatabase const& database, assets::AssetId asset, std::filesystem::path const& path,
                                  unsigned layer = 0U);
void export_terrain_paint_weights(assets::StaticMeshAsset const& mesh, std::filesystem::path const& path, unsigned layer);
struct TerrainFoliageStroke {
    EntityId                                    terrain;
    assets::AssetId                             mesh;
    float                                       radius_m;
    float                                       spacing_m;
    bool                                        erase;
    std::span<assets::TerrainStrokePoint const> points;
    std::span<std::size_t const>                breaks{};
};
bool edit_terrain_foliage(SceneDocument& document, assets::AssetDatabase const& database, TerrainFoliageStroke const& stroke);
AssetEditResult edit_sky_asset(assets::AssetDatabase& database, AssetEdit const& edit);
} // namespace tajs::scene
