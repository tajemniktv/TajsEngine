#include "engine/renderer/transport/ray_acceleration.h"
#include "engine/core/triangle_intersection.h"
#include "engine/renderer/transport/packed_normal.h"
#include "engine/renderer/transport/packed_tangent.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <ranges>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace tajs::renderer {
namespace {
using namespace DirectX;

constexpr unsigned max_tree_depth = 31U;
constexpr unsigned blas_leaf_size = 4U;
constexpr auto     no_node = std::numeric_limits<std::uint32_t>::max();
constexpr auto     infinity = std::numeric_limits<float>::infinity();

void validate_build_method(scene::RayBuildMethod method) {
    if (method != scene::RayBuildMethod::Median && method != scene::RayBuildMethod::BinnedSah && method != scene::RayBuildMethod::Morton) {
        throw std::invalid_argument("Unknown ray acceleration build method.");
    }
}

RayGeometryTriangle pack_triangle(std::span<assets::MeshVertex const> vertices, std::span<std::uint32_t const> indices,
                                  std::span<XMFLOAT3 const> previous_positions, std::uint32_t index) {
    auto const  triangle = indices.subspan(static_cast<std::size_t>(index) * 3U, 3U);
    auto const& a = vertices[triangle[0U]];
    auto const& b = vertices[triangle[1U]];
    auto const& c = vertices[triangle[2U]];
    return {.a = a.position,
            .source_triangle = index,
            .b = b.position,
            .normal_a = pack_ray_normal(a.normal),
            .c = c.position,
            .normal_b = pack_ray_normal(b.normal),
            .uv0_a = a.uv,
            .uv0_b = b.uv,
            .uv0_c = c.uv,
            .uv1_a = a.uv1,
            .uv1_b = b.uv1,
            .uv1_c = c.uv1,
            .normal_c = pack_ray_normal(c.normal),
            .color_a = a.color,
            .color_b = b.color,
            .color_c = c.color,
            .previous_a = previous_positions.empty() ? a.position : previous_positions[triangle[0U]],
            .previous_b = previous_positions.empty() ? b.position : previous_positions[triangle[1U]],
            .previous_c = previous_positions.empty() ? c.position : previous_positions[triangle[2U]],
            .tangent_a = pack_ray_tangent(a.tangent),
            .tangent_b = pack_ray_tangent(b.tangent),
            .tangent_c = pack_ray_tangent(c.tangent)};
}

constexpr bool leaf(RayBvhNode const& node) { return (node.right_or_count & ray_bvh_leaf_flag) != 0U; }

struct Bounds {
    XMFLOAT3 low{infinity, infinity, infinity};
    XMFLOAT3 high{-infinity, -infinity, -infinity};

    void extend(XMFLOAT3 const& minimum, XMFLOAT3 const& maximum) {
        XMStoreFloat3(&low, XMVectorMin(XMLoadFloat3(&low), XMLoadFloat3(&minimum)));
        XMStoreFloat3(&high, XMVectorMax(XMLoadFloat3(&high), XMLoadFloat3(&maximum)));
    }

    [[nodiscard]] XMFLOAT3 center() const {
        XMFLOAT3 result{};
        XMStoreFloat3(&result, XMLoadFloat3(&low) * 0.5F + XMLoadFloat3(&high) * 0.5F);
        return result;
    }
};

// Subtract in double. Opposite finite float endpoints can have an extent above FLT_MAX.
double half_area(XMFLOAT3 const& low, XMFLOAT3 const& high) {
    double const x = static_cast<double>(high.x) - low.x;
    double const y = static_cast<double>(high.y) - low.y;
    double const z = static_cast<double>(high.z) - low.z;
    return x * y + y * z + z * x;
}

double coordinate(XMFLOAT3 const& point, unsigned axis) { return axis == 0U ? point.x : (axis == 1U ? point.y : point.z); }

struct BuildItem {
    Bounds        bounds;
    XMFLOAT3      center;
    std::uint32_t index;
    std::uint32_t morton = 0U;
};

struct Tree {
    std::vector<RayBvhNode>    nodes;
    std::vector<std::uint32_t> leaf_order;
};

Bounds center_bounds(std::span<BuildItem const> items) {
    Bounds centers;
    for (auto const& item : items) {
        centers.extend(item.center, item.center);
    }
    return centers;
}

std::size_t median_split(std::span<BuildItem> items, Bounds const& centers) {
    auto const extent = [&](unsigned axis) { return coordinate(centers.high, axis) - coordinate(centers.low, axis); };
    auto const axis = std::ranges::max(std::array{0U, 1U, 2U}, {}, extent);
    auto const key = [axis](BuildItem const& item) { return std::pair{coordinate(item.center, axis), item.index}; };
    auto const middle = (items.end() - items.begin()) / 2;
    std::ranges::nth_element(items, items.begin() + middle, {}, key);
    return static_cast<std::size_t>(middle);
}

struct BinMapping {
    unsigned axis;
    unsigned count;
    double   low;
    double   scale;

    BinMapping(Bounds const& centers, unsigned dimension, unsigned bins)
        : axis(dimension), count(bins), low(coordinate(centers.low, axis)) {
        double const extent = coordinate(centers.high, axis) - low;
        scale = extent > 0.0 ? count / extent : 0.0;
    }

