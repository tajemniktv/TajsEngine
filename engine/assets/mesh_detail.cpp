#include "engine/assets/mesh_detail.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_map>

namespace tajs::assets {
namespace {
void check_source(std::shared_ptr<MeshAsset const> const& source) {
    if (!source || (source->topology == MeshTopology::Triangles && source->indices.size() % 3 != 0) ||
        source->indices.size() > std::numeric_limits<unsigned>::max() || source->vertices.size() > std::numeric_limits<unsigned>::max() ||
        std::ranges::any_of(source->indices, [&](unsigned i) { return i >= source->vertices.size(); }) ||
        std::ranges::any_of(source->vertices, [](MeshVertex const& vertex) {
            return !std::ranges::all_of(std::bit_cast<std::array<float, 18>>(vertex), [](float value) { return std::isfinite(value); });
        })) {
        throw std::invalid_argument("Mesh detail generation requires finite vertices and valid primitive indices.");
    }
}

struct PositionHash {
    std::size_t operator()(std::array<float, 3> const& point) const noexcept {
        std::hash<float> hash;
        return hash(point[0]) ^ std::rotl(hash(point[1]), 17) ^ std::rotl(hash(point[2]), 31);
    }
};

std::vector<unsigned char> lock_seams(MeshAsset const& welded) {
    // Bit-identical corners have already been merged. Coincident remaining
    // vertices can encode UV, tangent, colour or hard normal discontinuities.
    std::unordered_map<std::array<float, 3>, unsigned, PositionHash> first;
    first.reserve(welded.vertices.size());
    std::vector<unsigned char> locks(welded.vertices.size());
    for (unsigned i = 0; i < welded.vertices.size(); ++i) {
        auto const& p = welded.vertices[i].position;
        auto const [entry, inserted] = first.try_emplace(std::array{p.x, p.y, p.z}, i);
        if (!inserted) {
            locks[i] = locks[entry->second] = meshopt_SimplifyVertex_Lock;
        }
    }
    return locks;
}

std::shared_ptr<MeshAsset const> compact(MeshAsset const& source, std::span<unsigned const> indices) {
    auto mesh = std::make_shared<MeshAsset>();
    mesh->min = source.min;
    mesh->max = source.max;
    mesh->source_mesh_name = source.source_mesh_name;
    mesh->source_primitive_index = source.source_primitive_index;
    mesh->source_name_unique = source.source_name_unique;
    mesh->texcoord_mask = source.texcoord_mask;
    mesh->tangent_texcoord = source.tangent_texcoord;
    mesh->shading = source.shading;
    constexpr unsigned    missing = std::numeric_limits<unsigned>::max();
    std::vector<unsigned> remap(source.vertices.size(), missing);
    mesh->indices.reserve(indices.size());
    for (auto index : indices) {
        auto& next = remap[index];
        if (next == missing) {
            next = static_cast<unsigned>(mesh->vertices.size());
            mesh->vertices.push_back(source.vertices[index]);
        }
        mesh->indices.push_back(next);
    }
    mesh->vertices.shrink_to_fit();
    return mesh;
}
} // namespace

bool static_mesh_candidate(MeshAsset const& mesh) {
    return mesh.topology == MeshTopology::Triangles && mesh.indices.size() >= 256U * 3U && !mesh.deformation_active &&
           mesh.skin_vertices.empty() && mesh.skin_influences.empty() && mesh.morph_targets.empty() && mesh.previous_positions.empty();
}

std::size_t mesh_geometry_bytes(MeshAsset const& mesh) {
    return mesh.vertices.size() * sizeof(MeshVertex) + mesh.indices.size() * sizeof(std::uint32_t);
}

StaticMeshLods build_static_mesh_lods(std::shared_ptr<MeshAsset const> source) {
    check_source(source);
    StaticMeshLods result;
    result.levels.push_back({source, 0.F});
    if (!static_mesh_candidate(*source)) {
        return result;
    }
    auto const  welded = weld_mesh_vertices(*source);
    auto const  locks = lock_seams(*welded);
    auto const& first = welded->vertices.front();
    // Attribute order follows MeshVertex. Emphasize both UV channels and
    // handedness; only use existing vertices, never average across a seam.
    constexpr std::array weights{.25F, .25F, .25F, .75F, .75F, .1F, .1F, .1F, 1.F, .75F, .75F, .2F, .2F, .2F, .5F};
    static_assert(offsetof(MeshVertex, normal) + sizeof(weights) == sizeof(MeshVertex));
    constexpr unsigned    flags = meshopt_SimplifyLockBorder | meshopt_SimplifyErrorAbsolute | meshopt_SimplifyRegularizeLight;
    std::vector<unsigned> indices(welded->indices.size());
    // Derive every level from the original to avoid accumulating errors.
    for (unsigned divisor : {2U, 4U, 8U, 16U}) {
        auto const target = std::max<std::size_t>(64U, indices.size() / (divisor * 3U)) * 3U;
        float      error = 0;
        auto const count =
            meshopt_simplifyWithAttributes(indices.data(), welded->indices.data(), welded->indices.size(), &first.position.x,
                                           welded->vertices.size(), sizeof(MeshVertex), &first.normal.x, sizeof(MeshVertex), weights.data(),
                                           weights.size(), locks.data(), target, std::numeric_limits<float>::max(), flags, &error);
        auto const& previous = result.levels.back();
        if (count < 3 || count > previous.mesh->indices.size() * 9 / 10 || !std::isfinite(error)) {
            break;
        }
        result.levels.push_back({compact(*welded, std::span(indices).first(count)), std::max(previous.error_m, error)});
        if (target == 64U * 3U) {
            break;
        }
    }
    return result;
}

ClusteredMesh build_mesh_clusters(std::shared_ptr<MeshAsset const> source) {
    check_source(source);
    if (!static_mesh_candidate(*source)) {
        return {.mesh = std::move(source), .clusters = {}};
    }
    constexpr unsigned           max_vertices = 64;
    constexpr unsigned           max_triangles = 124;
    auto const                   count = source->indices.size();
    std::vector<meshopt_Meshlet> groups(meshopt_buildMeshletsBound(count, max_vertices, max_triangles));
    std::vector<unsigned>        vertices(count);
    std::vector<unsigned char>   corners(count);
    groups.resize(meshopt_buildMeshlets(groups.data(), vertices.data(), corners.data(), source->indices.data(), count,
                                        &source->vertices.front().position.x, source->vertices.size(), sizeof(MeshVertex), max_vertices,
                                        max_triangles, 0.F));
    ClusteredMesh result;
    result.clusters.reserve(groups.size());
    std::vector<unsigned> indices;
    indices.reserve(count);
    for (auto const& group : groups) {
        auto const  first = static_cast<unsigned>(indices.size());
        auto const& origin = source->vertices[vertices[group.vertex_offset]].position;
        MeshCluster cluster{origin, origin, first, 3 * group.triangle_count, group.vertex_count};
        for (unsigned i = 0; i < cluster.index_count; ++i) {
            unsigned const index = vertices[group.vertex_offset + corners[group.triangle_offset + i]];
            auto const&    p = source->vertices[index].position;
            cluster.min = {std::min(cluster.min.x, p.x), std::min(cluster.min.y, p.y), std::min(cluster.min.z, p.z)};
            cluster.max = {std::max(cluster.max.x, p.x), std::max(cluster.max.y, p.y), std::max(cluster.max.z, p.z)};
            indices.push_back(index);
        }
        result.clusters.push_back(cluster);
    }
    result.mesh = compact(*source, indices);
    return result;
}
} // namespace tajs::assets
