#pragma once

#include "engine/assets/surface_material.h"

#include <optional>
#include <span>
#include <string_view>

namespace tajs::assets {
// Paths are relative to /materials/<index>/ in the glTF object model. A vector
// component suffix, such as baseColorFactor/3, addresses one scalar component.
[[nodiscard]] std::optional<unsigned> gltf_material_property_components(std::string_view property);

// Applies one sampled value to an independent material instance. Unsupported
// paths, incorrect component counts, and nonfinite values throw; authored assets
// are never mutated by this helper. Returns whether the effective value changed.
bool apply_gltf_material_property(SurfaceMaterial& material, std::string_view property, std::span<float const> values);
} // namespace tajs::assets
