#pragma once

#include "engine/assets/asset_database.h"
#include "engine/assets/primitive_mesh.h"

namespace tajs::scene
    {
    assets::AssetId ensure_primitive_asset(assets::AssetDatabase & database, assets::PrimitiveKind kind);
    } // namespace tajs::scene
