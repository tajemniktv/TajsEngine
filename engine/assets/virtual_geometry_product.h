#pragma once

#include "engine/assets/derived_data.h"
#include "engine/assets/mesh_detail.h"

namespace tajs::assets {
// Topology and error metadata are derived. Source vertices, names and
// material ownership always come from the current evaluated asset.
VirtualGeometry virtual_geometry_product(std::shared_ptr<MeshAsset const> source, DerivedDataOptions const& options);
} // namespace tajs::assets
