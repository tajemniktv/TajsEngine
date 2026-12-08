#pragma once

#include "engine/scene/authoring.h"

namespace tajs::scene {
assets::AssetId create_terrain_asset(assets::AssetDatabase& database, std::string name);
assets::AssetId create_sky_asset(assets::AssetDatabase& database, std::string name);
AssetEditResult edit_terrain_asset(assets::AssetDatabase& database, AssetEdit const& edit);
AssetEditResult edit_sky_asset(assets::AssetDatabase& database, AssetEdit const& edit);
} // namespace tajs::scene
