#include "engine/assets/canonical_mesh.h"
#include "engine/assets/asset_database.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <unordered_map>

namespace tajs::assets {
namespace {
using namespace DirectX;
constexpr std::size_t max_stream_bytes = 1ULL << 30;

bool finite(XMFLOAT2 v) { return std::isfinite(v.x) && std::isfinite(v.y); }
bool finite(XMFLOAT3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

bool matches(MeshVertex const& v, CanonicalCorner const& c, XMFLOAT3 p) {
    return v.position.x == p.x && v.position.y == p.y && v.position.z == p.z && v.normal.x == c.normal.x && v.normal.y == c.normal.y &&
           v.normal.z == c.normal.z && v.uv.x == c.uv.x && v.uv.y == c.uv.y && v.uv1.x == c.uv1.x && v.uv1.y == c.uv1.y;
}

// A section is allowed to share a render vertex only across compatible
// corners. Equal values alone cannot establish authored connectivity.
struct VertexKey {
    std::uint32_t point, uv, normal, smoothing, face;
    bool          negative_uv;
    // After a local edit, two uses of the same source attribute can differ.
    std::array<float, 7> values;
    bool operator==(VertexKey const&) const = default;
};
struct VertexHash {
    std::size_t operator()(VertexKey const& key) const {
        std::size_t result = key.point;
        for (auto const item : {key.uv, key.normal, key.smoothing, key.face, std::uint32_t(key.negative_uv)}) {
            result ^= item + 0x9e3779b9U + (result << 6U) + (result >> 2U);
        }
        return result;
    }
};

void check_section(CanonicalMesh const& mesh, CanonicalSection const& section) {
    if (!section.triangle_count || section.first_triangle > mesh.triangles.size() ||
        section.triangle_count > mesh.triangles.size() - section.first_triangle ||
        section.triangle_count > max_stream_bytes / (3 * sizeof(std::uint32_t)) || section.texcoord_mask > 3 ||
        section.tangent_texcoord > 1) {
        throw std::invalid_argument("Invalid mesh section range or UV channels.");
    }
}

void check_triangle(CanonicalMesh const& mesh, CanonicalTriangle const& tri, std::size_t section) {
    if (tri.face >= mesh.faces.size() || mesh.faces[tri.face].section != section) {
        throw std::invalid_argument("Triangle belongs to a different mesh section.");
    }
    auto const& face = mesh.faces[tri.face];
    for (auto const index : tri.corners) {
        if (index < face.first_corner || index - face.first_corner >= face.corner_count || index >= mesh.corners.size()) {
            throw std::invalid_argument("Triangle references a corner outside its face.");
        }
    }
    auto const& c = tri.corners;
    if (c[0] == c[1] || c[1] == c[2] || c[2] == c[0]) {
        throw std::invalid_argument("A triangle requires three distinct corners.");
    }
}

void generate_flat_normals(MeshAsset& mesh) {
    if (mesh.indices.size() > max_stream_bytes / sizeof(MeshVertex)) {
        throw std::runtime_error("Flat normals would exceed the mesh section vertex limit.");
    }
    MeshStream<MeshVertex> flat;
    flat.reserve(mesh.indices.size());
    for (std::size_t index = 0U; index < mesh.indices.size(); index += 3U) {
        auto       a = mesh.vertices[mesh.indices[index]];
        auto       b = mesh.vertices[mesh.indices[index + 1U]];
        auto       c = mesh.vertices[mesh.indices[index + 2U]];
        auto const origin = XMLoadFloat3(&a.position);
        auto const cross =
            XMVector3Cross(XMVectorSubtract(XMLoadFloat3(&b.position), origin), XMVectorSubtract(XMLoadFloat3(&c.position), origin));
        float const length_squared = XMVectorGetX(XMVector3LengthSq(cross));
        auto const  normal = std::isfinite(length_squared) && length_squared > 1e-20F
                                 ? XMVectorDivide(cross, XMVectorReplicate(std::sqrt(length_squared)))
                                 : XMVectorSet(0.F, 1.F, 0.F, 0.F);
        XMStoreFloat3(&a.normal, normal);
        b.normal = c.normal = a.normal;
        static_cast<void>(flat.insert(flat.end(), {a, b, c}));
    }
    remap_mesh_deformation(mesh, mesh.indices);
    mesh.vertices = std::move(flat);
    std::iota(mesh.indices.begin(), mesh.indices.end(), std::uint32_t{});
}

MeshAsset const& indexed_source(CanonicalIndexedSection const& section) {
    if (!section.source) {
        throw std::invalid_argument("Missing indexed section in the native mesh.");
    }
    return *section.source;
}

void validate_indexed_section(CanonicalIndexedSection const& section) {
    auto const& source = indexed_source(section);
    if (source.vertices.size() > max_stream_bytes / sizeof(MeshVertex) ||
        source.indices.size() > max_stream_bytes / sizeof(std::uint32_t) || source.deformation_active || source.previous_pose_valid ||
        !source.previous_positions.empty() || source.morph_pose ||
        (section.reverse_winding && source.topology != MeshTopology::Triangles)) {
        throw std::invalid_argument("Invalid bind geometry in the native mesh.");
    }
    if (section.frames > FrameGeneration::Accumulated ||
        (section.frames != FrameGeneration::Mikk &&
         (source.topology != MeshTopology::Triangles || section.has_tangents ||
          (section.frames == FrameGeneration::Accumulated && (!source.skin_vertices.empty() || !source.morph_targets.empty()))))) {
        throw std::invalid_argument("Invalid native mesh frame generation policy.");
    }
    validate_mesh_streams(source);
    for (auto const& vertex : source.vertices) {
        if ((section.has_tangents && std::abs(vertex.tangent.w) != 1.F) ||
            (!section.has_tangents && !XMVector4Equal(XMLoadFloat4(&vertex.tangent), XMVectorZero())) ||
            (!section.has_normals && !XMVector3Equal(XMLoadFloat3(&vertex.normal), XMVectorZero())) ||
            (!section.has_colors && !XMVector4Equal(XMLoadFloat4(&vertex.color), XMVectorReplicate(1.F)))) {
            throw std::invalid_argument("Native mesh attributes disagree with their declared presence.");
        }
    }
}

using Point = DirectX::XMFLOAT3;
constexpr auto maximum_vertices = max_stream_bytes / sizeof(MeshVertex);
Point add(Point a, Point b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Point subtract(Point a, Point b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Point scale(Point a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Point a, Point b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Point cross(Point a, Point b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Point normalized(Point v) {
    auto const extent = std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)});
    if (!(extent > 0) || !std::isfinite(extent))
        throw std::invalid_argument("Invalid accumulated frame direction.");
    v = scale(v, 1 / extent);
    return scale(v, 1 / std::sqrt(dot(v, v)));
}
void accumulate_frames(MeshAsset& mesh, bool reversed) {
    if (mesh.vertices.empty() || mesh.indices.empty() || mesh.indices.size() % 3 != 0) {
        throw std::invalid_argument("PBRT: a shape needs complete nonempty triangles.");
    }
    if (mesh.vertices.size() > maximum_vertices)
        throw std::invalid_argument("PBRT geometry exceeds the native import budget.");
    bool const flat = std::ranges::any_of(mesh.vertices, [](auto const& v) { return dot(v.normal, v.normal) == 0; });
    if (flat) {
        if (mesh.indices.size() > maximum_vertices)
            throw std::invalid_argument("PBRT flat geometry exceeds the import budget.");
        MeshStream<MeshVertex> expanded;
        expanded.reserve(mesh.indices.size());
        for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
            auto const a = mesh.vertices.at(mesh.indices[i]), b = mesh.vertices.at(mesh.indices[i + 1]),
                       c = mesh.vertices.at(mesh.indices[i + 2]);
            auto const area = cross(subtract(b.position, a.position), subtract(c.position, a.position));
            // A collapsed triangle has no coverage, but source meshes may retain
            // it alongside ordinary faces. Only its unused shading frame needs
            // a deterministic finite direction; camera/light directions remain strict.
            auto const normal = area.x == 0 && area.y == 0 && area.z == 0 ? Point{0, 1, 0} : normalized(area);
            for (auto value : {a, b, c}) {
                if (dot(value.normal, value.normal) == 0)
                    value.normal = normal;
                mesh.indices[expanded.size()] = static_cast<std::uint32_t>(expanded.size());
                expanded.push_back(value);
            }
        }
        mesh.vertices = std::move(expanded);
    }
    std::vector<Point> tangents(mesh.vertices.size()), bitangents(mesh.vertices.size());
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        if (reversed)
            std::swap(mesh.indices[i + 1], mesh.indices[i + 2]);
        auto const  a = mesh.vertices.at(mesh.indices[i]), b = mesh.vertices.at(mesh.indices[i + 1]),
                    c = mesh.vertices.at(mesh.indices[i + 2]);
        auto const  e1 = subtract(b.position, a.position), e2 = subtract(c.position, a.position);
        float const u1 = b.uv.x - a.uv.x, v1 = b.uv.y - a.uv.y, u2 = c.uv.x - a.uv.x, v2 = c.uv.y - a.uv.y;
        float const determinant = u1 * v2 - u2 * v1;
        if (std::abs(determinant) > 1e-20F) {
            auto const t = scale(subtract(scale(e1, v2), scale(e2, v1)), 1 / determinant);
            auto const bitangent = scale(subtract(scale(e2, u1), scale(e1, u2)), 1 / determinant);
            for (unsigned j = 0; j < 3; ++j) {
                auto const index = mesh.indices[i + j];
                tangents[index] = add(tangents[index], t);
                bitangents[index] = add(bitangents[index], bitangent);
            }
        }
    }
    mesh.min = mesh.max = mesh.vertices.front().position;
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        auto& vertex = mesh.vertices[i];
        vertex.normal = normalized(reversed ? scale(vertex.normal, -1) : vertex.normal);
        auto tangent = subtract(tangents[i], scale(vertex.normal, dot(tangents[i], vertex.normal)));
        if (dot(tangent, tangent) < 1e-20F)
            tangent = cross(std::abs(vertex.normal.y) < .9F ? Point{0, 1, 0} : Point{1, 0, 0}, vertex.normal);
        tangent = normalized(tangent);
        vertex.tangent = {tangent.x, tangent.y, tangent.z, dot(cross(vertex.normal, tangent), bitangents[i]) < 0 ? -1.F : 1.F};
        auto const p = vertex.position;
        mesh.min = {std::min(mesh.min.x, p.x), std::min(mesh.min.y, p.y), std::min(mesh.min.z, p.z)};
        mesh.max = {std::max(mesh.max.x, p.x), std::max(mesh.max.y, p.y), std::max(mesh.max.z, p.z)};
    }
}

MeshAsset build_indexed_section(CanonicalIndexedSection const& section) {
    validate_indexed_section(section);
    MeshAsset product = *section.source;
    if (section.frames == FrameGeneration::Accumulated) {
        accumulate_frames(product, section.reverse_winding);
        return product;
    }
    if (section.reverse_winding) {
        for (std::size_t i = 0; i < product.indices.size(); i += 3) {
            std::swap(product.indices[i + 1], product.indices[i + 2]);
        }
    }
    if (!section.has_normals && product.topology == MeshTopology::Triangles) {
        generate_flat_normals(product);
    } else if (!section.has_normals) {
        for (auto& vertex : product.vertices) {
            vertex.normal = {0, 1, 0};
        }
    }
    if (!section.has_normals || !section.has_tangents) {
        generate_tangents(product);
        if (section.frames == FrameGeneration::MikkWithFallback) {
            repair_unassigned_tangents(product);
        }
    }
    if (product.vertices.size() > max_stream_bytes / sizeof(MeshVertex)) {
        throw std::length_error("Tangent splitting exceeds the mesh section vertex limit.");
    }
    return product;
}

bool same_deformation(MeshAsset const& source, unsigned point, MeshAsset const& product, unsigned vertex) {
    if (!source.skin_vertices.empty()) {
        auto const a = source.skin_vertices[point], b = product.skin_vertices[vertex];
        if (a.count != b.count) {
            return false;
        }
        for (unsigned k = 0; k < a.count; ++k) {
            auto const x = source.skin_influences[a.first + k], y = product.skin_influences[b.first + k];
            if (x.joint != y.joint || x.weight != y.weight) {
                return false;
            }
        }
    }
    auto const same_delta = [&](auto const& a, auto const& b) {
        return a.empty() ? b.empty() : !b.empty() && XMVector3Equal(XMLoadFloat3(&a[point]), XMLoadFloat3(&b[vertex]));
    };
    for (std::size_t i = 0; i < source.morph_targets.size(); ++i) {
        auto const& a = source.morph_targets[i];
        auto const& b = product.morph_targets[i];
        if (!same_delta(a.positions, b.positions) || !same_delta(a.normals, b.normals) || !same_delta(a.tangents, b.tangents)) {
            return false;
        }
    }
    return true;
}

void validate_indexed_product(CanonicalIndexedSection const& section, MeshAsset const& product) {
    auto const& source = *section.source;
    if (source.topology != product.topology || source.shading != product.shading || source.indices.size() != product.indices.size() ||
        source.texcoord_mask != product.texcoord_mask || source.tangent_texcoord != product.tangent_texcoord ||
        source.recompute_deformed_normals != product.recompute_deformed_normals ||
        source.skin_vertices.empty() != product.skin_vertices.empty() ||
        !std::ranges::equal(source.morph_targets, product.morph_targets, {}, &MeshMorphTarget::name, &MeshMorphTarget::name)) {
        throw std::invalid_argument("Derived section disagrees with the native mesh.");
    }
    validate_mesh_deformation(product);
    for (std::size_t i = 0; i < source.indices.size(); ++i) {
        auto const           point = source.indices[i];
        constexpr std::array reflected{0U, 2U, 1U};
        auto const           use = section.reverse_winding ? i / 3 * 3 + reflected[i % 3] : i;
        auto const           vertex = product.indices[use];
        if (vertex >= product.vertices.size()) {
            throw std::invalid_argument("Invalid derived mesh index.");
        }
        auto const& a = source.vertices[point];
        auto const& b = product.vertices[vertex];
        if (!XMVector3Equal(XMLoadFloat3(&a.position), XMLoadFloat3(&b.position)) ||
            !XMVector2Equal(XMLoadFloat2(&a.uv), XMLoadFloat2(&b.uv)) || !XMVector2Equal(XMLoadFloat2(&a.uv1), XMLoadFloat2(&b.uv1)) ||
            !XMVector4Equal(XMLoadFloat4(&a.color), XMLoadFloat4(&b.color)) ||
            (section.has_normals && section.frames != FrameGeneration::Accumulated &&
             !XMVector3Equal(XMLoadFloat3(&a.normal), XMLoadFloat3(&b.normal))) ||
            (section.has_normals && section.has_tangents && !XMVector4Equal(XMLoadFloat4(&a.tangent), XMLoadFloat4(&b.tangent))) ||
            !same_deformation(source, point, product, vertex)) {
            throw std::invalid_argument("Derived mesh attributes disagree with their source.");
        }
    }
}

MeshElementCounts indexed_counts(std::span<CanonicalIndexedSection const> sections) {
    MeshElementCounts counts;
    for (auto const& section : sections) {
        auto const& source = indexed_source(section);
        counts.points += source.vertices.size();
        if (source.topology == MeshTopology::Triangles) {
            counts.corners += source.indices.size();
            counts.faces += source.indices.size() / 3;
        }
        if (counts.points > UINT32_MAX || counts.corners > UINT32_MAX) {
            throw std::length_error("Native mesh exceeds the element index range.");
        }
    }
    return counts;
}
void validate_boundaries(CanonicalMesh const& mesh) {
    auto const& b = mesh.boundaries;
    if (!b.point_count && b.corner_points.empty() && b.faces.empty() && b.triangles.empty()) {
        return;
    }
    if (mesh.indexed.empty() || !b.point_count || b.faces.empty() || b.corner_points.size() > UINT32_MAX ||
        std::ranges::any_of(b.corner_points, [&](auto point) { return point >= b.point_count; })) {
        throw std::invalid_argument("Invalid indexed boundary points.");
    }
    std::size_t next = 0;
    for (auto const& face : b.faces) {
        if (face.first_corner != next || face.corner_count < 3 || face.corner_count > b.corner_points.size() - next ||
            face.section >= mesh.indexed.size()) {
            throw std::invalid_argument("Invalid indexed polygon boundary.");
        }
        next += face.corner_count;
    }
    if (next != b.corner_points.size()) {
        throw std::invalid_argument("Unassigned indexed polygon corners.");
    }
    std::vector<std::uint32_t>                  uses(b.faces.size());
    std::unordered_map<std::uint32_t, XMFLOAT3> positions;
    std::size_t                                 triangle = 0;
    for (std::size_t i = 0; i < mesh.indexed.size(); ++i) {
        auto const& section = mesh.indexed[i];
        auto const& source = *section.source;
        if (source.topology != MeshTopology::Triangles || source.indices.size() / 3 > b.triangles.size() - triangle) {
            throw std::invalid_argument("Invalid indexed polygon triangle count.");
        }
        for (std::size_t j = 0; j < source.indices.size(); j += 3) {
            auto const& tri = b.triangles[triangle++];
            if (tri.face >= b.faces.size()) {
                throw std::invalid_argument("Unknown indexed polygon.");
            }
            auto const& face = b.faces[tri.face];
            if (face.section != i || ++uses[tri.face] > face.corner_count - 2U) {
                throw std::invalid_argument("Invalid indexed face assignment.");
            }
            for (std::size_t k = 0; k < 3; ++k) {
                auto const corner = tri.corners[k];
                if (corner < face.first_corner || corner - face.first_corner >= face.corner_count || corner == tri.corners[(k + 1) % 3]) {
                    throw std::invalid_argument("Triangle outside its indexed polygon.");
                }
                auto const  use = section.reverse_winding && k != 0 ? 3 - k : k;
                auto const& position = source.vertices[source.indices[j + use]].position;
                auto const [entry, inserted] = positions.try_emplace(b.corner_points[corner], position);
                if (!inserted && !XMVector3Equal(XMLoadFloat3(&entry->second), XMLoadFloat3(&position))) {
                    throw std::invalid_argument("Inconsistent control point positions across indexed polygon uses.");
                }
            }
        }
    }
    if (triangle != b.triangles.size() || std::ranges::contains(uses, 0U)) {
        throw std::invalid_argument("Unassigned indexed polygon or triangle.");
    }
}
} // namespace

