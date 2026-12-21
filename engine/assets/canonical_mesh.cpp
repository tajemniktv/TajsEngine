#include "engine/assets/canonical_mesh.h"
#include "engine/assets/asset_database.h"

#include <algorithm>
#include <cmath>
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
} // namespace

void validate_canonical_mesh(CanonicalMesh const& mesh) {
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
    if (asset.terrain || mesh.sections.size() != asset.primitives.size()) {
        throw std::invalid_argument("Canonical mesh sections disagree with the native mesh.");
    }
    for (std::size_t i = 0; i < asset.primitives.size(); ++i) {
        auto const& product = asset.primitives[i].mesh;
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

MeshAsset build_mesh_section(CanonicalMesh const& mesh, std::size_t section_index) {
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
    for (std::uint32_t i = 0; i < mesh.faces.size(); ++i) {
        auto const& face = mesh.faces[i];
        for (std::uint32_t j = 0; j < face.corner_count; ++j) {
            auto const start = face.first_corner + j;
            auto const end = face.first_corner + (j + 1) % face.corner_count;
            auto const [a, b] = std::minmax(mesh.corners[start].point, mesh.corners[end].point);
            auto const key = (std::uint64_t(a) << 32U) | b;
            auto const [where, inserted] = indices.try_emplace(key, edges.size());
            if (inserted) {
                edges.push_back({a, b, {}});
            }
            edges[where->second].uses.push_back({i, start});
        }
    }
    return edges;
}
} // namespace tajs::assets
