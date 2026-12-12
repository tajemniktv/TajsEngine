#pragma once

#include "engine/scene/render_world.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace tajs::renderer {
// Sorted by (instance, source_triangle), independently of the BLAS ordering.
// One table serves both light selection and the reverse PDF at a BSDF hit.
struct MeshLight {
    DirectX::XMFLOAT3 origin;
    std::uint32_t     instance;
    DirectX::XMFLOAT3 edge_ab;
    std::uint32_t     source_triangle;
    DirectX::XMFLOAT3 edge_ac;
    float             cdf;
};
static_assert(sizeof(MeshLight) == 48);
static_assert(offsetof(MeshLight, instance) == 12);
static_assert(offsetof(MeshLight, source_triangle) == 28);
static_assert(offsetof(MeshLight, cdf) == 44);

std::vector<MeshLight> build_mesh_lights(std::span<scene::EvaluatedStaticMeshSection const> sections);
} // namespace tajs::renderer