std::size_t repair_unassigned_tangents(MeshAsset& mesh) {
    std::size_t repaired = 0;
    for (auto& v : mesh.vertices) {
        if (v.tangent.w != 0) {
            continue;
        }
        double const x = v.normal.x, y = v.normal.y, z = v.normal.z;
        bool const   use_x = std::abs(x) < .9;
        double const a = use_x ? 0 : z, b = use_x ? -z : 0, c = use_x ? y : -x;
        double const magnitude = std::sqrt(a * a + b * b + c * c);
        if (!(magnitude > 0)) {
            throw std::invalid_argument("Cannot build a tangent for a zero normal.");
        }
        double const inverse = 1 / magnitude;
        v.tangent = {float(a * inverse), float(b * inverse), float(c * inverse), 1};
        ++repaired;
    }
    return repaired;
}

MeshElementCounts mesh_element_counts(CanonicalMesh const& mesh) {
    if (mesh.boundaries.point_count) {
        return {mesh.boundaries.point_count, mesh.boundaries.faces.size(), mesh.boundaries.corner_points.size()};
    }
    if (!mesh.indexed.empty()) {
        return indexed_counts(mesh.indexed);
    }
    return {mesh.points.size(), mesh.faces.size(), mesh.corners.size()};
}

CanonicalTriangle canonical_triangle(CanonicalMesh const& mesh, std::size_t section, std::size_t triangle) {
    if (mesh.indexed.empty()) {
        auto const& range = mesh.sections.at(section);
        if (triangle >= range.triangle_count) {
            throw std::out_of_range("Triangle outside the mesh section.");
        }
        return mesh.triangles.at(range.first_triangle + triangle);
    }
    auto const& source = indexed_source(mesh.indexed.at(section));
    if (source.topology != MeshTopology::Triangles || triangle >= source.indices.size() / 3) {
        throw std::out_of_range("No such triangle in the indexed section.");
    }
    auto const end = indexed_counts(std::span(mesh.indexed).first(section + 1));
    auto const face = static_cast<std::uint32_t>(end.faces - source.indices.size() / 3 + triangle);
    if (mesh.boundaries.point_count) {
        return mesh.boundaries.triangles.at(face);
    }
    auto const        first = face * 3U;
    CanonicalTriangle result{face, {first, first + 1U, first + 2U}};
    if (mesh.indexed[section].reverse_winding) {
        std::swap(result.corners[1], result.corners[2]);
    }
    return result;
}

