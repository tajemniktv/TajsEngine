#pragma once

#include "engine/assets/mesh_asset.h"

#include <memory>

namespace tajs::assets
    {
    enum class PrimitiveKind { Box, Column };

    std::vector <MeshVertex>          primitive_vertices(PrimitiveKind kind);
    std::shared_ptr <const MeshAsset> primitive_mesh(PrimitiveKind kind);
    } // namespace tajs::assets
