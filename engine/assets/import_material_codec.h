#pragma once

#include "engine/assets/asset_database.h"
#include <nlohmann/json.hpp>

namespace tajs::assets {
nlohmann::json material_import_parameters(MaterialAsset const& material);
MaterialAsset read_import_parameters(nlohmann::json const& parameters);
} // namespace tajs::assets
