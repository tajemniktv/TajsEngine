#pragma once

#include "engine/assets/mesh_asset.h"

#include <array>
#include <memory>
#include <string_view>

namespace tajs::assets {
enum class PrimitiveKind { Box, Column, Plane, Sphere, Cylinder, Cone, Capsule };

struct PrimitiveDescriptor {
    PrimitiveKind     kind;
    std::string_view  key;
    std::string_view  label;
    DirectX::XMFLOAT3 minimum, maximum;
    bool              authored_outward_normals = false;
    bool              cylindrical_bounds = false;
};

// Meter-sized, Y-up geometry. Column retains its original radius-one, base-origin shape.
inline constexpr std::array primitive_descriptors{
    PrimitiveDescriptor{PrimitiveKind::Box, "box", "Box", {-.5F, -.5F, -.5F}, {.5F, .5F, .5F}, true},
    PrimitiveDescriptor{PrimitiveKind::Column, "column", "Column", {-1.F, 0.F, -1.F}, {1.F, 1.F, 1.F}, true, true},
    PrimitiveDescriptor{PrimitiveKind::Plane, "plane", "Plane", {-.5F, 0.F, -.5F}, {.5F, 0.F, .5F}},
    PrimitiveDescriptor{PrimitiveKind::Sphere, "sphere", "Sphere", {-.5F, -.5F, -.5F}, {.5F, .5F, .5F}},
    PrimitiveDescriptor{PrimitiveKind::Cylinder, "cylinder", "Cylinder", {-.5F, -.5F, -.5F}, {.5F, .5F, .5F}},
    PrimitiveDescriptor{PrimitiveKind::Cone, "cone", "Cone", {-.5F, -.5F, -.5F}, {.5F, .5F, .5F}},
    PrimitiveDescriptor{PrimitiveKind::Capsule, "capsule", "Capsule", {-.5F, -1.F, -.5F}, {.5F, 1.F, .5F}},
};

constexpr PrimitiveDescriptor const& primitive_descriptor(PrimitiveKind kind) {
    return primitive_descriptors.at(static_cast<std::size_t>(kind));
}

std::vector<MeshVertex> primitive_vertices(PrimitiveKind kind);
std::shared_ptr<MeshAsset const> primitive_mesh(PrimitiveKind kind);
} // namespace tajs::assets