    unsigned operator()(BuildItem const& item) const {
        auto const bin = static_cast<unsigned>((coordinate(item.center, axis) - low) * scale);
        return std::min(count - 1U, bin);
    }
};

std::size_t sah_split(std::span<BuildItem> items, Bounds const& centers, std::size_t child_capacity) {
    constexpr unsigned bin_count = 16U;
    struct Bin {
        Bounds   bounds;
        unsigned count = 0;

        void merge(Bin const& other) {
            bounds.extend(other.bounds.low, other.bounds.high);
            count += other.count;
        }

        [[nodiscard]] double cost() const { return count * half_area(bounds.low, bounds.high); }
    };

    double   best_cost = std::numeric_limits<double>::infinity();
    unsigned best_axis = 0U;
    unsigned boundary = 0U;
    for (unsigned axis = 0U; axis < 3U; ++axis) {
        BinMapping const map(centers, axis, bin_count);
        if (map.scale == 0.0) {
            continue;
        }
        std::array<Bin, bin_count> bins{};
        for (auto const& item : items) {
            auto& bin = bins[map(item)];
            bin.bounds.extend(item.bounds.low, item.bounds.high);
            ++bin.count;
        }
        // Compare every boundary using prefix and suffix bounds. Exact ties keep
        // the first axis and boundary, independent of partition iteration order.
        auto suffix = bins;
        for (unsigned i = bin_count - 1U; i > 1U; --i) {
            suffix[i - 1U].merge(suffix[i]);
        }
        Bin left;
        for (unsigned i = 1U; i < bin_count; ++i) {
            left.merge(bins[i - 1U]);
            auto const& right = suffix[i];
            if (!left.count || !right.count || left.count > child_capacity || right.count > child_capacity) {
                continue;
            }
            double const cost = left.cost() + right.cost();
            if (cost < best_cost) {
                best_cost = cost;
                best_axis = axis;
                boundary = i;
            }
        }
    }
    if (!boundary) {
        return median_split(items, centers);
    }
    BinMapping const map(centers, best_axis, bin_count);
    auto const       right = std::ranges::partition(items, [&](BuildItem const& item) { return map(item) < boundary; });
    return static_cast<std::size_t>(right.begin() - items.begin());
}

// Interleave ten bits per coordinate. Only the sort key is quantized.
std::uint32_t spread_bits(std::uint32_t value) {
    value = (value | (value << 16U)) & 0x030000ffU;
    value = (value | (value << 8U)) & 0x0300f00fU;
    value = (value | (value << 4U)) & 0x030c30c3U;
    return (value | (value << 2U)) & 0x09249249U;
}

void order_by_morton(std::span<BuildItem> items) {
    auto const       centers = center_bounds(items);
    BinMapping const x(centers, 0U, 1024U), y(centers, 1U, 1024U), z(centers, 2U, 1024U);
    for (auto& item : items) {
        item.morton = spread_bits(x(item)) | (spread_bits(y(item)) << 1U) | (spread_bits(z(item)) << 2U);
    }
    std::ranges::sort(items, {}, [](BuildItem const& item) { return std::pair{item.morton, item.index}; });
}

std::size_t morton_split(std::span<BuildItem const> items, std::size_t child_capacity) {
    auto const bit = std::bit_floor(items.front().morton ^ items.back().morton);
    if (bit != 0U) {
        auto const right = std::ranges::partition_point(items, [bit](BuildItem const& item) { return (item.morton & bit) == 0U; });
        auto const split = static_cast<std::size_t>(right - items.begin());
        if (split <= child_capacity && items.size() - split <= child_capacity) {
            return split;
        }
    }
    return items.size() / 2U;
}

std::uint32_t build_node(Tree& tree, std::span<BuildItem> items, unsigned depth, unsigned leaf_size, scene::RayBuildMethod method) {
    // Reserve the parent first for strict preorder. Compute bounds bottom-up so
    // Morton construction needs no repeated spatial scans after the sort.
    auto const node_index = static_cast<std::uint32_t>(tree.nodes.size());
    tree.nodes.emplace_back();
    Bounds bounds;
    if (items.size() <= leaf_size) {
        std::ranges::sort(items, {}, &BuildItem::index);
        auto const first = static_cast<std::uint32_t>(tree.leaf_order.size());
        for (auto const& item : items) {
            bounds.extend(item.bounds.low, item.bounds.high);
            tree.leaf_order.push_back(item.index);
        }
        tree.nodes[node_index] = {bounds.low, first, bounds.high, ray_bvh_leaf_flag | static_cast<std::uint32_t>(items.size())};
        return node_index;
    }
    if (depth >= max_tree_depth) {
        throw std::length_error("Ray acceleration tree exceeds the supported traversal depth.");
    }
    // Leave room for balanced subdivision down to bounded leaves on both sides,
    // even when a sequence of spatial splits would overflow the traversal stack.
    auto const  capacity = static_cast<std::size_t>(leaf_size) << (max_tree_depth - depth - 1U);
    std::size_t split;
    if (method == scene::RayBuildMethod::Morton) {
        split = morton_split(items, capacity);
    } else {
        auto const centers = center_bounds(items);
        split = method == scene::RayBuildMethod::BinnedSah ? sah_split(items, centers, capacity) : median_split(items, centers);
    }
    auto const left = build_node(tree, items.first(split), depth + 1U, leaf_size, method);
    auto const right = build_node(tree, items.subspan(split), depth + 1U, leaf_size, method);
    bounds.extend(tree.nodes[left].minimum, tree.nodes[left].maximum);
    bounds.extend(tree.nodes[right].minimum, tree.nodes[right].maximum);
    tree.nodes[node_index] = {bounds.low, left, bounds.high, right};
    return node_index;
}

Tree build_tree(std::span<BuildItem> const items, unsigned const leaf_size, scene::RayBuildMethod method) {
    Tree tree;
    if (!items.empty()) {
        if (method == scene::RayBuildMethod::Morton) {
            order_by_morton(items);
        }
        tree.nodes.reserve(leaf_size == 1U ? items.size() * 2U - 1U : items.size() / 2U + 1U);
        tree.leaf_order.reserve(items.size());
        static_cast<void>(build_node(tree, items, 0U, leaf_size, method));
    }
    return tree;
}

// Estimate the relative work of visiting a branch or testing every triangle
// in a leaf. Normalizing by the root area cancels translation and uniform scale.
double node_cost(RayBvhNode const& node) {
    auto const weight = leaf(node) ? node.right_or_count & ~ray_bvh_leaf_flag : 1U;
    return half_area(node.minimum, node.maximum) * weight;
}

double normalized_cost(double total, RayBvhNode const& root) {
    double const area = half_area(root.minimum, root.maximum);
    return area > 0.0 ? total / area : 0.0;
}

bool finite(XMFLOAT3 const value) { return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z); }

