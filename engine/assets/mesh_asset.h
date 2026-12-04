#pragma once

#include "engine/assets/surface_material.h"

namespace tajs::assets {

struct MeshVertex {
    DirectX::XMFLOAT3 position{};
    DirectX::XMFLOAT3 normal{};
    DirectX::XMFLOAT2 uv{};
    DirectX::XMFLOAT4 tangent{};
    DirectX::XMFLOAT2 uv1{};
};

struct MeshAsset {
    std::vector<MeshVertex> vertices;
    std::vector<std::uint32_t> indices;
    SurfaceMaterial material;
    DirectX::XMFLOAT3 min{}, max{};
};

} // namespace tajs::assets
