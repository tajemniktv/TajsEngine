#pragma once

#include <DirectXMath.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tajs::assets
    {
    struct MeshVertex
        {
        DirectX::XMFLOAT3 position{};
        DirectX::XMFLOAT3 normal{};
        DirectX::XMFLOAT2 uv{};
        DirectX::XMFLOAT4 tangent{};
        DirectX::XMFLOAT2 uv1{};
        };

    struct MeshAsset
        {
        std::vector <MeshVertex>    vertices;
        std::vector <std::uint32_t> indices;
        DirectX::XMFLOAT3           min{}, max{};
        std::string                 source_mesh_name;
        std::size_t                 source_primitive_index = 0;
        bool                        source_name_unique     = false;
        std::uint8_t                texcoord_mask          = 0;
        unsigned                    tangent_texcoord       = 0;
        };

    // Merge bit-identical vertices, preserving seams, tangent frames, and triangle order.
    std::shared_ptr <const MeshAsset> weld_mesh_vertices(const MeshAsset & source);
    } // namespace tajs::assets