bool finite(XMFLOAT4X4 const& matrix) {
    return std::ranges::all_of(
        matrix.m, [](auto const& row) { return std::ranges::all_of(row, [](float const value) { return std::isfinite(value); }); });
}

bool same_transform(XMFLOAT4X4 const& left, XMFLOAT4X4 const& right) {
    return std::ranges::equal(left.m, right.m, [](auto const& a, auto const& b) { return std::ranges::equal(a, b); });
}

struct PreparedInstance {
    RayGpuInstance record;
    Bounds         bounds;
};

PreparedInstance prepare_instance(RayInstanceInput const& input, std::uint32_t const blas_root) {
    auto const& matrix = input.local_to_world;
    if (!finite(matrix) || matrix._14 != 0.0F || matrix._24 != 0.0F || matrix._34 != 0.0F || matrix._44 != 1.0F) {
        throw std::invalid_argument("A ray instance requires a finite affine transform.");
    }
    auto const  transform = XMLoadFloat4x4(&matrix);
    XMVECTOR    determinant{};
    auto const  inverse = XMMatrixInverse(&determinant, transform);
    float const determinant_value = XMVectorGetX(determinant);

    PreparedInstance result{};
    XMStoreFloat4x4(&result.record.world_to_local, inverse);
    if (!std::isfinite(determinant_value) || determinant_value == 0.0F || !finite(result.record.world_to_local)) {
        throw std::invalid_argument("A ray instance requires an invertible transform.");
    }
    result.record.blas_root = blas_root;
    result.record.orientation_sign = determinant_value > 0.0F ? 1 : -1;
    result.record.casts_shadows = input.casts_shadows ? 1U : 0U;
    result.record.deformed = input.deformed ? 1U : 0U;
    auto const& root = input.blas->nodes().front();
    for (unsigned corner = 0U; corner < 8U; ++corner) {
        auto const local =
            XMVectorSet((corner & 1U) != 0U ? root.maximum.x : root.minimum.x, (corner & 2U) != 0U ? root.maximum.y : root.minimum.y,
                        (corner & 4U) != 0U ? root.maximum.z : root.minimum.z, 1.0F);
        XMFLOAT3 world{};
        XMStoreFloat3(&world, XMVector3Transform(local, transform));
        if (!finite(world)) {
            throw std::invalid_argument("A ray instance exceeds the finite world bounds.");
        }
        result.bounds.extend(world, world);
    }
    auto const expand = [](float const value, float const direction) {
        float const next = std::nextafter(value, direction);
        return std::isfinite(next) ? next : value;
    };
    auto& low = result.bounds.low;
    auto& high = result.bounds.high;
    low = {expand(low.x, -infinity), expand(low.y, -infinity), expand(low.z, -infinity)};
    high = {expand(high.x, infinity), expand(high.y, infinity), expand(high.z, infinity)};
    return result;
}

RayBvhNode offset_blas_node(RayBvhNode node, std::uint32_t node_base, std::uint32_t triangle_base) {
    if (leaf(node)) {
        node.left_or_first += triangle_base;
    } else {
        node.left_or_first += node_base;
        node.right_or_count += node_base;
    }
    return node;
}

void set_bounds(RayBvhNode& node, Bounds const& bounds) {
    node.minimum = bounds.low;
    node.maximum = bounds.high;
}

RayQuery local_ray(RayQuery const& world, XMFLOAT4X4 const& inverse) {
    auto const matrix = XMLoadFloat4x4(&inverse);
    auto       result = world;
    XMStoreFloat3(&result.origin, XMVector3Transform(XMLoadFloat3(&world.origin), matrix));
    // Keep direction unnormalized so the world and local rays share t.
    XMStoreFloat3(&result.direction, XMVector3TransformNormal(XMLoadFloat3(&world.direction), matrix));
    return result;
}

// Match ray-query.slang on shared edges. Triangle slack is dimensionless
// and never extends the segment past either endpoint.
constexpr float barycentric_tolerance = 1.e-6F;
constexpr float slab_margin = 2.F * barycentric_tolerance;

inline bool overlaps_slabs(float minimum, float maximum, float& entry) {
    if (std::isfinite(entry)) {
        entry = std::max(minimum, entry - std::abs(entry) * slab_margin);
    }
    return entry <= maximum + std::abs(maximum) * slab_margin;
}

bool intersect_bounds(RayQuery const& ray, RayBvhNode const& node, float maximum, float& entry) {
    std::array const origins{ray.origin.x, ray.origin.y, ray.origin.z};
    std::array const directions{ray.direction.x, ray.direction.y, ray.direction.z};
    std::array const minima{node.minimum.x, node.minimum.y, node.minimum.z};
    std::array const maxima{node.maximum.x, node.maximum.y, node.maximum.z};
    entry = ray.minimum;
    for (unsigned axis = 0U; axis < 3U; ++axis) {
        if (directions[axis] == 0.0F) {
            auto const margin = (maxima[axis] - minima[axis]) * slab_margin;
            if (origins[axis] < minima[axis] - margin || origins[axis] > maxima[axis] + margin) {
                return false;
            }
            continue;
        }
        float const a = (minima[axis] - origins[axis]) / directions[axis];
        float const b = (maxima[axis] - origins[axis]) / directions[axis];
        entry = std::max(entry, std::min(a, b));
        maximum = std::min(maximum, std::max(a, b));
    }
    return overlaps_slabs(ray.minimum, maximum, entry);
}