void validate_canonical_mesh(CanonicalMesh const& mesh) {
    if (!mesh.indexed.empty()) {
        if (!mesh.points.empty() || !mesh.corners.empty() || !mesh.faces.empty() || !mesh.triangles.empty() || !mesh.sections.empty()) {
            throw std::invalid_argument("A native mesh cannot have competing definitions.");
        }
        indexed_counts(mesh.indexed);
        for (auto const& section : mesh.indexed) {
            validate_indexed_section(section);
        }
        validate_boundaries(mesh);
        return;
    }
    validate_boundaries(mesh);
    if (mesh.points.empty() || mesh.faces.empty() || mesh.sections.empty() ||
        mesh.points.size() * sizeof(CanonicalPoint) + mesh.corners.size() * sizeof(CanonicalCorner) +
                mesh.faces.size() * sizeof(CanonicalFace) + mesh.triangles.size() * sizeof(CanonicalTriangle) +
                mesh.sections.size() * sizeof(CanonicalSection) >
            UINT32_MAX) {
        throw std::invalid_argument("Invalid canonical mesh size.");
    }
    for (auto const& point : mesh.points) {
        if (!finite(point.position)) {
            throw std::invalid_argument("Nonfinite mesh point.");
        }
    }
    for (auto const& corner : mesh.corners) {
        if (corner.point >= mesh.points.size() || !finite(corner.normal) || !finite(corner.uv) || !finite(corner.uv1) ||
            !finite(corner.source_uv_value)) {
            throw std::invalid_argument("Invalid mesh corner.");
        }
    }
    std::size_t next_corner = 0;
    for (auto const& face : mesh.faces) {
        if (face.section >= mesh.sections.size() || face.first_corner != next_corner || face.corner_count < 3 ||
            face.corner_count > mesh.corners.size() - next_corner) {
            throw std::invalid_argument("Invalid mesh face boundary.");
        }
        next_corner += face.corner_count;
    }
    if (next_corner != mesh.corners.size()) {
        throw std::invalid_argument("Unassigned mesh corners.");
    }
    std::size_t                next_triangle = 0;
    std::vector<std::uint32_t> counts(mesh.faces.size());
    for (std::size_t i = 0; i < mesh.sections.size(); ++i) {
        auto const& section = mesh.sections[i];
        check_section(mesh, section);
        if (section.first_triangle != next_triangle) {
            throw std::invalid_argument("Mesh sections must partition the triangle stream.");
        }
        for (unsigned j = 0; j < section.triangle_count; ++j) {
            auto const& tri = mesh.triangles[next_triangle++];
            check_triangle(mesh, tri, i);
            if (++counts[tri.face] > mesh.faces[tri.face].corner_count - 2U) {
                throw std::invalid_argument("Too many triangles for the mesh face.");
            }
        }
    }
    if (next_triangle != mesh.triangles.size() || std::ranges::contains(counts, 0U)) {
        throw std::invalid_argument("Unassigned triangles or empty mesh face.");
    }
}

