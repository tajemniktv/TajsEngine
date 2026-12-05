#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/renderer/materials/material_layers.h"
#include "engine/scene/evaluated_world.h"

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

using SceneInstance = scene::EvaluatedStaticMeshSection;

struct Scene {
    std::vector<SceneInstance> instances;
    DirectX::XMFLOAT3 direction_to_light{};
    DirectX::XMFLOAT3 min{};
    DirectX::XMFLOAT3 max{};
};

// Compatibility adapters for document-based callers.
Scene build_scene(const scene::SceneDocument &document);
Scene build_scene(const scene::SceneDocument &document, const scene::SceneTransforms &transforms);

} // namespace tajs::renderer