// Compute once per coordinate space. Parallel axes need the conservative
// edge test above. Divide directly for extreme directions to avoid
// overflow or subnormal reciprocals.
struct SlabRay {
    RayQuery const& ray;
    XMVECTOR        origin;
    XMVECTOR        inverse;
    bool            regular;

    explicit SlabRay(RayQuery const& query) : ray(query), origin(XMLoadFloat3(&query.origin)) {
        auto const     direction = XMVectorSetW(XMLoadFloat3(&query.direction), 1.F);
        auto const     magnitude = XMVectorAbs(direction);
        constexpr auto smallest = std::numeric_limits<float>::min();
        regular = XMVector3GreaterOrEqual(magnitude, XMVectorReplicate(smallest)) &&
                  XMVector3LessOrEqual(magnitude, XMVectorReplicate(1.F / smallest));
        inverse = regular ? XMVectorReciprocal(direction) : XMVectorZero();
    }
};

inline bool intersect_bounds(SlabRay const& prepared, RayBvhNode const& node, float maximum, float& entry) {
    auto const& ray = prepared.ray;
    if (!prepared.regular)
        return intersect_bounds(ray, node, maximum, entry);
    auto const low = XMLoadFloat3(&node.minimum);
    auto const high = XMLoadFloat3(&node.maximum);
    auto const a = XMVectorMultiply(XMVectorSubtract(low, prepared.origin), prepared.inverse);
    auto const b = XMVectorMultiply(XMVectorSubtract(high, prepared.origin), prepared.inverse);
    auto const near_t = XMVectorMin(a, b);
    auto const far_t = XMVectorMax(a, b);
    entry = std::max(std::max(ray.minimum, XMVectorGetX(near_t)), std::max(XMVectorGetY(near_t), XMVectorGetZ(near_t)));
    maximum = std::min(std::min(maximum, XMVectorGetX(far_t)), std::min(XMVectorGetY(far_t), XMVectorGetZ(far_t)));
    return overlaps_slabs(ray.minimum, maximum, entry);
}

template <class VisitLeaf>
bool walk(std::span<RayBvhNode const> const nodes, std::uint32_t root, RayQuery const& ray, float const& maximum, VisitLeaf visit_leaf) {
    struct Work {
        std::uint32_t node;
        float         entry;
    };
    float entry = 0.0F;
    if (!intersect_bounds(ray, nodes[root], maximum, entry)) {
        return false;
    }
    if (leaf(nodes[root])) {
        return visit_leaf(nodes[root].left_or_first, nodes[root].right_or_count & ~ray_bvh_leaf_flag);
    }
    SlabRay const                         prepared(ray);
    std::array<Work, max_tree_depth + 1U> stack{};
    std::size_t                           pending = 1U;
    stack[0U] = {root, entry};
    while (pending != 0U) {
        auto const work = stack[--pending];
        if (work.entry > maximum) {
            continue;
        }
        auto const& node = nodes[work.node];
        if (leaf(node)) {
            if (visit_leaf(node.left_or_first, node.right_or_count & ~ray_bvh_leaf_flag)) {
                return true;
            }
            continue;
        }
        auto const left = node.left_or_first;
        auto const right = node.right_or_count;
        float      left_entry = 0.0F;
        float      right_entry = 0.0F;
        bool const intersects_left = intersect_bounds(prepared, nodes[left], maximum, left_entry);
        if (bool const intersects_right = intersect_bounds(prepared, nodes[right], maximum, right_entry);
            intersects_left && intersects_right) {
            bool const first_left = left_entry <= right_entry;
            stack[pending++] = first_left ? Work{right, right_entry} : Work{left, left_entry};
            stack[pending++] = first_left ? Work{left, left_entry} : Work{right, right_entry};
        } else if (intersects_left) {
            stack[pending++] = {left, left_entry};
        } else if (intersects_right) {
            stack[pending++] = {right, right_entry};
        }
    }
    return false;
}
} // namespace

std::shared_ptr<RayBlas const> build_ray_blas(std::span<assets::MeshVertex const> const vertices,
                                              std::span<std::uint32_t const> const      indices,
                                              std::span<XMFLOAT3 const> const previous_positions, scene::RayBuildMethod const method) {
    auto source = std::make_shared<assets::MeshAsset>();
    source->vertices.assign(vertices.begin(), vertices.end());
    source->indices.assign(indices.begin(), indices.end());
    source->previous_positions.assign(previous_positions.begin(), previous_positions.end());
    source->deformation_active = !previous_positions.empty();
    source->previous_pose_valid = !previous_positions.empty();
    return build_ray_blas(std::move(source), method);
}

std::shared_ptr<RayBlas const> build_ray_blas(std::shared_ptr<assets::MeshAsset const> source, scene::RayBuildMethod const method) {
    validate_build_method(method);
    if (!source || source->topology != assets::MeshTopology::Triangles || source->indices.empty() || source->indices.size() % 3U != 0U) {
        throw std::invalid_argument("A ray mesh requires a nonempty triangle index stream.");
    }
    auto const& vertices = source->vertices;
    auto const& indices = source->indices;
    auto const  previous_positions =
        source->deformation_active && source->previous_pose_valid ? std::span(source->previous_positions) : std::span<XMFLOAT3 const>{};
    if (!previous_positions.empty() && (previous_positions.size() != vertices.size() ||
                                        !std::ranges::all_of(previous_positions, [](auto const& value) { return finite(value); }))) {
        throw std::invalid_argument("Ray motion requires one finite previous position per mesh vertex.");
    }
    auto const triangle_count = indices.size() / 3U;
    if (triangle_count >= ray_bvh_leaf_flag / 2U) {
        throw std::length_error("The triangle stream exceeds the ray acceleration index range.");
    }
    std::vector<BuildItem> items;
    items.reserve(triangle_count);
    for (std::size_t index = 0U; index < triangle_count; ++index) {
        Bounds bounds;
        for (std::size_t corner = 0U; corner < 3U; ++corner) {
            auto const vertex = indices[index * 3U + corner];
            if (vertex >= vertices.size() || !finite(vertices[vertex].position)) {
                throw std::invalid_argument("A ray mesh references an invalid vertex.");
            }
            auto const position = vertices[vertex].position;
            bounds.extend(position, position);
        }
        items.push_back({.bounds = bounds, .center = bounds.center(), .index = static_cast<std::uint32_t>(index)});
    }

    auto tree = build_tree(items, blas_leaf_size, method);
    auto result = std::make_shared<RayBlas>();
    result->build_method_ = method;
    result->nodes_ = std::move(tree.nodes);
    result->leaf_order_ = std::move(tree.leaf_order);
    result->has_previous_pose_ = !previous_positions.empty();
    result->source_ = std::move(source);
    return result;
}

