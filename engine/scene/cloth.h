#pragma once

#include "engine/scene/document.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace tajs::scene {
struct EvaluatedStaticMeshSection;
inline constexpr unsigned    cloth_side = 9;
inline constexpr unsigned    cloth_vertices = cloth_side * cloth_side;
inline constexpr std::size_t cloth_panel_limit = 8;
inline constexpr unsigned    cloth_primitive = 0x40000000U;

// Physics and render extraction must agree on vertex order, winding and pins.
inline constexpr auto cloth_indices = [] {
    std::array<std::uint32_t, 6 * (cloth_side - 1) * (cloth_side - 1)> indices{};
    std::size_t                                                        i = 0;
    for (unsigned y = 0; y + 1 < cloth_side; ++y) {
        for (unsigned x = 0; x + 1 < cloth_side; ++x) {
            unsigned const a = y * cloth_side + x, b = a + cloth_side;
            for (auto index : {a, b, a + 1, a + 1, b, b + 1}) {
                indices[i++] = index;
            }
        }
    }
    return indices;
}();

struct ClothPose {
    EntityId          entity = 0;
    DirectX::XMFLOAT3 origin{};
    DirectX::XMFLOAT3 wind_mps2{};
    // World axes relative to a fixed origin. The first row is pinned.
    std::array<DirectX::XMFLOAT3, cloth_vertices> offsets{};
    std::weak_ptr<assets::MeshAsset const>        previous_mesh{};
};

std::vector<ClothPose> rest_cloth_panels(EntityWorld const& document, EntityTransforms const& transforms);
EvaluatedStaticMeshSection cloth_section(ClothPose const& pose);
} // namespace tajs::scene