void validate_canonical_product(StaticMeshAsset const& asset) {
    if (!asset.canonical) {
        return;
    }
    auto const& mesh = *asset.canonical;
    validate_canonical_mesh(mesh);
    if (asset.terrain || mesh.sections.size() + mesh.indexed.size() != asset.primitives.size()) {
        throw std::invalid_argument("Canonical mesh sections disagree with the native mesh.");
    }
    for (std::size_t i = 0; i < asset.primitives.size(); ++i) {
        auto const& product = asset.primitives[i].mesh;
        if (!mesh.indexed.empty()) {
            if (!product) {
                throw std::invalid_argument("Missing derived section.");
            }
            validate_indexed_product(mesh.indexed[i], *product);
            continue;
        }
        auto const& section = mesh.sections[i];
        if (!product || product->topology != MeshTopology::Triangles || product->indices.size() != section.triangle_count * 3ULL ||
            product->texcoord_mask != section.texcoord_mask || product->tangent_texcoord != section.tangent_texcoord) {
            throw std::invalid_argument("Indexed section disagrees with canonical geometry.");
        }
        // Independent of render vertex numbering, including authored weld settings.
        for (std::size_t j = 0; j < product->indices.size(); ++j) {
            auto const& tri = mesh.triangles[section.first_triangle + j / 3];
            auto const& corner = mesh.corners[tri.corners[j % 3]];
            auto const  index = product->indices[j];
            if (index >= product->vertices.size() || !matches(product->vertices[index], corner, mesh.points[corner.point].position)) {
                throw std::invalid_argument("Indexed triangle does not match its canonical corners.");
            }
        }
    }
}