RayGeometryTriangle RayBlas::triangle(std::size_t index) const {
    auto const previous = has_previous_pose_ ? std::span(source_->previous_positions) : std::span<XMFLOAT3 const>{};
    return pack_triangle(source_->vertices, source_->indices, previous, leaf_order_[index]);
}

std::array<XMFLOAT3, 3> RayBlas::positions(std::size_t index) const {
    auto const first = static_cast<std::size_t>(leaf_order_[index]) * 3U;
    return {source_->vertices[source_->indices[first]].position, source_->vertices[source_->indices[first + 1U]].position,
            source_->vertices[source_->indices[first + 2U]].position};
}

std::shared_ptr<RayBlas const> RayBlas::try_refit(assets::MeshAsset const& pose) const {
    return try_refit(std::make_shared<assets::MeshAsset const>(pose));
}

std::shared_ptr<RayBlas const> RayBlas::try_refit(std::shared_ptr<assets::MeshAsset const> source) const {
    if (!source) {
        return {};
    }
    auto const& pose = *source;
    auto const  previous = pose.previous_pose_source.lock();
    if (!previous || !pose.deformation_active || !pose.previous_pose_valid || refits_ >= max_refits || nodes_.empty() ||
        pose.topology != assets::MeshTopology::Triangles || previous->topology != pose.topology ||
        pose.vertices.size() != previous->vertices.size() || pose.previous_positions.size() != pose.vertices.size() ||
        pose.indices.size() != triangle_count() * 3U || previous->indices != pose.indices) {
        return {};
    }
    if (!std::ranges::all_of(pose.previous_positions, [](auto point) { return finite(point); }) ||
        !std::ranges::all_of(pose.indices,
                             [&](auto index) { return index < pose.vertices.size() && finite(pose.vertices[index].position); })) {
        throw std::invalid_argument("Invalid vertices for a ray mesh refit.");
    }

    // Keep leaf ownership and source triangle IDs with the immutable posed source.
    auto result = std::make_shared<RayBlas>();
    result->build_method_ = build_method_;
    result->refits_ = refits_ + 1U;
    result->nodes_ = nodes_;
    result->source_ = std::move(source);
    result->leaf_order_ = leaf_order_;
    result->has_previous_pose_ = true;
    // Measure against the last full build, even after several small deformations.
    // Delay the baseline calculation until the first refit so static meshes skip it.
    double original_total = 0.0;
    double refitted_total = 0.0;
    // The builder emits preorder, so reversed iteration completes children first.
    for (auto& node : std::views::reverse(result->nodes_)) {
        if (refits_ == 0U) {
            original_total += node_cost(node);
        }
        Bounds bounds;
        if (leaf(node)) {
            auto const count = node.right_or_count & ~ray_bvh_leaf_flag;
            for (auto index = node.left_or_first; index < node.left_or_first + count; ++index) {
                for (auto const& position : result->positions(index)) {
                    bounds.extend(position, position);
                }
            }
        } else {
            auto const& left = result->nodes_[node.left_or_first];
            auto const& right = result->nodes_[node.right_or_count];
            bounds.extend(left.minimum, left.maximum);
            bounds.extend(right.minimum, right.maximum);
        }
        set_bounds(node, bounds);
        refitted_total += node_cost(node);
    }
    result->original_cost_ = refits_ == 0U ? normalized_cost(original_total, nodes_.front()) : original_cost_;
    // Request a fresh partition when expected work more than doubles, or a
    // previously point/line-shaped root first acquires positive surface area.
    if (nodes_.size() > 1U && normalized_cost(refitted_total, result->nodes_.front()) > 2.0 * result->original_cost_) {
        return {};
    }
    return result;
}

unsigned PackedRayGeometry::first_triangle(unsigned slot) const { return first_triangles_.at(slot); }

RayGeometryTriangle PackedRayGeometry::triangle(std::size_t index) const {
    auto const end = std::ranges::upper_bound(first_triangles_, index);
    auto const slot = static_cast<std::size_t>(end - first_triangles_.begin() - 1);
    return meshes_[slot]->triangle(index - first_triangles_[slot]);
}

PackedRayGeometry::PackedRayGeometry(PackedRayGeometry const& source, std::span<Replacement const> replacements)
    : PackedRayGeometry(source) {
    for (auto const& [slot, replacement] : replacements) {
        auto& old = meshes_.at(slot);
        if (!replacement || contains(*replacement) || old->nodes().size() != replacement->nodes().size() ||
            old->triangle_count() != replacement->triangle_count())
            throw std::invalid_argument("A rigid atlas edit requires a unique, same-capacity replacement.");
        auto const node_base = root(*old);
        auto const triangle_base = first_triangle(slot);
        roots_.erase(old.get());
        roots_.emplace(replacement.get(), MeshRoot{node_base, slot});
        old = replacement;
        auto index = node_base;
        for (auto node : old->nodes()) {
            nodes_[index++] = offset_blas_node(node, node_base, triangle_base);
        }
    }
}

