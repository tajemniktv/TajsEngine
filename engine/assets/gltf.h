#pragma once

#include "engine/assets/mesh_asset.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace tajs::assets {

struct GltfInstance {
    std::string name;
    std::size_t mesh;
    DirectX::XMFLOAT4X4 transform;
};

struct GltfAsset {
    // Indexes follow the source mesh and primitive arrays. Unused entries are empty.
    std::vector<std::shared_ptr<const MeshAsset>> meshes;
    std::vector<GltfInstance> instances;
};

GltfAsset load_gltf(const std::filesystem::path &path);

} // namespace tajs::assets
