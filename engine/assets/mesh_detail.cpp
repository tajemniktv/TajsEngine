#include "engine/assets/mesh_detail.h"
#include "engine/assets/mesh_pages.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <utility>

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

std::shared_ptr<MeshAsset> derived_mesh(MeshAsset const& source) {
    auto mesh = std::make_shared<MeshAsset>();
    mesh->min = source.min;
    mesh->max = source.max;
    mesh->source_mesh_name = source.source_mesh_name;
    mesh->source_primitive_index = source.source_primitive_index;
    mesh->source_name_unique = source.source_name_unique;
    mesh->texcoord_mask = source.texcoord_mask;
    mesh->tangent_texcoord = source.tangent_texcoord;
    mesh->shading = source.shading;
    return mesh;
}

std::shared_ptr<MeshAsset const> compact(MeshAsset const& source, std::span<unsigned const> indices) {
    auto                  mesh = derived_mesh(source);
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

std::size_t simplify(MeshAsset const& mesh, std::span<unsigned char const> locks, std::size_t target, std::span<unsigned> indices,
                     float& error) {
    auto const& first = mesh.vertices.front();
    // Attribute order follows MeshVertex. Emphasize both UV channels and
    // handedness. Only use existing vertices, never average across a seam.
    constexpr std::array weights{.25F, .25F, .25F, .75F, .75F, .1F, .1F, .1F, 1.F, .75F, .75F, .2F, .2F, .2F, .5F};
    static_assert(offsetof(MeshVertex, normal) + sizeof(weights) == sizeof(MeshVertex));
    constexpr unsigned flags = meshopt_SimplifyLockBorder | meshopt_SimplifyErrorAbsolute | meshopt_SimplifyRegularizeLight;
    return meshopt_simplifyWithAttributes(indices.data(), mesh.indices.data(), mesh.indices.size(), &first.position.x, mesh.vertices.size(),
                                          sizeof(MeshVertex), &first.normal.x, sizeof(MeshVertex), weights.data(), weights.size(),
                                          locks.data(), target, std::numeric_limits<float>::max(), flags, &error);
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
    auto const            welded = weld_mesh_vertices(*source);
    auto const            locks = lock_seams(*welded);
    std::vector<unsigned> indices(welded->indices.size());
    // Derive every level from the original to avoid accumulating errors.
    for (unsigned divisor : {2U, 4U, 8U, 16U}) {
        auto const  target = std::max<std::size_t>(64U, indices.size() / (divisor * 3U)) * 3U;
        float       error = 0;
        auto const  count = simplify(*welded, locks, target, indices, error);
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

namespace {
struct Triangle {
    std::array<float, 3> center;
    unsigned             first;
};

std::size_t spatial_split(std::span<Triangle> triangles) {
    auto lo = triangles.front().center;
    auto hi = lo;
    for (auto const& triangle : triangles) {
        for (unsigned i = 0; i < 3; ++i) {
            lo[i] = std::min(lo[i], triangle.center[i]);
            hi[i] = std::max(hi[i], triangle.center[i]);
        }
    }
    // A midpoint split keeps regular tessellations aligned with cell boundaries.
    // Use double for spans and sums even when the source spans the full float range.
    auto       extent = [&](unsigned i) { return double(hi[i]) - lo[i]; };
    auto const axis = std::ranges::max(std::array{0U, 1U, 2U}, {}, extent);
    if (lo[axis] == hi[axis]) {
        return triangles.size() / 2;
    }
    double const midpoint = (double(lo[axis]) + hi[axis]) * .5;
    auto const   right = std::ranges::partition(triangles, [&](Triangle const& t) { return t.center[axis] < midpoint; });
    auto const   left = triangles.size() - right.size();
    if (std::min(left, right.size()) >= triangles.size() / 8) {
        return left;
    }
    // Bound recursion depth even for exponentially spaced centers and isolated outliers.
    std::ranges::sort(triangles, {}, [&](Triangle const& t) { return std::pair{t.center[axis], t.first}; });
    return triangles.size() / 2;
}

std::vector<MeshCluster> partition(MeshAsset const& mesh, unsigned max_vertices, unsigned max_triangles, std::vector<unsigned>& indices,
                                   std::vector<unsigned>* source_triangles = nullptr) {
    std::vector<Triangle> triangles;
    triangles.reserve(mesh.indices.size() / 3);
    for (unsigned i = 0; i < mesh.indices.size(); i += 3) {
        auto const& a = mesh.vertices[mesh.indices[i]].position;
        auto const& b = mesh.vertices[mesh.indices[i + 1]].position;
        auto const& c = mesh.vertices[mesh.indices[i + 2]].position;
        auto        center = [](double x, double y, double z) { return static_cast<float>((x + y + z) / 3.); };
        triangles.push_back({{center(a.x, b.x, c.x), center(a.y, b.y, c.y), center(a.z, b.z, c.z)}, i});
    }

    std::vector<MeshCluster> result;
    indices.reserve(mesh.indices.size());
    // Count distinct source indices, including attribute seams. Each attempted
    // group gets a fresh stamp, so even a high-valence fan needs no adjacency scan.
    std::vector<unsigned> seen(mesh.vertices.size());
    unsigned              stamp = 0;
    auto                  emit = [&](std::span<Triangle const> group) {
        ++stamp;
        auto const& origin = mesh.vertices[mesh.indices[group.front().first]].position;
        MeshCluster cluster{origin, origin, static_cast<unsigned>(indices.size()), static_cast<unsigned>(group.size() * 3), 0};
        for (auto const& triangle : group) {
            for (auto index : std::span(mesh.indices).subspan(triangle.first, 3)) {
                if (seen[index] == stamp) {
                    continue;
                }
                seen[index] = stamp;
                if (++cluster.vertex_count > max_vertices) {
                    return false;
                }
                auto const& p = mesh.vertices[index].position;
                cluster.min = {std::min(cluster.min.x, p.x), std::min(cluster.min.y, p.y), std::min(cluster.min.z, p.z)};
                cluster.max = {std::max(cluster.max.x, p.x), std::max(cluster.max.y, p.y), std::max(cluster.max.z, p.z)};
            }
        }
        for (auto const& triangle : group) {
            auto const corners = std::span(mesh.indices).subspan(triangle.first, 3);
            indices.insert(indices.end(), corners.begin(), corners.end());
            if (source_triangles) {
                source_triangles->push_back(triangle.first / 3);
            }
        }
        result.push_back(cluster);
        return true;
    };
    auto split = [&](auto&& self, std::span<Triangle> group) -> void {
        if (group.size() <= max_triangles && emit(group)) {
            return;
        }
        auto const boundary = spatial_split(group);
        self(self, group.first(boundary));
        self(self, group.subspan(boundary));
    };
    split(split, triangles);
    return result;
}
} // namespace

ClusteredMesh build_mesh_clusters(std::shared_ptr<MeshAsset const> source, std::vector<unsigned>* source_triangles) {
    check_source(source);
    if (source_triangles) {
        source_triangles->clear();
    }
    if (!static_mesh_candidate(*source)) {
        return {.mesh = std::move(source), .clusters = {}};
    }
    std::vector<unsigned> indices;
    auto                  clusters = partition(*source, 64U, 124U, indices, source_triangles);
    return {compact(*source, indices), std::move(clusters)};
}

MeshPageHierarchy build_mesh_pages(std::shared_ptr<MeshAsset const> source) {
    check_source(source);
    MeshPageHierarchy hierarchy;
    hierarchy.source = std::move(source);
    if (!static_mesh_candidate(*hierarchy.source)) {
        return hierarchy;
    }
    auto welded = weld_mesh_vertices(*hierarchy.source);
    if (welded->vertices.size() < hierarchy.source->vertices.size()) {
        hierarchy.source = std::move(welded);
    }
    auto const&        mesh = *hierarchy.source;
    constexpr unsigned page_vertex_limit = 256;
    hierarchy.source_triangles.reserve(mesh.indices.size() / 3);
    auto const         groups = partition(mesh, page_vertex_limit, 512U, hierarchy.fine_indices, &hierarchy.source_triangles);
    auto               locks = lock_seams(mesh);
    constexpr unsigned none = std::numeric_limits<unsigned>::max();
    // A vertex that belongs to multiple pages must never be contracted,
    // even on non-manifold input where the open-edge test can miss a seam.
    std::vector<unsigned> owners(mesh.vertices.size(), none);
    auto const            fine = std::span<unsigned const>(hierarchy.fine_indices);
    for (auto const& group : groups) {
        for (auto index : fine.subspan(group.first_index, group.index_count)) {
            if (owners[index] != none && owners[index] != group.first_index) {
                locks[index] = meshopt_SimplifyVertex_Lock;
            }
            owners[index] = group.first_index;
        }
    }
    std::ranges::fill(owners, none);
    hierarchy.pages.reserve(groups.size());
    for (auto const& group : groups) {
        MeshAsset                  local;
        std::vector<unsigned char> local_locks;
        std::vector<unsigned>      global;
        local.vertices.reserve(group.vertex_count);
        local.indices.reserve(group.index_count);
        for (auto index : fine.subspan(group.first_index, group.index_count)) {
            if (owners[index] == none) {
                owners[index] = static_cast<unsigned>(local.vertices.size());
                local.vertices.push_back(mesh.vertices[index]);
                global.push_back(index);
                local_locks.push_back(locks[index]);
            }
            local.indices.push_back(owners[index]);
        }
        MeshPage              page{.bounds = group, .reductions = {}};
        std::vector<unsigned> coarse(group.index_count);
        std::size_t           previous = group.index_count;
        for (auto divisor : {2U, 4U}) {
            float      error = 0;
            auto const count = simplify(local, local_locks, (group.index_count / (divisor * 3U)) * 3U, coarse, error);
            if (count < 3 || count > previous * 9U / 10U || !std::isfinite(error) || error < 0.F) {
                continue;
            }
            MeshPageReduction reduced;
            reduced.error_m = std::max(page.error(page.fallback_level()), error);
            reduced.indices.reserve(count);
            std::array<bool, page_vertex_limit> seen{};
            for (auto index : std::span(coarse).first(count)) {
                reduced.indices.push_back(global[index]);
                reduced.vertex_count += !std::exchange(seen[index], true);
            }
            if (!page.reductions.empty() && page.reductions.back().vertex_count < reduced.vertex_count) {
                continue;
            }
            previous = count;
            page.reductions.push_back(std::move(reduced));
        }
        hierarchy.pages.push_back(std::move(page));
        for (auto index : global) {
            owners[index] = none;
        }
    }
    return hierarchy;
}

std::shared_ptr<MeshAsset const> compact_mesh_page(MeshPageHierarchy const& hierarchy, std::size_t group, std::uint8_t level) {
    auto const& page = hierarchy.pages.at(group);
    auto const  indices = level ? std::span(page.reductions.at(level - 1).indices)
                                : std::span(hierarchy.fine_indices).subspan(page.bounds.first_index, page.bounds.index_count);
    auto        mesh = derived_mesh(*hierarchy.source);
    mesh->min = page.bounds.min;
    mesh->max = page.bounds.max;
    auto const count = level ? page.reductions.at(level - 1).vertex_count : page.bounds.vertex_count;
    mesh->indices.reserve(indices.size());
    mesh->vertices.reserve(count);
    // A dense remap here would scan the entire source for every streamed page.
    std::unordered_map<unsigned, unsigned> remap;
    remap.reserve(count);
    for (auto index : indices) {
        auto const [entry, added] = remap.try_emplace(index, static_cast<unsigned>(mesh->vertices.size()));
        if (added) {
            mesh->vertices.push_back(hierarchy.source->vertices.at(index));
        }
        mesh->indices.push_back(entry->second);
    }
    return mesh;
}

std::shared_ptr<MeshAsset const> assemble_mesh_pages(MeshPageHierarchy const& hierarchy, std::span<std::uint8_t const> levels) {
    if (!hierarchy.source || hierarchy.pages.size() != levels.size()) {
        throw std::invalid_argument("Mesh page selections must match the source hierarchy.");
    }
    std::vector<unsigned> indices;
    for (std::size_t i = 0; i < hierarchy.pages.size(); ++i) {
        auto const& page = hierarchy.pages[i];
        auto const  range = std::span(hierarchy.fine_indices).subspan(page.bounds.first_index, page.bounds.index_count);
        auto const  chosen = levels[i] ? std::span(page.reductions.at(levels[i] - 1).indices) : range;
        indices.insert(indices.end(), chosen.begin(), chosen.end());
    }
    return indices.size() == hierarchy.fine_indices.size() ? hierarchy.source : compact(*hierarchy.source, indices);
}
} // namespace tajs::assets
