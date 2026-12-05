#include "engine/assets/primitive_mesh.h"

#include <array>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <unordered_map>

namespace tajs::assets
    {
    namespace
        {
        using DirectX::XMFLOAT2;
        using Point                        = DirectX::XMFLOAT3;
        constexpr std::size_t column_sides = 24;

        void quad(std::vector <MeshVertex> & vertices, const std::array <Point, 4> & positions, Point normal)
            {
            constexpr std::array <XMFLOAT2, 4> uv{{{0, 1}, {1, 1}, {1, 0}, {0, 0}}};
            for (const int index : {0, 1, 2, 0, 2, 3})
                {
                vertices . push_back({positions[index], normal, uv[index]});
                }
            }

        void add_box(std::vector <MeshVertex> & vertices, Point center, Point size)
            {
            const float left   = center . x - size . x / 2;
            const float right  = center . x + size . x / 2;
            const float bottom = center . y - size . y / 2;
            const float top    = center . y + size . y / 2;
            const float near   = center . z - size . z / 2;
            const float far    = center . z + size . z / 2;
            quad(vertices, {Point{left, bottom, near}, {right, bottom, near}, {right, top, near}, {left, top, near}}, {0, 0, -1});
            quad(vertices, {Point{right, bottom, far}, {left, bottom, far}, {left, top, far}, {right, top, far}}, {0, 0, 1});
            quad(vertices, {Point{left, bottom, far}, {left, bottom, near}, {left, top, near}, {left, top, far}}, {-1, 0, 0});
            quad(vertices, {Point{right, bottom, near}, {right, bottom, far}, {right, top, far}, {right, top, near}}, {1, 0, 0});
            quad(vertices, {Point{left, top, near}, {right, top, near}, {right, top, far}, {left, top, far}}, {0, 1, 0});
            quad(vertices, {Point{left, bottom, far}, {right, bottom, far}, {right, bottom, near}, {left, bottom, near}}, {0, -1, 0});
            }

        void add_column(std::vector <MeshVertex> & vertices, Point base, float radius, float height)
            {
            for (std::size_t side = 0; side < column_sides; ++side)
                {
                const float    a = DirectX::XM_2PI * static_cast <float>(side) / column_sides;
                const float    b = DirectX::XM_2PI * static_cast <float>(side + 1) / column_sides;
                const Point    normal_a{std::cos(a), 0, std::sin(a)};
                const Point    normal_b{std::cos(b), 0, std::sin(b)};
                const Point    lower_a{base . x + normal_a . x * radius, base . y, base . z + normal_a . z * radius};
                const Point    lower_b{base . x + normal_b . x * radius, base . y, base . z + normal_b . z * radius};
                const Point    upper_a{lower_a . x, base . y + height, lower_a . z};
                const Point    upper_b{lower_b . x, base . y + height, lower_b . z};
                const float    u_a = static_cast <float>(side) / column_sides;
                const float    u_b = static_cast <float>(side + 1) / column_sides;
                const XMFLOAT2 cap_a{0.5f + 0.5f * normal_a . x, 0.5f + 0.5f * normal_a . z};
                const XMFLOAT2 cap_b{0.5f + 0.5f * normal_b . x, 0.5f + 0.5f * normal_b . z};
                vertices . insert(
                                  vertices . end(),
                                  {
                                  {lower_a, normal_a, {u_a, 1}},
                                  {lower_b, normal_b, {u_b, 1}},
                                  {upper_b, normal_b, {u_b, 0}},
                                  {lower_a, normal_a, {u_a, 1}},
                                  {upper_b, normal_b, {u_b, 0}},
                                  {upper_a, normal_a, {u_a, 0}},
                                  {base, {0, -1, 0}, {0.5f, 0.5f}},
                                  {lower_a, {0, -1, 0}, cap_a},
                                  {lower_b, {0, -1, 0}, cap_b},
                                  {{base . x, base . y + height, base . z}, {0, 1, 0}, {0.5f, 0.5f}},
                                  {upper_b, {0, 1, 0}, cap_b},
                                  {upper_a, {0, 1, 0}, cap_a}
                                  }
                                 );
                }
            }

        using VertexKey = std::array <std::uint32_t, 14>;

        VertexKey vertex_key(const MeshVertex & vertex)
            {
            const auto bits = [](float component) { return std::bit_cast <std::uint32_t>(component); };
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
            std::size_t operator()(const VertexKey & key) const
                {
                std::uint64_t hash = 0;
                for (const auto component : key)
                    {
                    hash = (std::rotl(hash, 7) ^ component) * 0x9e3779b185ebca87ULL;
                    }
                return static_cast <std::size_t>(hash ^ (hash >> 32));
                }
            };

        std::shared_ptr <const MeshAsset> build_primitive(PrimitiveKind kind, Point minimum, Point maximum)
            {
            const auto corners = primitive_vertices(kind);
            auto       mesh    = std::make_shared <MeshAsset>();
            mesh -> vertices . reserve(corners . size());
            mesh -> indices . reserve(corners . size());
            mesh -> min           = minimum;
            mesh -> max           = maximum;
            mesh -> texcoord_mask = 1;

            // Reuse bit-identical vertices without changing the corner order used by the renderer and BLAS.
            std::unordered_map <VertexKey, std::uint32_t, VertexHash> lookup;
            lookup . reserve(corners . size());
            for (const auto & corner : corners)
                {
                const auto [entry, inserted] = lookup . try_emplace(
                                                                    vertex_key(corner),
                                                                    static_cast <std::uint32_t>(mesh -> vertices . size())
                                                                   );
                if (inserted)
                    mesh -> vertices . push_back(corner);
                mesh -> indices . push_back(entry -> second);
                }
            return mesh;
            }
        } // namespace

    std::shared_ptr <const MeshAsset> weld_mesh_vertices(const MeshAsset & source)
        {
        auto mesh = std::make_shared <MeshAsset>(
                                                 MeshAsset{
                                                 .vertices               = {},
                                                 .indices                = {},
                                                 .min                    = source . min,
                                                 .max                    = source . max,
                                                 .source_mesh_name       = source . source_mesh_name,
                                                 .source_primitive_index = source . source_primitive_index,
                                                 .source_name_unique     = source . source_name_unique,
                                                 .texcoord_mask          = source . texcoord_mask,
                                                 .tangent_texcoord       = source . tangent_texcoord
                                                 }
                                                );
        std::unordered_map <VertexKey, std::uint32_t, VertexHash> lookup;
        lookup . reserve(source . vertices . size());
        mesh -> indices . reserve(source . indices . size());
        std::vector <std::uint32_t> remapped;
        remapped . reserve(source . vertices . size());
        for (const auto & vertex : source . vertices)
            {
            const auto [entry, inserted] = lookup . try_emplace(vertex_key(vertex), static_cast <std::uint32_t>(mesh -> vertices . size()));
            if (inserted)
                mesh -> vertices . push_back(vertex);
            remapped . push_back(entry -> second);
            }
        for (const auto index : source . indices)
            mesh -> indices . push_back(remapped . at(index));
        return mesh;
        }

    std::vector <MeshVertex> primitive_vertices(PrimitiveKind kind)
        {
        std::vector <MeshVertex> vertices;
        switch (kind)
            {
            case PrimitiveKind::Box:
                vertices . reserve(36);
                add_box(vertices, {}, {1, 1, 1});
                return vertices;
            case PrimitiveKind::Column:
                vertices . reserve(column_sides * 12);
                add_column(vertices, {}, 1, 1);
                return vertices;
            }
        throw std::invalid_argument("Unknown built-in primitive kind.");
        }

    std::shared_ptr <const MeshAsset> primitive_mesh(PrimitiveKind kind)
        {
        switch (kind)
            {
            case PrimitiveKind::Box:
                {
                static const auto mesh = build_primitive(kind, {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
                return mesh;
                }
            case PrimitiveKind::Column:
                {
                static const auto mesh = build_primitive(kind, {-1, 0, -1}, {1, 1, 1});
                return mesh;
                }
            }
        throw std::invalid_argument("Unknown built-in primitive kind.");
        }
    } // namespace tajs::assets
