#pragma once

#include "engine/renderer/geometry/scene.h"

#include <cstdint>
#include <span>
#include <vector>

namespace tajs::renderer
    {
    struct IndexedMesh
        {
        std::vector <Vertex>        vertices;
        std::vector <std::uint32_t> indices;
        };

    // Reuse bit-identical vertices and keep the original corner order.
    IndexedMesh index_mesh(std::span <Vertex const> source);
    } // namespace tajs::renderer