void verify_mesh_derivation(StaticMeshAsset const& asset) {
    validate_canonical_product(asset);
    if (!asset.canonical) {
        return;
    }
    // Replay the builder only on explicit verification. Compare by corner
    // so an allowed weld or a different vertex numbering stays equivalent.
    for (std::size_t i = 0; i < asset.primitives.size(); ++i) {
        auto const  rebuilt = build_mesh_section(*asset.canonical, i);
        auto const& product = *asset.primitives[i].mesh;
        if (rebuilt.indices.size() != product.indices.size()) {
            throw std::invalid_argument("Rebuilt mesh section has a different index count.");
        }
        for (std::size_t j = 0; j < rebuilt.indices.size(); ++j) {
            auto const& a = rebuilt.vertices[rebuilt.indices[j]];
            auto const& b = product.vertices[product.indices[j]];
            if (!XMVector3Equal(XMLoadFloat3(&a.normal), XMLoadFloat3(&b.normal)) ||
                !XMVector4Equal(XMLoadFloat4(&a.tangent), XMLoadFloat4(&b.tangent))) {
                throw std::invalid_argument("Stored normal or tangent differs from the rebuilt frame at section " + std::to_string(i) +
                                            ", index " + std::to_string(j) + ".");
            }
        }
    }
}