PackedRayGeometry::PackedRayGeometry(std::span<std::shared_ptr<RayBlas const> const> meshes) {
    for (auto const& mesh : meshes) {
        if (!mesh || mesh->nodes().empty()) {
            throw std::invalid_argument("Packed ray geometry requires a mesh BLAS.");
        }
        auto const node_base = static_cast<std::uint32_t>(nodes_.size());
        auto const triangle_base = static_cast<std::uint32_t>(triangle_count_);
        if (roots_.try_emplace(mesh.get(), MeshRoot{node_base, static_cast<std::uint32_t>(meshes_.size())}).second) {
            if (mesh->nodes().size() >= ray_bvh_leaf_flag - nodes_.size() ||
                mesh->triangle_count() >= ray_bvh_leaf_flag - triangle_count_) {
                throw std::length_error("The packed mesh BLAS streams exceed the ray acceleration index range.");
            }
            meshes_.push_back(mesh);
            first_triangles_.push_back(triangle_base);
            for (auto node : mesh->nodes()) {
                nodes_.push_back(offset_blas_node(node, node_base, triangle_base));
            }
            triangle_count_ += mesh->triangle_count();
        }
    }
}

void RayAcceleration::swap_instance_rows(RayAcceleration& other) noexcept {
    sources_.swap(other.sources_);
    instances_.swap(other.instances_);
    tlas_leaves_.swap(other.tlas_leaves_);
}

RayAcceleration::Transaction::~Transaction() {
    if (!target_ || !started_)
        return;
    if (rows_only_) {
        target_->swap_instance_rows(*replaced_);
    } else if (replaced_) {
        *target_ = std::move(*replaced_);
        return;
    }
    target_->geometry_ = std::move(geometry_);
    target_->poses_ = std::move(poses_);
    for (auto& row : rows_) {
        target_->sources_[row.index] = std::move(row.source);
        target_->instances_[row.index] = row.record;
    }
    for (auto const& [index, root] : roots_)
        target_->instances_[index].blas_root = root;
    for (auto const& node : nodes_) {
        target_->tlas_nodes_[node.index] = node.node;
        target_->tlas_info_[node.index].subtree_cost = node.cost;
    }
}

