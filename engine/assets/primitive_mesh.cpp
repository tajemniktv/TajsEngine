#include "engine/assets/primitive_mesh.h"

#include <array>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <unordered_map>

namespace tajs::assets {
namespace {
using DirectX::XMFLOAT2;
using Point = DirectX::XMFLOAT3;
constexpr std::size_t radial_segments = 32U;
constexpr std::size_t column_sides = 24U;
constexpr std::size_t hemisphere_segments = 8U;

Point circle(std::size_t side, std::size_t sides) {
    // Exact cardinal positions close seams and keep shared cap/ring edges identical.
    if (side == 0U || side == sides) {
        return {1.F, 0.F, 0.F};
    }
    if (side == sides / 4U) {
        return {0.F, 0.F, 1.F};
    }
    if (side == sides / 2U) {
        return {-1.F, 0.F, 0.F};
    }
    if (side == sides * 3U / 4U) {
        return {0.F, 0.F, -1.F};
    }
    float const angle = DirectX::XM_2PI * static_cast<float>(side) / static_cast<float>(sides);
    return {std::cos(angle), 0.F, std::sin(angle)};
}

void triangle(std::vector<MeshVertex>& vertices, MeshVertex const& a, MeshVertex const& b, MeshVertex const& c) {
    vertices.push_back(a);
    vertices.push_back(b);
    vertices.push_back(c);
}

void quad(std::vector<MeshVertex>& vertices, std::array<Point, 4U> const& positions, Point normal) {
    constexpr std::array<XMFLOAT2, 4U> uv{{{0.F, 1.F}, {1.F, 1.F}, {1.F, 0.F}, {0.F, 0.F}}};
    auto const  edge = Point{positions[1].x - positions[0].x, positions[1].y - positions[0].y, positions[1].z - positions[0].z};
    float const length = std::sqrt(edge.x * edge.x + edge.y * edge.y + edge.z * edge.z);
    Point const tangent{edge.x / length, edge.y / length, edge.z / length};
    Point const bitangent{positions[0].x - positions[3].x, positions[0].y - positions[3].y, positions[0].z - positions[3].z};
    Point const cross{normal.y * tangent.z - normal.z * tangent.y, normal.z * tangent.x - normal.x * tangent.z,
                      normal.x * tangent.y - normal.y * tangent.x};
    float const sign = cross.x * bitangent.x + cross.y * bitangent.y + cross.z * bitangent.z < 0.F ? -1.F : 1.F;
    // UV handedness determines which corner order faces the supplied normal.
    constexpr std::array forward{0U, 1U, 2U, 0U, 2U, 3U}, reverse{0U, 2U, 1U, 0U, 3U, 2U};
    for (auto const index : sign < 0.F ? forward : reverse) {
        vertices.push_back(
            {.position = positions[index], .normal = normal, .uv = uv[index], .tangent = {tangent.x, tangent.y, tangent.z, sign}});
    }
}

void add_box(std::vector<MeshVertex>& vertices) {
    constexpr float lo = -.5F, hi = .5F;
    quad(vertices, {Point{lo, lo, lo}, {hi, lo, lo}, {hi, hi, lo}, {lo, hi, lo}}, {0.F, 0.F, -1.F});
    quad(vertices, {Point{hi, lo, hi}, {lo, lo, hi}, {lo, hi, hi}, {hi, hi, hi}}, {0.F, 0.F, 1.F});
    quad(vertices, {Point{lo, lo, hi}, {lo, lo, lo}, {lo, hi, lo}, {lo, hi, hi}}, {-1.F, 0.F, 0.F});
    quad(vertices, {Point{hi, lo, lo}, {hi, lo, hi}, {hi, hi, hi}, {hi, hi, lo}}, {1.F, 0.F, 0.F});
    quad(vertices, {Point{lo, hi, lo}, {hi, hi, lo}, {hi, hi, hi}, {lo, hi, hi}}, {0.F, 1.F, 0.F});
    quad(vertices, {Point{lo, lo, hi}, {hi, lo, hi}, {hi, lo, lo}, {lo, lo, lo}}, {0.F, -1.F, 0.F});
}

struct Ring {
    float radius, y;
    float normal_radius, normal_y;
    float v;
};

MeshVertex ring_vertex(Ring const& ring, Point const direction, float u) {
    return {.position = {ring.radius * direction.x, ring.y, ring.radius * direction.z},
            .normal = {ring.normal_radius * direction.x, ring.normal_y, ring.normal_radius * direction.z},
            .uv = {u, ring.v},
            .tangent = {-direction.z, 0.F, direction.x, 1.F}};
}

void add_band(std::vector<MeshVertex>& vertices, Ring const& upper, Ring const& lower, std::size_t sides = radial_segments,
              bool opposite_diagonal = false) {
    for (std::size_t side = 0U; side < sides; ++side) {
        float const u_a = static_cast<float>(side) / static_cast<float>(sides);
        float const u_b = static_cast<float>(side + 1U) / static_cast<float>(sides);
        Point const direction_a = circle(side, sides), direction_b = circle(side + 1U, sides);
        auto const  upper_a = ring_vertex(upper, direction_a, u_a), upper_b = ring_vertex(upper, direction_b, u_b);
        auto const  lower_a = ring_vertex(lower, direction_a, u_a), lower_b = ring_vertex(lower, direction_b, u_b);
        if (upper.radius == 0.F || lower.radius == 0.F) {
            // One triangle per pole segment avoids zero-area triangles and undefined UV frames.
            float const u = (u_a + u_b) * .5F;
            Point const direction{std::cos(DirectX::XM_2PI * u), 0.F, std::sin(DirectX::XM_2PI * u)};
            if (upper.radius == 0.F) {
                triangle(vertices, ring_vertex(upper, direction, u), lower_b, lower_a);
            } else {
                triangle(vertices, upper_a, upper_b, ring_vertex(lower, direction, u));
            }
        } else if (opposite_diagonal) {
            triangle(vertices, lower_a, upper_b, lower_b);
            triangle(vertices, lower_a, upper_a, upper_b);
        } else {
            triangle(vertices, upper_a, upper_b, lower_b);
            triangle(vertices, upper_a, lower_b, lower_a);
        }
    }
}

void add_cap(std::vector<MeshVertex>& vertices, float y, float radius, bool top, std::size_t sides = radial_segments) {
    Point const             normal{0.F, top ? 1.F : -1.F, 0.F};
    DirectX::XMFLOAT4 const tangent{1.F, 0.F, 0.F, top ? -1.F : 1.F};
    MeshVertex const        center{.position = {0.F, y, 0.F}, .normal = normal, .uv = {.5F, .5F}, .tangent = tangent};
    auto const              corner = [&](std::size_t side) {
        auto const direction = circle(side, sides);
        return MeshVertex{.position = {radius * direction.x, y, radius * direction.z},
                          .normal = normal,
                          .uv = {.5F + .5F * direction.x, .5F + .5F * direction.z},
                          .tangent = tangent};
    };
    for (std::size_t side = 0U; side < sides; ++side) {
        auto const a = corner(side), b = corner(side + 1U);
        triangle(vertices, center, top ? b : a, top ? a : b);
    }
}

void add_cylinder(std::vector<MeshVertex>& vertices, bool legacy) {
    float const       radius = legacy ? 1.F : .5F;
    float const       bottom = legacy ? 0.F : -.5F, top = legacy ? 1.F : .5F;
    std::size_t const sides = legacy ? column_sides : radial_segments;
    add_band(vertices, {radius, top, 1.F, 0.F, 0.F}, {radius, bottom, 1.F, 0.F, 1.F}, sides, legacy);
    add_cap(vertices, bottom, radius, false, sides);
    add_cap(vertices, top, radius, true, sides);
}

Ring latitude_ring(std::size_t latitude, bool capsule) {
    constexpr std::size_t latitudes = hemisphere_segments * 2U;
    float const           angle = DirectX::XM_PI * static_cast<float>(latitude) / static_cast<float>(latitudes);
    float const           radial = latitude == 0U || latitude == latitudes ? 0.F : std::sin(angle);
    float const           vertical = latitude == hemisphere_segments ? 0.F : std::cos(angle);
    if (!capsule) {
        return {.5F * radial, .5F * vertical, radial, vertical, static_cast<float>(latitude) / static_cast<float>(latitudes)};
    }
    float const hemisphere = latitude <= hemisphere_segments ? .5F : -.5F;
    float const arc = .5F * angle + (latitude <= hemisphere_segments ? 0.F : 1.F);
    return {.5F * radial, hemisphere + .5F * vertical, radial, vertical, arc / (DirectX::XM_PIDIV2 + 1.F)};
}

void add_round_surface(std::vector<MeshVertex>& vertices, bool capsule) {
    auto upper = latitude_ring(0U, capsule);
    for (std::size_t latitude = 1U; latitude <= hemisphere_segments * 2U; ++latitude) {
        if (capsule && latitude == hemisphere_segments + 1U) {
            Ring const equator{.5F, -.5F, 1.F, 0.F, (DirectX::XM_PIDIV4 + 1.F) / (DirectX::XM_PIDIV2 + 1.F)};
            add_band(vertices, upper, equator);
            upper = equator;
        }
        auto const lower = latitude_ring(latitude, capsule);
        add_band(vertices, upper, lower);
        upper = lower;
    }
}

using VertexKey = std::array<std::uint32_t, 18U>;

VertexKey vertex_key(MeshVertex const& vertex) {
    auto const bits = [](float const component) { return std::bit_cast<std::uint32_t>(component); };
    return {bits(vertex.position.x), bits(vertex.position.y), bits(vertex.position.z), bits(vertex.normal.x),  bits(vertex.normal.y),
            bits(vertex.normal.z),   bits(vertex.uv.x),       bits(vertex.uv.y),       bits(vertex.tangent.x), bits(vertex.tangent.y),
            bits(vertex.tangent.z),  bits(vertex.tangent.w),  bits(vertex.uv1.x),      bits(vertex.uv1.y),     bits(vertex.color.x),
            bits(vertex.color.y),    bits(vertex.color.z),    bits(vertex.color.w)};
}

struct VertexHash {
    std::size_t operator()(VertexKey const& key) const {
        std::uint64_t hash = 0U;
        for (auto const component : key) {
            hash = (std::rotl(hash, 7) ^ component) * 0x9e3779b185ebca87ULL;
        }
        return static_cast<std::size_t>(hash ^ (hash >> 32));
    }
};

std::shared_ptr<MeshAsset const> build_primitive(PrimitiveKind kind) {
    auto const corners = primitive_vertices(kind);
    auto       mesh = std::make_shared<MeshAsset>();
    mesh->vertices.reserve(corners.size());
    mesh->indices.reserve(corners.size());
    auto const& descriptor = primitive_descriptor(kind);
    mesh->min = descriptor.minimum;
    mesh->max = descriptor.maximum;
    mesh->texcoord_mask = 1U;

    // Reuse bit-identical vertices without changing the corner order used by the renderer and BLAS.
    std::unordered_map<VertexKey, std::uint32_t, VertexHash> lookup;
    lookup.reserve(corners.size());
    for (auto const& corner : corners) {
        auto const [entry, inserted] = lookup.try_emplace(vertex_key(corner), static_cast<std::uint32_t>(mesh->vertices.size()));
        if (inserted) {
            mesh->vertices.push_back(corner);
        }
        mesh->indices.push_back(entry->second);
    }
    return mesh;
}
} // namespace

std::shared_ptr<MeshAsset const> weld_mesh_vertices(MeshAsset const& source) {
    // A rest-position match does not imply matching skin weights or morph deltas.
    // Preserve the authored deformation topology until it is evaluated.
    if (!source.skin_vertices.empty() || !source.morph_targets.empty() || !source.previous_positions.empty()) {
        return std::make_shared<MeshAsset const>(source);
    }
    auto mesh = std::make_shared<MeshAsset>();
    mesh->min = source.min;
    mesh->max = source.max;
    mesh->source_mesh_name = source.source_mesh_name;
    mesh->source_primitive_index = source.source_primitive_index;
    mesh->source_name_unique = source.source_name_unique;
    mesh->texcoord_mask = source.texcoord_mask;
    mesh->tangent_texcoord = source.tangent_texcoord;
    mesh->recompute_deformed_normals = source.recompute_deformed_normals;
    mesh->topology = source.topology;
    mesh->shading = source.shading;
    std::unordered_map<VertexKey, std::uint32_t, VertexHash> lookup;
    lookup.reserve(source.vertices.size());
    mesh->indices.reserve(source.indices.size());
    std::vector<std::uint32_t> remapped;
    remapped.reserve(source.vertices.size());
    for (auto const& vertex : source.vertices) {
        auto const [entry, inserted] = lookup.try_emplace(vertex_key(vertex), static_cast<std::uint32_t>(mesh->vertices.size()));
        if (inserted) {
            mesh->vertices.push_back(vertex);
        }
        remapped.push_back(entry->second);
    }
    for (auto const index : source.indices) {
        mesh->indices.push_back(remapped.at(index));
    }
    return mesh;
}

std::vector<MeshVertex> primitive_vertices(PrimitiveKind kind) {
    std::vector<MeshVertex> vertices;
    switch (kind) {
        case PrimitiveKind::Box:
            vertices.reserve(36U);
            add_box(vertices);
            break;
        case PrimitiveKind::Column:
            vertices.reserve(column_sides * 12U);
            add_cylinder(vertices, true);
            break;
        case PrimitiveKind::Plane:
            vertices.reserve(6U);
            quad(vertices, {Point{-.5F, 0.F, .5F}, {.5F, 0.F, .5F}, {.5F, 0.F, -.5F}, {-.5F, 0.F, -.5F}}, {0.F, 1.F, 0.F});
            break;
        case PrimitiveKind::Sphere:
        case PrimitiveKind::Capsule:
            vertices.reserve(radial_segments * hemisphere_segments * 12U);
            add_round_surface(vertices, kind == PrimitiveKind::Capsule);
            break;
        case PrimitiveKind::Cylinder:
            vertices.reserve(radial_segments * 12U);
            add_cylinder(vertices, false);
            break;
        case PrimitiveKind::Cone: {
            vertices.reserve(radial_segments * 6U);
            float const radial = 1.F / std::sqrt(1.25F);
            add_band(vertices, {0.F, .5F, radial, .5F * radial, 0.F}, {.5F, -.5F, radial, .5F * radial, 1.F});
            add_cap(vertices, -.5F, .5F, false);
            break;
        }
        default:
            throw std::invalid_argument("Unknown built-in primitive kind.");
    }
    return vertices;
}

std::shared_ptr<MeshAsset const> primitive_mesh(PrimitiveKind kind) {
    switch (kind) {
        case PrimitiveKind::Box: {
            static auto const mesh = build_primitive(PrimitiveKind::Box);
            return mesh;
        }
        case PrimitiveKind::Column: {
            static auto const mesh = build_primitive(PrimitiveKind::Column);
            return mesh;
        }
        case PrimitiveKind::Plane: {
            static auto const mesh = build_primitive(PrimitiveKind::Plane);
            return mesh;
        }
        case PrimitiveKind::Sphere: {
            static auto const mesh = build_primitive(PrimitiveKind::Sphere);
            return mesh;
        }
        case PrimitiveKind::Cylinder: {
            static auto const mesh = build_primitive(PrimitiveKind::Cylinder);
            return mesh;
        }
        case PrimitiveKind::Cone: {
            static auto const mesh = build_primitive(PrimitiveKind::Cone);
            return mesh;
        }
        case PrimitiveKind::Capsule: {
            static auto const mesh = build_primitive(PrimitiveKind::Capsule);
            return mesh;
        }
    }
    throw std::invalid_argument("Unknown built-in primitive kind.");
}
} // namespace tajs::assets
