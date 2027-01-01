#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/assets/surface_material.h"

namespace tajs::assets {
// A step splits every triangle into four. Unsupported geometry or a budget
// miss returns null so the caller can retain ordinary bump shading.
std::shared_ptr<MeshAsset const> build_displaced_mesh(MeshAsset const& source, TextureBinding const& height, float scale_m, unsigned steps,
                                                      bool recessed, DirectX::XMFLOAT4X4 const& placement, std::size_t byte_budget);
} // namespace tajs::assets
