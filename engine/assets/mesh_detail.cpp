#include "engine/assets/mesh_detail.h"
#include "engine/assets/mesh_pages.h"
#include "engine/assets/virtual_geometry_product.h"
#include <cstring>

#include "engine/core/tasks.h"
#include <meshoptimizer.h>
#include <atomic>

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
    auto mesh = derived_mesh(source);
    mesh->vertices.resize(std::min(source.vertices.size(), indices.size()));
    mesh->indices.assign(indices.begin(), indices.end());
    mesh->vertices.resize(meshopt_optimizeVertexFetch(mesh->vertices.data(), mesh->indices.data(), mesh->indices.size(),
                                                      source.vertices.data(), source.vertices.size(), sizeof(MeshVertex)));
    mesh->vertices.shrink_to_fit();
    return mesh;
}

// A small distance to the reduced surface does not protect coverage when
// both sides of a thin shell are in the same replacement. In that case
// require its longest triangle edge to fit the pixel target.
float folded_surface_error(MeshAsset const& patch) {
    using namespace DirectX;
    auto vertex = [&](size_t i) { return XMLoadFloat3(&patch.vertices[patch.indices[i]].position); };
    auto face = [&](size_t i) {
        auto const a = vertex(i);
        return XMVector3Cross(vertex(i + 1) - a, vertex(i + 2) - a);
    };
    auto axis = XMVectorZero();
    auto longest = XMVectorZero();
    for (size_t i = 0; i < patch.indices.size(); i += 3) {
        auto const a = vertex(i), b = vertex(i + 1), c = vertex(i + 2);
        axis += XMVector3Cross(b - a, c - a);
        longest = XMVectorMax(longest, XMVector3LengthSq(b - a));
        longest = XMVectorMax(longest, XMVector3LengthSq(c - a));
        longest = XMVectorMax(longest, XMVector3LengthSq(c - b));
    }
    for (size_t i = 0; i < patch.indices.size(); i += 3) {
        auto const n = face(i);
        if (XMVectorGetX(XMVector3Dot(axis, n)) <= 0.F && XMVectorGetX(XMVector3LengthSq(n)) > 0.F)
            return std::sqrt(XMVectorGetX(longest));
    }
    return 0.F;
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
        meshopt_optimizeVertexCache(indices.data(), indices.data(), count, welded->vertices.size());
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

    indices.resize(mesh.indices.size());
    if (source_triangles)
        source_triangles->resize(triangles.size());
    // Split only nodes that would have split in the serial traversal. Each
    // worker writes a disjoint interval and publication follows tree order.
    std::vector<std::span<Triangle>> ranges{std::span(triangles)};
    while (ranges.size() < 4) {
        auto it = std::ranges::max_element(ranges, {}, [](auto range) { return range.size(); });
        if (it->size() < 32768)
            break;
        auto range = *it;
        auto boundary = spatial_split(range);
        *it = range.first(boundary);
        ranges.insert(it + 1, range.subspan(boundary));
    }
    std::vector<std::vector<MeshCluster>> batches(ranges.size());
    std::atomic_uint                      next{};
    core::parallel_invoke(static_cast<unsigned>(ranges.size()), [&] {
        auto const slot = next++;
        auto&      result = batches[slot];
        // Spatial ordering keeps disconnected surfaces apart. Scan preserves
        // corner order, so duplicate faces need no reverse lookup.
        std::array<unsigned, 1536>       vertices;
        std::array<unsigned char, 1536>  corners;
        std::array<meshopt_Meshlet, 512> groups;
        auto                             split = [&](auto&& self, std::span<Triangle> group) -> void {
            if (group.size() > max_triangles) {
                auto const boundary = spatial_split(group);
                self(self, group.first(boundary));
                self(self, group.subspan(boundary));
                return;
            }
            auto const first = static_cast<size_t>(group.data() - triangles.data()) * 3;
            size_t     cursor = first;
            for (auto const& t : group) {
                std::copy_n(mesh.indices.data() + t.first, 3, indices.data() + cursor);
                if (source_triangles)
                    (*source_triangles)[cursor / 3] = t.first / 3;
                cursor += 3;
            }
            // The scan's scratch table is indexed by vertex ID. Rebase a
            // spatially local leaf to avoid a whole-mesh allocation per leaf.
            std::array<unsigned, 1536> compact;
            auto const                 count = group.size() * 3;
            auto const                 src = indices.data() + first;
            auto const [lo, hi] = std::minmax_element(src, src + count);
            unsigned const base = *lo;
            for (size_t i = 0; i < count; ++i)
                compact[i] = src[i] - base;
            auto const size = meshopt_buildMeshletsScan(groups.data(), vertices.data(), corners.data(), compact.data(), count,
                                                        *hi - base + 1, max_vertices, max_triangles);
            // Preserve balanced spatial pages when the vertex budget binds.
            // A short tail would pin nearly all of its vertices as page seams.
            if (size > 1) {
                auto const boundary = spatial_split(group);
                self(self, group.first(boundary));
                self(self, group.subspan(boundary));
                return;
            }
            auto const& part = groups.front();
            auto const* local = vertices.data() + part.vertex_offset;
            auto const  origin = mesh.vertices[base + *local].position;
            MeshCluster cluster{origin, origin, static_cast<unsigned>(first + part.triangle_offset), part.triangle_count * 3,
                                part.vertex_count};
            for (unsigned i = 1; i < part.vertex_count; ++i) {
                auto const p = mesh.vertices[base + local[i]].position;
                cluster.min = {std::min(cluster.min.x, p.x), std::min(cluster.min.y, p.y), std::min(cluster.min.z, p.z)};
                cluster.max = {std::max(cluster.max.x, p.x), std::max(cluster.max.y, p.y), std::max(cluster.max.z, p.z)};
            }
            result.push_back(cluster);
        };
        split(split, ranges[slot]);
    });
    auto result = std::move(batches.front());
    for (size_t i = 1; i < batches.size(); ++i)
        result.insert(result.end(), batches[i].begin(), batches[i].end());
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

VirtualGeometry cook_virtual_geometry(std::shared_ptr<MeshAsset const> source) {
    check_source(source);
    if (!static_mesh_candidate(*source))
        return {};
    VirtualGeometry result;
    auto            mesh = derived_mesh(*source);
    mesh->vertices = source->vertices;
    std::vector<unsigned> indices;
    auto const            leaves = partition(*source, 64U, 124U, indices, &result.source_triangles);
    mesh->indices = std::move(indices);
    mesh->min = source->min;
    mesh->max = source->max;
    for (auto const& leaf : leaves)
        result.groups.push_back({leaf.min, leaf.max, 0.F, ~0U, leaf.first_index, leaf.index_count});

    // Count corners in the current cut, including terminal roots. Removing
    // the local group reveals vertices shared with any external neighbour,
    // even for non-manifold input. Former internal borders can collapse.
    auto const            seams = lock_seams(*source);
    std::vector<unsigned> uses(mesh->vertices.size());
    std::vector<unsigned> remap(mesh->vertices.size(), ~0U);
    for (auto index : mesh->indices)
        ++uses[index];

    std::size_t begin = 0;
    while (result.groups.size() - begin > 1) {
        auto const end = result.groups.size();
        // The spatial partition emits neighbours in traversal order. Balance
        // the runs across the level so a trailing singleton is never stranded.
        auto const runs = (end - begin + 3) / 4;
        auto const level = begin;
        for (std::size_t run = 1; run <= runs; ++run) {
            auto const            stop = level + (end - level) * run / runs;
            auto const&           first = result.groups[begin];
            GeometryGroup         parent{first.min, first.max};
            MeshAsset             local;
            std::vector<unsigned> global;
            for (auto const& child : std::span(result.groups).subspan(begin, stop - begin)) {
                parent.min = {std::min(parent.min.x, child.min.x), std::min(parent.min.y, child.min.y),
                              std::min(parent.min.z, child.min.z)};
                parent.max = {std::max(parent.max.x, child.max.x), std::max(parent.max.y, child.max.y),
                              std::max(parent.max.z, child.max.z)};
                parent.error_m = std::max(parent.error_m, child.error_m);
                for (auto vertex : std::span(mesh->indices).subspan(child.first_index, child.index_count)) {
                    --uses[vertex];
                    if (remap[vertex] == ~0U) {
                        remap[vertex] = static_cast<unsigned>(global.size());
                        global.push_back(vertex);
                        local.vertices.push_back(mesh->vertices[vertex]);
                    }
                    local.indices.push_back(remap[vertex]);
                }
            }
            std::vector<unsigned char> locks;
            locks.reserve(global.size());
            for (auto vertex : global) {
                remap[vertex] = ~0U;
                locks.push_back(uses[vertex] ? meshopt_SimplifyVertex_Lock : seams[vertex]);
            }
            std::vector<unsigned> coarse(local.indices.size());
            float                 error = 0;
            auto const            count = simplify(local, locks, local.indices.size() / 6 * 3, coarse, error);
            // A positive floor distinguishes exact leaves from zero-cost planar reductions.
            parent.error_m += std::max(error, std::numeric_limits<float>::epsilon());
            if (count < 3 || count > local.indices.size() * 9 / 10 || !std::isfinite(parent.error_m) || error < 0.F) {
                for (auto vertex : local.indices)
                    ++uses[global[vertex]];
                begin = stop;
                continue;
            }
            parent.error_m = std::max(parent.error_m, folded_surface_error(local));
            if (mesh->indices.size() + count > std::numeric_limits<unsigned>::max())
                throw std::overflow_error("Virtual geometry exceeds indexed draw addressing.");
            parent.first_index = static_cast<unsigned>(mesh->indices.size());
            parent.index_count = static_cast<unsigned>(count);
            meshopt_optimizeVertexCache(coarse.data(), coarse.data(), count, local.vertices.size());
            for (auto index : std::span(coarse).first(count)) {
                mesh->indices.push_back(global[index]);
                ++uses[global[index]];
            }
            for (; begin < stop; ++begin)
                result.groups[begin].parent = static_cast<unsigned>(result.groups.size());
            result.groups.push_back(parent);
        }
    }
    result.source_triangles.resize(mesh->indices.size() / 3, ~0U);
    result.mesh = std::move(mesh);
    return result;
}

VirtualGeometry virtual_geometry_product(std::shared_ptr<MeshAsset const> source, DerivedDataOptions const& options) {
    if (!source || !options.enabled || !static_mesh_candidate(*source))
        return cook_virtual_geometry(std::move(source));

    // The cook reads native vertex attributes and triangle order. Bump
    // builder_version for changes to grouping, weights or seam rules.
    static_assert(sizeof(GeometryGroup) == 40 && sizeof(MeshVertex) == 72);
    auto bytes = [](auto const& values) {
        return std::span(reinterpret_cast<std::uint8_t const*>(values.data()), values.size() * sizeof(values.front()));
    };
    constexpr std::array<std::string_view, 1> layout{"MeshVertex72/GeometryGroup40/64v124t/fanout4/folded2"};
    DerivedDataKey                            key{.product = "TajsGeometry",
                                                  .product_version = 1,
                                                  .builder_version = MESHOPTIMIZER_VERSION,
                                                  .input = bytes(source->vertices),
                                                  .settings = bytes(source->indices),
                                                  .dependency_versions = layout};
    VirtualGeometry                           built;
    auto                                      encode = [&] {
        built = cook_virtual_geometry(source);
        std::array                counts{static_cast<unsigned>(built.groups.size()), static_cast<unsigned>(built.mesh->indices.size())};
        std::vector<std::uint8_t> data;
        for (auto part : {bytes(counts), bytes(built.groups), bytes(built.mesh->indices), bytes(built.source_triangles)})
            data.insert(data.end(), part.begin(), part.end());
        return data;
    };
    auto data = derived_bytes(key, options, encode);
    if (built.mesh)
        return built;

    auto decode = [&]() -> VirtualGeometry {
        std::array<unsigned, 2> counts{};
        if (data.size() < sizeof(counts))
            return {};
        std::memcpy(counts.data(), data.data(), sizeof(counts));
        auto const [groups, indices] = counts;
        if (!groups || indices < source->indices.size() || indices % 3 ||
            sizeof(counts) + groups * sizeof(GeometryGroup) + (std::size_t(indices) + indices / 3) * sizeof(unsigned) != data.size())
            return {};
        auto            mesh = derived_mesh(*source);
        VirtualGeometry result;
        auto            cursor = data.data() + sizeof(counts);
        auto            read = [&](auto& target, unsigned count) {
            target.resize(count);
            auto const length = count * sizeof(target.front());
            std::memcpy(target.data(), cursor, length);
            cursor += length;
        };
        read(result.groups, groups);
        read(mesh->indices, indices);
        read(result.source_triangles, indices / 3);
        unsigned first = 0;
        for (unsigned i = 0; i < groups; ++i) {
            auto const& group = result.groups[i];
            if (group.first_index != first || !group.index_count || group.index_count % 3 || group.index_count > indices - first)
                return {};
            // A valid product checksum only establishes byte integrity. Every
            // candidate must enclose its own geometry before GPU rejection.
            for (auto index : std::span(mesh->indices).subspan(first, group.index_count)) {
                if (index >= source->vertices.size())
                    return {};
                auto const& p = source->vertices[index].position;
                if (!(group.min.x <= p.x && p.x <= group.max.x && group.min.y <= p.y && p.y <= group.max.y && group.min.z <= p.z &&
                      p.z <= group.max.z))
                    return {};
            }
            first += group.index_count;
        }
        if (!conservative_geometry_groups(result.groups) || first != indices ||
            std::ranges::any_of(result.source_triangles, [&](unsigned face) { return face != ~0U && face >= source->indices.size() / 3; }))
            return {};
        mesh->vertices = source->vertices;
        result.mesh = std::move(mesh);
        return result;
    };
    auto result = decode();
    if (result.mesh)
        return result;
    static_cast<void>(derived_bytes(key, options, encode, true));
    return built;
}

bool conservative_geometry_groups(std::span<GeometryGroup const> groups) {
    for (std::size_t i = 0; i < groups.size(); ++i) {
        auto const& g = groups[i];
        if (!std::isfinite(g.error_m) || g.error_m < 0 || !std::isfinite(g.min.x) || !std::isfinite(g.min.y) || !std::isfinite(g.min.z) ||
            !std::isfinite(g.max.x) || !std::isfinite(g.max.y) || !std::isfinite(g.max.z) || g.min.x > g.max.x || g.min.y > g.max.y ||
            g.min.z > g.max.z)
            return false;
        if (g.parent == ~0U)
            continue;
        if (g.parent <= i || g.parent >= groups.size())
            return false;
        auto const& p = groups[g.parent];
        if (p.error_m <= 0 || p.error_m < g.error_m || p.min.x > g.min.x || p.min.y > g.min.y || p.min.z > g.min.z || p.max.x < g.max.x ||
            p.max.y < g.max.y || p.max.z < g.max.z)
            return false;
    }
    return true;
}

std::vector<unsigned> select_geometry_cut(VirtualGeometry const& geometry, DirectX::XMFLOAT4 const& clip_w, float pixels_per_unit,
                                          float error_pixels, std::span<unsigned char const> resident, DirectX::XMFLOAT4 clip_z) {
    auto const& groups = geometry.groups;
    if (!conservative_geometry_groups(groups) || (!resident.empty() && resident.size() != groups.size()) || !(pixels_per_unit > 0) ||
        !std::isfinite(pixels_per_unit) || !(error_pixels >= 0) || !std::isfinite(error_pixels))
        throw std::invalid_argument("Invalid virtual geometry selection inputs.");

    // A replacement is atomic across siblings. Determine eligibility before
    // walking roots down so resident grandchildren cannot bypass missing data.
    enum class State { Leaf, Ready, Blocked, Omitted, Refined };
    std::vector<State> states(groups.size(), State::Leaf);
    for (unsigned i = 0; i < groups.size(); ++i) {
        auto const parent = groups[i].parent;
        bool const missing = !resident.empty() && !resident[i];
        if (parent == ~0U) {
            if (missing)
                throw std::invalid_argument("Virtual geometry requires resident roots.");
        } else {
            if (parent <= i || parent >= groups.size())
                throw std::invalid_argument("Invalid virtual geometry parent order.");
            if (states[parent] != State::Blocked)
                states[parent] = missing ? State::Blocked : State::Ready;
        }
    }

    std::vector<unsigned> cut;
    for (auto i = groups.size(); i-- > 0;) {
        auto const& g = groups[i];
        if (g.parent != ~0U && states[g.parent] != State::Refined) {
            states[i] = State::Omitted;
            continue;
        }
        auto const nearest = [&](DirectX::XMFLOAT4 const& plane) {
            return plane.x * (plane.x >= 0 ? g.min.x : g.max.x) + plane.y * (plane.y >= 0 ? g.min.y : g.max.y) +
                   plane.z * (plane.z >= 0 ? g.min.z : g.max.z) + plane.w;
        };
        float const depth = nearest(clip_w);
        if (states[i] == State::Ready &&
            !(error_pixels > 0 && depth > 0 && nearest(clip_z) > 0 && g.error_m * pixels_per_unit <= depth * error_pixels))
            states[i] = State::Refined;
        else
            cut.push_back(static_cast<unsigned>(i));
    }
    std::ranges::reverse(cut);
    return cut;
}

MeshPageHierarchy partition_virtual_geometry(std::shared_ptr<MeshAsset const> const& source, VirtualGeometry const& cooked,
                                             std::size_t page_limit) {
    if (!source || !conservative_geometry_groups(cooked.groups) ||
        (!cooked.groups.empty() && (!cooked.mesh || cooked.mesh->vertices.size() != source->vertices.size() ||
                                    cooked.source_triangles.size() != cooked.mesh->indices.size() / 3)))
        throw std::invalid_argument("Page partition requires the original mesh and matching cooked forest.");
    auto const&       groups = cooked.groups;
    MeshPageHierarchy result;
    auto&             pages = result.pages;
    result.source = source;
    constexpr unsigned  target = 4096;
    std::vector<size_t> triangles(groups.size());
    for (unsigned i = 0; i < groups.size(); ++i) {
        auto const& group = groups[i];
        if (!group.error_m)
            triangles[i] = group.index_count / 3;
        if (group.first_index % 3 || !group.index_count || group.index_count % 3 ||
            std::size_t(group.first_index) + group.index_count > cooked.mesh->indices.size())
            throw std::invalid_argument("Invalid cooked triangle range.");
        if (group.parent != ~0U) {
            if (group.parent <= i || group.parent >= groups.size())
                throw std::invalid_argument("Invalid cooked parent order.");
            triangles[group.parent] += triangles[i];
        }
    }
    std::vector<unsigned> owner(groups.size(), ~0U), local(groups.size());

    for (auto i = groups.size(); i-- > 0;) {
        if (triangles[i] > target)
            continue;
        auto const parent = groups[i].parent;
        if (parent == ~0U || owner[parent] == ~0U) {
            // Each root needs a draw row per instance. The count can only
            // grow, so reject fragmented forests before copying page payloads.
            if (pages.size() == page_limit) {
                pages.clear();
                return result;
            }
            owner[i] = static_cast<unsigned>(pages.size());
            pages.emplace_back();
        } else
            owner[i] = owner[parent];
    }
    std::vector<std::vector<unsigned>> nodes(pages.size());
    for (unsigned i = 0; i < groups.size(); ++i) {
        if (owner[i] == ~0U) {
            local[i] = static_cast<unsigned>(result.ancestors.size());
            auto group = groups[i];
            auto indices = std::span(cooked.mesh->indices).subspan(group.first_index, group.index_count);
            group.first_index = static_cast<unsigned>(result.ancestor_indices.size());
            result.ancestor_indices.insert(result.ancestor_indices.end(), indices.begin(), indices.end());
            result.ancestors.push_back(group);
            continue;
        }
        auto& list = nodes[owner[i]];
        local[i] = static_cast<unsigned>(list.size());
        list.push_back(i);
    }
    for (auto& ancestor : result.ancestors)
        if (ancestor.parent != ~0U)
            ancestor.parent = local[ancestor.parent];
    std::vector<unsigned> seen(source->vertices.size(), ~0U);
    for (unsigned page = 0; page < nodes.size(); ++page) {
        auto const  root = nodes[page].back();
        auto const& coarse = groups[root];
        auto&       output = pages[page];
        if (coarse.parent != ~0U)
            output.parent = local[coarse.parent];
        auto const start = static_cast<unsigned>(result.fine_indices.size());
        output.bounds = {coarse.min, coarse.max, start, 0, 0};
        for (auto id : nodes[page]) {
            auto g = groups[id];
            if (id != root)
                g.parent = local[g.parent];
            else
                g.parent = ~0U;
            auto const indices = std::span(cooked.mesh->indices).subspan(g.first_index, g.index_count);
            auto const faces = std::span(cooked.source_triangles).subspan(g.first_index / 3, g.index_count / 3);
            g.first_index = output.bounds.index_count;
            output.bounds.index_count += g.index_count;
            for (auto v : indices)
                output.bounds.vertex_count += std::exchange(seen.at(v), page) != page;
            result.fine_indices.insert(result.fine_indices.end(), indices.begin(), indices.end());
            result.source_triangles.insert(result.source_triangles.end(), faces.begin(), faces.end());
            output.groups.push_back(g);
            if (id == root && coarse.error_m > 0) {
                auto& reduction = output.reductions.emplace_back();
                reduction.indices.assign(indices.begin(), indices.end());
                for (auto v : indices)
                    reduction.vertex_count += std::exchange(seen[v], ~0U) != ~0U;
                reduction.error_m = coarse.error_m;
            }
        }
    }
    // Only one physical row per placement owns the upper ranges. Keep page
    // demand bounds local. Indirect commands use each ancestor's own bounds.
    if (!result.ancestors.empty()) {
        auto& first = pages.at(0);
        first.ancestor_indices = static_cast<unsigned>(result.ancestor_indices.size());
        auto extra = [&](std::span<unsigned const> local_indices, unsigned marker) {
            for (auto v : local_indices)
                seen.at(v) = marker;
            unsigned count = 0;
            for (auto v : result.ancestor_indices)
                count += std::exchange(seen.at(v), marker) != marker;
            return count;
        };
        first.fine_extra_vertices = extra(std::span(result.fine_indices).first(first.bounds.index_count), ~1U);
        if (first.fallback_level())
            first.pinned_extra_vertices = extra(first.reductions.back().indices, ~2U);
    }
    return result;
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
        MeshPage              page{.bounds = group, .groups = {}, .reductions = {}};
        std::vector<unsigned> coarse(group.index_count);
        std::size_t           previous = group.index_count;
        // A low simplifier metric alone cannot certify a folded patch.
        // Match the conservative floor used by virtual geometry parents.
        auto const fold_error = folded_surface_error(local);
        for (auto divisor : {2U, 4U}) {
            float      error = 0;
            auto const count = simplify(local, local_locks, (group.index_count / (divisor * 3U)) * 3U, coarse, error);
            if (count < 3 || count > previous * 9U / 10U || !std::isfinite(error) || error < 0.F) {
                continue;
            }
            MeshPageReduction reduced;
            reduced.error_m = std::max({page.error(page.fallback_level()), error, fold_error});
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
    // Page demand stays local. The physical mesh also encloses any
    // replacement ranges spanning its siblings.
    mesh->min = page.ancestor_indices ? hierarchy.source->min : page.bounds.min;
    mesh->max = page.ancestor_indices ? hierarchy.source->max : page.bounds.max;
    auto const count = level ? page.reductions.at(level - 1).vertex_count + page.pinned_extra_vertices
                             : page.bounds.vertex_count + page.fine_extra_vertices;
    auto const total = indices.size() + page.ancestor_indices;
    mesh->indices.reserve(total);
    mesh->vertices.reserve(count);
    // One scratch allocation proportional to this page. Index by source
    // vertex ID, preserving first use, duplicate positions and UV seams.
    struct Slot {
        unsigned source = ~0U;
        unsigned local = 0;
    };
    if (count > total)
        throw std::invalid_argument("Mesh page vertex count exceeds its index count.");
    auto const        capacity = std::bit_ceil(std::max<std::size_t>(2, 2ULL * count));
    std::vector<Slot> remap(capacity);
    auto              append = [&](unsigned index) {
        if (index >= hierarchy.source->vertices.size())
            throw std::invalid_argument("Mesh page vertex index exceeds its source.");
        // Multiplicative hashing uses high bits so regular grid strides
        // cannot all collide in the low bits of a power-of-two table.
        auto slot = (std::uint64_t(index) * 0x9e3779b97f4a7c15ULL) >> std::countl_zero(std::uint64_t(capacity - 1));
        while (remap[slot].source != ~0U && remap[slot].source != index)
            slot = (slot + 1) & (capacity - 1);
        auto& entry = remap[slot];
        if (entry.source == ~0U) {
            if (mesh->vertices.size() == count)
                throw std::invalid_argument("Mesh page exceeds its declared vertex count.");
            entry = {index, static_cast<unsigned>(mesh->vertices.size())};
            mesh->vertices.push_back(hierarchy.source->vertices[index]);
        }
        mesh->indices.push_back(entry.local);
    };
    for (auto index : indices)
        append(index);
    if (page.ancestor_indices)
        for (auto index : hierarchy.ancestor_indices)
            append(index);
    if (mesh->vertices.size() != count)
        throw std::invalid_argument("Mesh page vertex count differs from its payload.");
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
