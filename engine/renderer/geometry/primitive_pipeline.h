#pragma once

#include "engine/assets/mesh_asset.h"

#include <d3d12.h>
#include <array>
#include <bitset>

namespace tajs::renderer {
// Indexed by MeshTopology. Point and line entries use real D3D primitive types.
using NonTriangleTopologies = std::bitset<static_cast<unsigned>(assets::MeshTopology::Triangles)>;
using PrimitivePipelines = std::array<ID3D12PipelineState*, 3>;

constexpr D3D_PRIMITIVE_TOPOLOGY primitive_topology(assets::MeshTopology topology) {
    switch (topology) {
        case assets::MeshTopology::Points:
            return D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
        case assets::MeshTopology::Lines:
            return D3D_PRIMITIVE_TOPOLOGY_LINELIST;
        case assets::MeshTopology::Triangles:
            return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
    return D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
}
} // namespace tajs::renderer
