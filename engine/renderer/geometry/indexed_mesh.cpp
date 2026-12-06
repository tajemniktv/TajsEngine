#include "engine/renderer/geometry/indexed_mesh.h"

#include <array>
#include <bit>
#include <limits>
#include <stdexcept>
#include <unordered_map>

namespace tajs::renderer
    {
    namespace
        {
        using VertexKey = std::array <std::uint32_t, 14U>;

        VertexKey vertex_key(Vertex const & vertex)
            {
            auto const bits = [](float const component) { return std::bit_cast <std::uint32_t>(component); };
            return {
                    bits(vertex . position . x),
                    bits(vertex . position . y),
                    bits(vertex . position . z),
                    bits(vertex . normal . x),
                    bits(vertex . normal . y),
                    bits(vertex . normal . z),
                    bits(vertex . uv . x),
                    bits(vertex . uv . y),
                    bits(vertex . tangent . x),
                    bits(vertex . tangent . y),
                    bits(vertex . tangent . z),
                    bits(vertex . tangent . w),
                    bits(vertex . uv1 . x),
                    bits(vertex . uv1 . y)
                    };
            }

        struct VertexHash
            {
            std::size_t operator()(VertexKey const & key) const
                {
                std::uint64_t hash = 0U;
                for (auto const component : key)
                    {
                    hash = (std::rotl(hash, 7) ^ component) * 0x9e3779b185ebca87ULL;
                    }
                return static_cast <std::size_t>(hash ^ (hash >> 32));
                }
            };
        } // namespace

    IndexedMesh index_mesh(std::span <Vertex const> const source)
        {
        if (source . size() > std::numeric_limits <std::uint32_t>::max())
            {
            throw std::length_error("The mesh exceeds the 32-bit index count.");
            }

        IndexedMesh mesh;
        mesh . vertices . reserve(source . size());
        mesh . indices . reserve(source . size());
        std::unordered_map <VertexKey, std::uint32_t, VertexHash> lookup;
        lookup . reserve(source . size());
        for (auto const & vertex : source)
            {
            auto const [entry, inserted] = lookup . try_emplace(
                                                                vertex_key(vertex),
                                                                static_cast <std::uint32_t>(mesh . vertices . size())
                                                               );
            if (inserted)
                {
                mesh . vertices . push_back(vertex);
                }
            mesh . indices . push_back(entry -> second);
            }
        return mesh;
        }
    } // namespace tajs::renderer