RayAccelerationUpdate RayAcceleration::set_instances(std::span<RayInstanceInput const>        inputs,
                                                     std::shared_ptr<PackedRayGeometry const> geometry,
                                                     std::shared_ptr<PackedRayGeometry const> poses, scene::RayBuildMethod tlas_method,
                                                     float rebuild_ratio, Transaction* transaction) {
    if (transaction) {
        if (!transaction->owns(this) || transaction->started_)
            throw std::logic_error("Invalid ray acceleration transaction.");
        transaction->geometry_ = geometry_;
        transaction->poses_ = poses_;
        transaction->started_ = true;
    }
    validate_build_method(tlas_method);
    if (!std::isfinite(rebuild_ratio) || (rebuild_ratio != 0.F && rebuild_ratio < 1.F)) {
        throw std::invalid_argument("A TLAS rebuild ratio must be zero or a finite value of at least one.");
    }
    if (inputs.size() >= ray_bvh_leaf_flag / 2U) {
        throw std::length_error("The instance stream exceeds the ray acceleration index range.");
    }
    if (inputs.empty() && !geometry && !poses && !sources_.empty()) {
        // Releasing the last reader clears the tree without building a new
        // one. The transaction still owns the old state until commit.
        bool const had_geometry = geometry_ || poses_;
        if (transaction)
            transaction->replaced_.emplace(std::move(*this));
        *this = RayAcceleration{};
        tlas_method_ = tlas_method;
        return {.blas_changed = had_geometry, .instances_changed = true};
    }
    // Leaves address physical material rows. A camera cut may resize a suffix
    // with no BLAS, but moving even one active row invalidates those addresses.
    auto const previous = std::span<RayInstanceInput const>(sources_);
    auto const common = std::min(inputs.size(), previous.size());
    bool const resized = inputs.size() != previous.size();
    auto const tail = (inputs.size() > previous.size() ? inputs : previous).subspan(common);
    bool const topology_changed =
        (resized && (tlas_nodes_.empty() || std::ranges::any_of(tail, [](auto const& row) { return row.blas != nullptr; }))) ||
        !std::ranges::equal(inputs.first(common), previous.first(common),
                            [](auto const& a, auto const& b) { return a.blas == b.blas && a.key == b.key && a.deformed == b.deformed; });
    // Standalone CPU queries build their own immutable atlases. GPU publications
    // provide both, so they never copy static geometry when only a pose changes.
    if (!geometry && !poses) {
        if (!topology_changed) {
            geometry = geometry_;
            poses = poses_;
        } else {
            auto const pack = [&](bool deformed, std::shared_ptr<PackedRayGeometry const> current) {
                std::unordered_set<RayBlas const*>          referenced;
                std::vector<std::shared_ptr<RayBlas const>> meshes;
                for (auto const& input : inputs) {
                    if (input.blas && input.deformed == deformed && referenced.insert(input.blas.get()).second) {
                        meshes.push_back(input.blas);
                    }
                }
                if (meshes.empty()) {
                    return std::shared_ptr<PackedRayGeometry const>{};
                }
                bool const same = current && current->meshes().size() == meshes.size() &&
                                  std::ranges::all_of(meshes, [&](auto const& mesh) { return current->contains(*mesh); });
                return same ? current : std::make_shared<PackedRayGeometry const>(meshes);
            };
            geometry = pack(false, geometry_);
            poses = pack(true, poses_);
        }
    }
    bool const geometry_changed = geometry != geometry_ || poses != poses_;
    auto const atlas = [&](RayInstanceInput const& input) { return input.deformed ? poses.get() : geometry.get(); };
    if ((topology_changed || geometry_changed) && !std::ranges::all_of(inputs, [&](auto const& input) {
            return !input.blas || (atlas(input) && atlas(input)->contains(*input.blas));
        })) {
        throw std::invalid_argument("A ray instance references a mesh outside the packed geometry.");
    }
    // A replacement pose needs fresh atlas offsets even when the same TLAS leaves
    // can be kept. Rebuild the TLAS with any periodic full mesh rebuild.
    bool const refittable = !topology_changed || std::ranges::equal(inputs, sources_, [](auto const& next, auto const& prior) {
        return next.key == prior.key && (next.blas == prior.blas || (next.key && prior.blas && next.blas && next.blas->refit_count() != 0));
    });
    bool       quality_rebuilt = false;
    if (refittable && tlas_method == tlas_method_) {
        struct Change {
            std::size_t      instance;
            PreparedInstance prepared;
        };
        std::vector<Change>      changes;
        std::vector<std::size_t> shadow_changes;
        for (std::size_t index = 0U; index < common; ++index) {
            if (!inputs[index].blas)
                continue;
            if (inputs[index].blas != sources_[index].blas || inputs[index].deformed != sources_[index].deformed ||
                !same_transform(inputs[index].local_to_world, sources_[index].local_to_world)) {
                changes.push_back(
                    {.instance = index, .prepared = prepare_instance(inputs[index], atlas(inputs[index])->root(*inputs[index].blas))});
            }
            if (inputs[index].casts_shadows != sources_[index].casts_shadows) {
                shadow_changes.push_back(index);
            }
        }
        auto const publish_instance_fields = [&] {
            if (geometry_changed) {
                for (std::size_t index = 0U; index < inputs.size(); ++index) {
                    if (inputs[index].blas) {
                        auto const root = atlas(inputs[index])->root(*inputs[index].blas);
                        if (transaction && !resized && root != instances_[index].blas_root) {
                            transaction->roots_.emplace_back(index, instances_[index].blas_root);
                        }
                        instances_[index].blas_root = root;
                    }
                }
                geometry_ = std::move(geometry);
                poses_ = std::move(poses);
            }
            for (auto const index : shadow_changes) {
                sources_[index].casts_shadows = inputs[index].casts_shadows;
                instances_[index].casts_shadows = inputs[index].casts_shadows ? 1U : 0U;
            }
        };
        // Stage just the dirty paths. Validate the reverse mapping on lookup so
        // old slots never require clearing, even if a rebuild or allocation fails.
        struct PendingNode {
            std::uint32_t index;
            RayBvhNode    node;
            double        subtree_cost;
        };
        std::vector<PendingNode>   pending;
        std::vector<std::uint32_t> parents;
        auto const                 staged = [&](std::uint32_t index) {
            auto const slot = tlas_info_[index].refit_slot;
            return slot < pending.size() && pending[slot].index == index;
        };
        auto const latest = [&](std::uint32_t index) {
            auto const& info = tlas_info_[index];
            return staged(index) ? pending[info.refit_slot] : PendingNode{index, tlas_nodes_[index], info.subtree_cost};
        };
        auto const stage = [&](std::uint32_t index) -> PendingNode& {
            tlas_info_[index].refit_slot = static_cast<std::uint32_t>(pending.size());
            return pending.emplace_back(PendingNode{index, tlas_nodes_[index], 0.0});
        };
        for (auto const& entry : changes) {
            auto const index = tlas_leaves_[entry.instance];
            auto&      update = stage(index);
            set_bounds(update.node, entry.prepared.bounds);
            update.subtree_cost = node_cost(update.node);
            auto parent = tlas_info_[index].parent;
            while (parent != no_node && !staged(parent)) {
                stage(parent);
                parents.push_back(parent);
                parent = tlas_info_[parent].parent;
            }
        }
        std::ranges::sort(parents, std::greater{});
        // Children precede their parents in reverse preorder. Recomputing each
        // sum from its two children avoids accumulating area deltas over time.
        for (auto const index : parents) {
            auto&      update = pending[tlas_info_[index].refit_slot];
            auto const left = latest(update.node.left_or_first);
            auto const right = latest(update.node.right_or_count);
            Bounds     bounds{.low = left.node.minimum, .high = left.node.maximum};
            bounds.extend(right.node.minimum, right.node.maximum);
            set_bounds(update.node, bounds);
            update.subtree_cost = node_cost(update.node) + left.subtree_cost + right.subtree_cost;
        }
        if (rebuild_ratio > 0.F && tlas_nodes_.size() > 1U) {
            auto const root = latest(0U);
            quality_rebuilt = normalized_cost(root.subtree_cost, root.node) > rebuild_ratio * tlas_build_cost_;
        }
        if (!quality_rebuilt) {
            if (transaction) {
                transaction->nodes_.reserve(pending.size());
                for (auto const& update : pending) {
                    auto const index = update.index;
                    transaction->nodes_.push_back({index, tlas_nodes_[index], tlas_info_[index].subtree_cost});
                }
            }
            if (resized) {
                RayAcceleration next;
                next.sources_.assign(inputs.begin(), inputs.end());
                next.instances_.resize(inputs.size());
                next.tlas_leaves_.resize(inputs.size(), no_node);
                std::copy_n(instances_.begin(), common, next.instances_.begin());
                std::copy_n(tlas_leaves_.begin(), common, next.tlas_leaves_.begin());
                swap_instance_rows(next);
                if (transaction) {
                    transaction->replaced_.emplace(std::move(next));
                    transaction->rows_only_ = true;
                }
            } else if (transaction) {
                transaction->rows_.reserve(changes.size() + shadow_changes.size());
                auto const save = [&](std::size_t index) { transaction->rows_.push_back({index, sources_[index], instances_[index]}); };
                for (auto const& entry : changes)
                    save(entry.instance);
                for (auto const index : shadow_changes)
                    save(index);
            }
            for (auto const& update : pending) {
                tlas_nodes_[update.index] = update.node;
                tlas_info_[update.index].subtree_cost = update.subtree_cost;
            }
            for (auto const& entry : changes) {
                instances_[entry.instance] = entry.prepared.record;
                sources_[entry.instance] = inputs[entry.instance];
            }
            publish_instance_fields();
            return {.blas_changed = geometry_changed,
                    .tlas_refitted = !changes.empty(),
                    .instances_changed = resized || geometry_changed || !changes.empty() || !shadow_changes.empty()};
        }
    }

    std::vector<RayGpuInstance> next_instances(inputs.size());
    std::vector<BuildItem>      items;
    items.reserve(inputs.size());
    for (std::size_t index = 0U; index < inputs.size(); ++index) {
        if (!inputs[index].blas)
            continue;
        auto const prepared = prepare_instance(inputs[index], atlas(inputs[index])->root(*inputs[index].blas));
        next_instances[index] = prepared.record;
        items.push_back({.bounds = prepared.bounds, .center = prepared.bounds.center(), .index = static_cast<std::uint32_t>(index)});
    }
    auto                       tree = build_tree(items, 1U, tlas_method);
    std::vector<TlasNodeInfo>  next_info(tree.nodes.size());
    std::vector<std::uint32_t> next_leaves(inputs.size(), no_node);
    for (auto remaining = tree.nodes.size(); remaining != 0U; --remaining) {
        auto const index = static_cast<std::uint32_t>(remaining - 1U);
        auto&      node = tree.nodes[index];
        auto&      info = next_info[index];
        info.subtree_cost = node_cost(node);
        if (leaf(node)) {
            node.left_or_first = tree.leaf_order[node.left_or_first];
            next_leaves[node.left_or_first] = index;
        } else {
            auto& left = next_info[node.left_or_first];
            auto& right = next_info[node.right_or_count];
            left.parent = right.parent = index;
            info.subtree_cost = info.subtree_cost + left.subtree_cost + right.subtree_cost;
        }
    }
    std::vector next_sources(inputs.begin(), inputs.end());
    if (transaction)
        transaction->replaced_.emplace(std::move(*this));
    geometry_ = std::move(geometry);
    poses_ = std::move(poses);
    sources_ = std::move(next_sources);
    instances_ = std::move(next_instances);
    tlas_nodes_ = std::move(tree.nodes);
    tlas_info_ = std::move(next_info);
    tlas_leaves_ = std::move(next_leaves);
    tlas_method_ = tlas_method;
    tlas_build_cost_ = tlas_nodes_.empty() ? 0.0 : normalized_cost(tlas_info_.front().subtree_cost, tlas_nodes_.front());
    return {.blas_changed = geometry_changed, .tlas_rebuilt = true, .instances_changed = true, .quality_rebuilt = quality_rebuilt};
}

