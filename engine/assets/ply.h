#pragma once

#include "engine/assets/mesh_asset.h"

#include <span>

namespace tajs::assets {
// PLY vertices remain in source coordinates. PBRT applies its shape transform and
// material after decoding. ASCII and both binary byte orders are accepted.
MeshAsset decode_ply(std::span<std::uint8_t const> bytes);
} // namespace tajs::assets