MeshAsset build_mesh_section(CanonicalMesh const& mesh, std::size_t section_index) {
    if (!mesh.indexed.empty()) {
        return build_indexed_section(mesh.indexed.at(section_index));
    }
    auto const& section = mesh.sections.at(section_index);
    check_section(mesh, section);
    MeshAsset product;
    product.source_primitive_index = section_index;
    product.texcoord_mask = static_cast<std::uint8_t>(section.texcoord_mask);
    product.tangent_texcoord = section.tangent_texcoord;
    product.indices.reserve(section.triangle_count * 3ULL);
    {
        std::unordered_map<VertexKey, std::uint32_t, VertexHash> vertices;
        for (std::size_t i = 0; i < section.triangle_count; ++i) {
            auto const& tri = mesh.triangles[section.first_triangle + i];
            check_triangle(mesh, tri, section_index);
            auto const& face = mesh.faces[tri.face];
            auto const  uv = [&](unsigned j) {
                auto const& c = mesh.corners[tri.corners[j]];
                return section.tangent_texcoord == 0 ? c.uv : c.uv1;
            };
            auto const   a = uv(0), b = uv(1), c = uv(2);
            double const determinant = (double(b.x) - a.x) * (double(c.y) - a.y) - (double(c.x) - a.x) * (double(b.y) - a.y);
            for (auto const index : tri.corners) {
                auto const&     corner = mesh.corners[index];
                bool const      generated = corner.source_normal == missing_mesh_attribute;
                auto const      n = corner.normal;
                VertexKey const key{corner.point,
                                    corner.source_uv,
                                    corner.source_normal,
                                    generated ? face.smoothing : 0U,
                                    generated && !face.smoothing ? tri.face : 0U,
                                    determinant < 0,
                                    {n.x, n.y, n.z, corner.uv.x, corner.uv.y, corner.uv1.x, corner.uv1.y}};
                auto const [entry, inserted] = vertices.try_emplace(key, static_cast<std::uint32_t>(product.vertices.size()));
                if (inserted) {
                    if (product.vertices.size() >= max_stream_bytes / sizeof(MeshVertex)) {
                        throw std::length_error("Mesh section exceeds the vertex limit.");
                    }
                    auto const p = mesh.points.at(corner.point).position;
                    if (!finite(p) || !finite(n) || !finite(corner.uv) || !finite(corner.uv1)) {
                        throw std::invalid_argument("Cannot build a mesh with nonfinite vertex attributes.");
                    }
                    if (product.vertices.empty()) {
                        product.min = product.max = p;
                    } else {
                        product.min = {std::min(product.min.x, p.x), std::min(product.min.y, p.y), std::min(product.min.z, p.z)};
                        product.max = {std::max(product.max.x, p.x), std::max(product.max.y, p.y), std::max(product.max.z, p.z)};
                    }
                    product.vertices.push_back({.position = p, .normal = n, .uv = corner.uv, .uv1 = corner.uv1});
                }
                product.indices.push_back(entry->second);
            }
        }
    }
    generate_tangents(product);
    if (product.vertices.size() > max_stream_bytes / sizeof(MeshVertex)) {
        throw std::length_error("Tangent splitting exceeds the mesh section vertex limit.");
    }
    return product;
}

