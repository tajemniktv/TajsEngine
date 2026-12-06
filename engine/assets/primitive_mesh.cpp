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
        constexpr std::size_t column_sides = 24U;

        void quad(std::vector <MeshVertex> & vertices, std::array <Point, 4U> const & positions, Point normal)
            {
            constexpr std::array <XMFLOAT2, 4U> uv{{{0.0F, 1.0F}, {1.0F, 1.0F}, {1.0F, 0.0F}, {0.0F, 0.0F}}};
            for (auto const index : {0U, 1U, 2U, 0U, 2U, 3U})
                {
                vertices . push_back({.position = positions[index], .normal = normal, .uv = uv[index]});
                }
            }

        void add_box(std::vector <MeshVertex> & vertices, Point center, Point size)
            {
            float const left   = center . x - size . x / 2.0F;
            float const right  = center . x + size . x / 2.0F;
            float const bottom = center . y - size . y / 2.0F;
            float const top    = center . y + size . y / 2.0F;
            float const near   = center . z - size . z / 2.0F;
            float const far    = center . z + size . z / 2.0F;
            quad(vertices, {Point{left, bottom, near}, {right, bottom, near}, {right, top, near}, {left, top, near}}, {0.0F, 0.0F, -1.0F});
            quad(vertices, {Point{right, bottom, far}, {left, bottom, far}, {left, top, far}, {right, top, far}}, {0.0F, 0.0F, 1.0F});
            quad(vertices, {Point{left, bottom, far}, {left, bottom, near}, {left, top, near}, {left, top, far}}, {-1.0F, 0.0F, 0.0F});
            quad(vertices, {Point{right, bottom, near}, {right, bottom, far}, {right, top, far}, {right, top, near}}, {1.0F, 0.0F, 0.0F});
            quad(vertices, {Point{left, top, near}, {right, top, near}, {right, top, far}, {left, top, far}}, {0.0F, 1.0F, 0.0F});
            quad(vertices, {Point{left, bottom, far}, {right, bottom, far}, {right, bottom, near}, {left, bottom, near}}, {0.0F, -1.0F, 0.0F});
            }

        void add_column(std::vector <MeshVertex> & vertices, Point base, float const radius, float const height)
            {
            constexpr auto segments = static_cast <float>(column_sides);
            for (std::size_t side = 0U; side < column_sides; ++side)
                {
                float const    a = DirectX::XM_2PI * static_cast <float>(side) / segments;
                float const    b = DirectX::XM_2PI * static_cast <float>(side + 1U) / segments;
                Point const    normal_a{std::cos(a), 0.0F, std::sin(a)};
                Point const    normal_b{std::cos(b), 0.0F, std::sin(b)};
                Point const    lower_a{base . x + normal_a . x * radius, base . y, base . z + normal_a . z * radius};
                Point const    lower_b{base . x + normal_b . x * radius, base . y, base . z + normal_b . z * radius};
                Point const    upper_a{lower_a . x, base . y + height, lower_a . z};
                Point const    upper_b{lower_b . x, base . y + height, lower_b . z};
                float const    u_a = static_cast <float>(side) / segments;
                float const    u_b = static_cast <float>(side + 1U) / segments;
                XMFLOAT2 const cap_a{0.5F + 0.5F * normal_a . x, 0.5F + 0.5F * normal_a . z};
                XMFLOAT2 const cap_b{0.5F + 0.5F * normal_b . x, 0.5F + 0.5F * normal_b . z};
                static_cast <void>(vertices . insert(
                                  vertices . end(),
                                  {
                                  {.position = lower_a, .normal = normal_a, .uv = {u_a, 1.0F}},
                                  {.position = lower_b, .normal = normal_b, .uv = {u_b, 1.0F}},
                                  {.position = upper_b, .normal = normal_b, .uv = {u_b, 0.0F}},
                                  {.position = lower_a, .normal = normal_a, .uv = {u_a, 1.0F}},
                                  {.position = upper_b, .normal = normal_b, .uv = {u_b, 0.0F}},
                                  {.position = upper_a, .normal = normal_a, .uv = {u_a, 0.0F}},
                                  {.position = base, .normal = {0.0F, -1.0F, 0.0F}, .uv = {0.5F, 0.5F}},
                                  {.position = lower_a, .normal = {0.0F, -1.0F, 0.0F}, .uv = cap_a},
                                  {.position = lower_b, .normal = {0.0F, -1.0F, 0.0F}, .uv = cap_b},
                                  {.position = {base . x, base . y + height, base . z}, .normal = {0.0F, 1.0F, 0.0F}, .uv = {0.5F, 0.5F}},
                                  {.position = upper_b, .normal = {0.0F, 1.0F, 0.0F}, .uv = cap_b},
                                  {.position = upper_a, .normal = {0.0F, 1.0F, 0.0F}, .uv = cap_a}
                                  }
                                 ));
                }
            }

        using VertexKey = std::array <std::uint32_t, 14U>;

        VertexKey vertex_key(MeshVertex const & vertex)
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

        std::shared_ptr <MeshAsset const> build_primitive(PrimitiveKind kind, Point minimum, Point maximum)
            {
            auto const corners = primitive_vertices(kind);
            auto       mesh    = std::make_shared <MeshAsset>();
            mesh -> vertices . reserve(corners . size());
            mesh -> indices . reserve(corners . size());
            mesh -> min           = minimum;
            mesh -> max           = maximum;
            mesh -> texcoord_mask = 1U;

            // Reuse bit-identical vertices without changing the corner order used by the renderer and BLAS.
            std::unordered_map <VertexKey, std::uint32_t, VertexHash> lookup;
            lookup . reserve(corners . size());
            for (auto const & corner : corners)
                {
                auto const [entry, inserted] = lookup . try_emplace(
                                                                    vertex_key(corner),
                                                                    static_cast <std::uint32_t>(mesh -> vertices . size())
                                                                   );
                if (inserted)
                    {
                    mesh -> vertices . push_back(corner);
                    }
                mesh -> indices . push_back(entry -> second);
                }
            return mesh;
            }
        } // namespace

    std::shared_ptr <MeshAsset const> weld_mesh_vertices(MeshAsset const & source)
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
        for (auto const & vertex : source . vertices)
            {
            auto const [entry, inserted] = lookup . try_emplace(vertex_key(vertex), static_cast <std::uint32_t>(mesh -> vertices . size()));
            if (inserted)
                {
                mesh -> vertices . push_back(vertex);
                }
            remapped . push_back(entry -> second);
            }
        for (auto const index : source . indices)
            {
            mesh -> indices . push_back(remapped . at(index));
            }
        return mesh;
        }

    std::vector <MeshVertex> primitive_vertices(PrimitiveKind kind)
        {
        std::vector <MeshVertex> vertices;
        switch (kind)
            {
            case PrimitiveKind::Box:
                vertices . reserve(36U);
                add_box(vertices, {}, {1.0F, 1.0F, 1.0F});
                return vertices;
            case PrimitiveKind::Column:
                vertices . reserve(column_sides * 12U);
                add_column(vertices, {}, 1.0F, 1.0F);
                return vertices;
            }
        throw std::invalid_argument("Unknown built-in primitive kind.");
        }

    std::shared_ptr <MeshAsset const> primitive_mesh(PrimitiveKind kind)
        {
        switch (kind)
            {
            case PrimitiveKind::Box:
                {
                static auto const mesh = build_primitive(kind, {-0.5F, -0.5F, -0.5F}, {0.5F, 0.5F, 0.5F});
                return mesh;
                }
            case PrimitiveKind::Column:
                {
                static auto const mesh = build_primitive(kind, {-1.0F, 0.0F, -1.0F}, {1.0F, 1.0F, 1.0F});
                return mesh;
                }
            }
        throw std::invalid_argument("Unknown built-in primitive kind.");
        }
    } // namespace tajs::assets
