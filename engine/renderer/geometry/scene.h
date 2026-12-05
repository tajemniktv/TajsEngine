#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/renderer/materials/material_layers.h"
#include "engine/scene/document.h"

#include <array>

namespace tajs::renderer {

using Vertex = assets::MeshVertex;

// Input-assembler data. Keep these fields synchronized with raster-surface.slang.
struct InstanceData {
    std::array<DirectX::XMFLOAT3, 3> axes{};
    std::array<DirectX::XMFLOAT3, 3> normal_axes{};
    DirectX::XMFLOAT3 origin{};
    // Bit 31 stores orientation. Low bits retain the source row through GPU compaction.
    std::uint32_t source_row_orientation = 0;
    DirectX::XMFLOAT4 color_opacity{};
    DirectX::XMFLOAT4 material_factors{};
    DirectX::XMFLOAT4 emission_cutoff{};
    std::array<std::uint32_t, 5> textures{};
    std::uint32_t double_sided = 0;
    GpuMaterialLayers layers;
};

struct SceneInstance {
    scene::Shape shape;
    std::shared_ptr<const assets::MeshAsset> mesh;
    DirectX::XMFLOAT4X4 transform;
    assets::SurfaceMaterial material;
    scene::Bounds bounds;
    scene::EntityId id;
    unsigned primitive = 0;
};

struct Scene {
    std::vector<SceneInstance> instances;
    DirectX::XMFLOAT3 direction_to_light{};
    DirectX::XMFLOAT3 min{};
    DirectX::XMFLOAT3 max{};
};

std::vector<Vertex> primitive_vertices(scene::Shape shape);
Scene build_scene(const scene::SceneDocument &document);
Scene build_scene(const scene::SceneDocument &document, const scene::SceneTransforms &transforms);

} // namespace tajs::renderer
