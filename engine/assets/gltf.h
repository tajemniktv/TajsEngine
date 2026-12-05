#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/assets/surface_material.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tajs::assets
    {
    struct GltfInstance
        {
        std::string         name;
        std::size_t         mesh;
        DirectX::XMFLOAT4X4 transform;
        };

    struct GltfNode
        {
        std::string                 name;
        std::optional <std::size_t> parent;
        std::optional <std::size_t> mesh;
        DirectX::XMFLOAT4X4         transform;
        };

    struct GltfMeshSource
        {
        std::string               name, key;
        std::vector <std::size_t> primitives;
        };

    struct GltfMaterialSource
        {
        std::string                             name, key;
        std::shared_ptr <const SurfaceMaterial> surface;
        };

    struct GltfImageSource
        {
        std::shared_ptr <const ImageAsset> image;
        std::string                        name, key;
        };

    struct GltfAsset
        {
        // Indexes follow the source mesh and primitive arrays. Unused entries are empty.
        std::vector <std::shared_ptr <const MeshAsset>> meshes;
        std::vector <GltfInstance>                      instances;
        std::vector <GltfNode>                          nodes;
        std::vector <GltfMeshSource>                    mesh_sources;
        std::vector <GltfMaterialSource>                material_sources; // Indexed by source primitive.
        std::vector <GltfImageSource>                   images;
        };

    using GltfSourceFile = std::function <void(const std::filesystem::path &, std::span <const std::uint8_t>)>;
    GltfAsset load_gltf(
            const std::filesystem::path & path,
            const GltfSourceFile &        observe                        = {},
            bool                          include_unused_external_images = false
            );
    } // namespace tajs::assets