bool RayQuery::may_intersect(XMFLOAT3 const minimum_corner, XMFLOAT3 const maximum_corner) const {
    if (!finite(minimum_corner) || !finite(maximum_corner) || minimum_corner.x > maximum_corner.x || minimum_corner.y > maximum_corner.y ||
        minimum_corner.z > maximum_corner.z) {
        return true;
    }
    float entry{};
    return intersect_bounds(*this, {minimum_corner, 0, maximum_corner, 0}, maximum, entry);
}

std::optional<RayHit> RayAcceleration::trace(RayQuery const& ray, bool const first_hit, HitFilter const* accept) const {
    if (tlas_nodes_.empty() || !finite(ray.origin) || !finite(ray.direction) ||
        (ray.direction.x == 0.0F && ray.direction.y == 0.0F && ray.direction.z == 0.0F) || !std::isfinite(ray.minimum) ||
        std::isnan(ray.maximum) || ray.minimum > ray.maximum) {
        return std::nullopt;
    }
    auto                  maximum = ray.maximum;
    std::optional<RayHit> hit;
    std::uint32_t         hit_source_triangle = 0;
    static_cast<void>(walk(tlas_nodes_, 0U, ray, maximum, [&](std::uint32_t const instance_index, std::uint32_t) {
        auto const& instance = instances_[instance_index];
        auto const  local = local_ray(ray, instance.world_to_local);
        auto const& blas = *sources_[instance_index].blas;
        auto const  triangle_base = atlas(instance.deformed != 0U)->first_triangle(blas);
        return walk(blas.nodes(), 0U, local, maximum, [&](std::uint32_t const first, std::uint32_t const count) {
            for (std::uint32_t index = first; index < first + count; ++index) {
                auto const [a, b, c] = blas.positions(index);
                auto const intersection =
                    geometry::intersect_triangle(local.origin, local.direction, a, b, c, local.minimum, maximum, barycentric_tolerance);
                if (!intersection) {
                    continue;
                }
                RayHit const candidate{instance_index, triangle_base + index, intersection->distance, intersection->barycentrics,
                                       intersection->front_face};
                if (!accept || (*accept)(candidate)) {
                    // Packed order changes with the builder and atlas. Match the
                    // shader's exact-distance tie rule using stable source IDs.
                    auto const source_triangle = blas.source_triangles()[index];
                    if (hit && candidate.distance == hit->distance &&
                        std::pair{instance_index, source_triangle} >= std::pair{hit->instance, hit_source_triangle}) {
                        continue;
                    }
                    hit = candidate;
                    hit_source_triangle = source_triangle;
                    maximum = candidate.distance;
                    if (first_hit) {
                        return true;
                    }
                }
            }
            return false;
        });
    }));
    return hit;
}

std::optional<RayHit> RayAcceleration::trace_nearest(RayQuery const& ray) const { return trace(ray, false); }

bool RayAcceleration::trace_any(RayQuery const& ray) const { return trace(ray, true).has_value(); }

bool RayAcceleration::trace_any(RayQuery const& ray, HitFilter const& accept) const {
    return trace(ray, true, accept ? &accept : nullptr).has_value();
}
} // namespace tajs::renderer