std::vector<MeshEdge> build_mesh_edges(CanonicalMesh const& mesh) {
    validate_canonical_mesh(mesh);
    std::vector<MeshEdge>                          edges;
    std::unordered_map<std::uint64_t, std::size_t> indices;
    auto const                                     add_use = [&](std::uint32_t first, std::uint32_t second, EdgeUse use) {
        auto const [a, b] = std::minmax(first, second);
        auto const key = (std::uint64_t(a) << 32U) | b;
        auto const [where, inserted] = indices.try_emplace(key, edges.size());
        if (inserted) {
            edges.push_back({a, b, {}});
        }
        edges[where->second].uses.push_back(use);
    };
    if (mesh.boundaries.point_count) {
        auto const& b = mesh.boundaries;
        for (std::uint32_t i = 0; i < b.faces.size(); ++i) {
            auto const& face = b.faces[i];
            for (std::uint32_t j = 0; j < face.corner_count; ++j) {
                auto const start = face.first_corner + j;
                auto const end = face.first_corner + (j + 1) % face.corner_count;
                add_use(b.corner_points[start], b.corner_points[end], {i, start});
            }
        }
        return edges;
    }
    std::uint32_t point_base = 0, face_index = 0;
    for (auto const& section : mesh.indexed) {
        auto const& source = *section.source;
        if (source.topology == MeshTopology::Triangles) {
            for (std::size_t first = 0; first < source.indices.size(); first += 3, ++face_index) {
                for (unsigned j = 0; j < 3; ++j) {
                    add_use(point_base + source.indices[first + j], point_base + source.indices[first + (j + 1) % 3],
                            {face_index, face_index * 3 + j});
                }
            }
        }
        point_base += static_cast<std::uint32_t>(source.vertices.size());
    }
    for (std::uint32_t i = 0; i < mesh.faces.size(); ++i) {
        auto const& face = mesh.faces[i];
        for (std::uint32_t j = 0; j < face.corner_count; ++j) {
            auto const start = face.first_corner + j;
            auto const end = face.first_corner + (j + 1) % face.corner_count;
            add_use(mesh.corners[start].point, mesh.corners[end].point, {i, start});
        }
    }
    return edges;
}
} // namespace tajs::assets
