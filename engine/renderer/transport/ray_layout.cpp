#include "engine/renderer/transport/ray_layout.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <numeric>
#include <limits>
#include <ranges>
#include <stdexcept>

namespace tajs::renderer {
namespace {
// Packed indices are smaller than 2^31. ray-query.slang tests this bit in
// the root's left word. The leaf flag remains in the right word.
constexpr std::uint32_t alternate_root = 0x8000'0000U;
constexpr std::uint32_t compressed_width = 8U;

bool leaf(RayBvhNode const& node) { return (node.right_or_count & ray_bvh_leaf_flag) != 0; }

void collect_children(std::span<RayBvhNode const> binary, std::uint32_t index, unsigned levels, std::span<std::uint32_t> children,
                      std::uint32_t& count) {
    auto const& node = binary[index];
    if (levels == 0 || leaf(node)) {
        children[count++] = index;
        return;
    }
    collect_children(binary, node.left_or_first, levels - 1U, children, count);
    collect_children(binary, node.right_or_count, levels - 1U, children, count);
}

void link_escapes(std::span<RayBvhNode> nodes, std::uint32_t index, std::uint32_t escape) {
    auto& node = nodes[index];
    if (leaf(node)) {
        return;
    }
    // Binary preorder makes index + 1 the first child and the successor
    // of every leaf. Only a rejected internal node needs an explicit link.
    auto const right = node.right_or_count;
    node.left_or_first = escape;
    node.right_or_count = 0;
    link_escapes(nodes, index + 1, right);
    link_escapes(nodes, right, escape);
}

void write_wide(std::span<RayBvhNode const> binary, std::span<RayBvhNode> wide, std::uint32_t source, std::uint32_t destination,
                std::uint32_t& next) {
    auto& node = wide[destination];
    node = binary[source];
    if (leaf(node)) {
        return;
    }

    // Collapse two binary levels. Reserve siblings together before recursing.
    // Every output node corresponds to a distinct input node, so even a
    // two-leaf mesh fits inside its original allocation.
    std::array<std::uint32_t, 4> children{};
    std::uint32_t                count = 0;
    collect_children(binary, source, 2U, children, count);
    node.left_or_first = next;
    node.right_or_count = count;
    next += count;
    for (std::uint32_t i = 0; i < count; ++i) {
        write_wide(binary, wide, children[i], node.left_or_first + i, next);
    }
}

// Three structured-buffer slots per group. ray-query.slang reads the first
// two for bounds and the last for the selected child's absolute reference.
struct CompressedGroup {
    std::array<float, 3>                        origin;
    std::uint32_t                               header; // Three biased FP32 scale exponents, then child count.
    std::array<std::array<std::uint32_t, 4>, 3> planes; // Per axis: low 0-3, low 4-7, high 0-3, high 4-7.
    std::array<std::uint32_t, compressed_width> references;
};
constexpr std::uint32_t group_slots = 3U;
using GroupSlots = std::array<RayBvhNode, group_slots>;
static_assert(sizeof(CompressedGroup) == sizeof(GroupSlots));
static_assert(offsetof(CompressedGroup, header) == 12 && offsetof(CompressedGroup, planes) == 16 &&
              offsetof(CompressedGroup, references) == 64);

bool compressed_range(RayBlas const& mesh, bool compact = false) {
    // Keep every nonzero coordinate, difference and quantization step normal,
    // including cancellation of nearby FP32 values. Extreme data stays binary.
    auto safe = [](float value) {
        auto const magnitude = std::bit_cast<std::uint32_t>(value) & 0x7fff'ffffU;
        return magnitude == 0U || (magnitude >= (47U << 23U) && magnitude <= (207U << 23U)); // [2^-80, 2^80]
    };
    // A compact leaf may expose extrema hidden inside a four-triangle leaf.
    if (compact && !std::ranges::all_of(mesh.triangles(), [&](auto const& tri) {
            for (auto p : {tri.a, tri.b, tri.c})
                if (!safe(p.x) || !safe(p.y) || !safe(p.z))
                    return false;
            return true;
        }))
        return false;
    return std::ranges::all_of(mesh.nodes(), [&](RayBvhNode const& node) {
        return safe(node.minimum.x) && safe(node.minimum.y) && safe(node.minimum.z) && safe(node.maximum.x) && safe(node.maximum.y) &&
               safe(node.maximum.z);
    });
}

unsigned group_count(std::span<RayBvhNode const> nodes, unsigned index, unsigned depth) {
    auto const& node = nodes[index];
    if (leaf(node))
        return 0U;
    return unsigned(depth % 3U == 0U) + group_count(nodes, node.left_or_first, depth + 1U) +
           group_count(nodes, node.right_or_count, depth + 1U);
}

std::uint32_t compressed_leaf(RayBvhNode const& child) {
    auto const size = child.right_or_count & ~ray_bvh_leaf_flag;
    if (size == 0 || size > 4 || child.left_or_first >= (1U << 29U))
        return 0U;
    return ray_bvh_leaf_flag | ((size - 1U) << 29U) | child.left_or_first;
}

bool encode_bound(float value, float origin, float scale, bool upper, std::uint32_t& word, unsigned shift) {
    // Test the actual FP32 reconstruction. A large origin can absorb small
    // offsets even in the double precision estimate. Move outward if needed.
    auto const estimate = (static_cast<double>(value) - origin) / scale;
    int        code = static_cast<int>(std::clamp(estimate, 0.0, 255.0));
    for (int attempt = 0; attempt < 2 && code >= 0 && code <= 255; ++attempt) {
        float const decoded = origin + static_cast<float>(code) * scale;
        if (std::isfinite(decoded) && std::fpclassify(decoded) != FP_SUBNORMAL && (upper ? decoded >= value : decoded <= value)) {
            word |= static_cast<std::uint32_t>(code) << shift;
            return true;
        }
        code += upper ? 1 : -1;
    }
    return false;
}

// Match BuildCompressedBvh using integer cell centers so flat axes and
// equal distances preserve the original child order on both builders.
CompressedGroup spatial_slots(CompressedGroup const& group) {
    struct Bytes {
        std::array<float, 3>                         origin;
        std::uint32_t                                header;
        std::array<std::array<unsigned char, 16>, 3> planes;
        std::array<std::uint32_t, 8>                 references;
    };
    auto const src = std::bit_cast<Bytes>(group);
    auto       dst = src;
    unsigned   count = src.header >> 24;

    unsigned remaining = (1U << count) - 1;
    for (unsigned slot = 0; slot < count; ++slot) {
        int      best = 2000;
        unsigned winner = 0;
        for (unsigned j = 0; j < count; ++j) {
            if (!(remaining & (1U << j)))
                continue;
            int score = 0;
            for (unsigned axis = 0; axis < 3; ++axis) {
                int center = src.planes[axis][j] + src.planes[axis][j + 8];
                score += (slot & (4U >> axis)) ? -center : center;
            }
            if (score < best) {
                best = score;
                winner = j;
            }
        }
        remaining &= ~(1U << winner);
        for (unsigned k = 0; k < 6; ++k)
            dst.planes[k / 2][(k % 2) * 8 + slot] = src.planes[k / 2][(k % 2) * 8 + winner];
        dst.references[slot] = src.references[winner];
    }

    return std::bit_cast<CompressedGroup>(dst);
}

bool quantize(CompressedGroup& group, RayBvhNode const& parent, std::span<RayBvhNode const> bounds) {
    auto const count = static_cast<unsigned>(bounds.size());
    group.header = count << 24U;
    group.origin = std::bit_cast<std::array<float, 3>>(parent.minimum);
    auto const maximum = std::bit_cast<std::array<float, 3>>(parent.maximum);
    for (unsigned axis = 0; axis < 3; ++axis) {
        auto const origin = group.origin[axis];
        auto const extent = static_cast<double>(maximum[axis]) - origin;
        // A normal power of two makes each byte * scale exact, including
        // on GPUs that fuse the addition or flush subnormals to zero.
        auto exponent = extent > 0.0 ? std::max(-126, std::ilogb(extent) - 7) : -126;
        if (std::ldexp(255.0, exponent) < extent) {
            ++exponent;
        }
        if (exponent > 120 || std::fpclassify(origin) == FP_SUBNORMAL) {
            return false;
        }
        auto const scale = std::ldexp(1.0F, exponent);
        group.header |= static_cast<std::uint32_t>(exponent + 127) << (axis * 8U);
        auto& planes = group.planes[axis];
        for (std::uint32_t i = 0; i < count; ++i) {
            auto const& child = bounds[i];
            auto const  low = std::bit_cast<std::array<float, 3>>(child.minimum);
            auto const  high = std::bit_cast<std::array<float, 3>>(child.maximum);
            auto const  shift = (i % 4U) * 8U;
            if (!encode_bound(low[axis], origin, scale, false, planes[i / 4U], shift) ||
                !encode_bound(high[axis], origin, scale, true, planes[2U + i / 4U], shift)) {
                return false;
            }
        }
    }
    return true;
}

bool write_compressed(std::span<RayBvhNode const> binary, std::span<RayBvhNode> output, std::uint32_t source, std::uint32_t& next) {
    if (next + group_slots > output.size()) {
        return false;
    }
    auto const destination = next;
    next += group_slots;
    std::array<std::uint32_t, compressed_width> children{};
    std::uint32_t                               count = 0;
    collect_children(binary, source, 3U, children, count);

    CompressedGroup                          group{};
    std::array<RayBvhNode, compressed_width> bounds{};
    for (unsigned i = 0; i < count; ++i)
        bounds[i] = binary[children[i]];
    if (!quantize(group, binary[source], std::span(bounds).first(count)))
        return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        auto const& child = binary[children[i]];
        if (leaf(child)) {
            group.references[i] = compressed_leaf(child);
            if (!group.references[i]) {
                return false;
            }
        } else {
            group.references[i] = next;
            if (!write_compressed(binary, output, children[i], next)) {
                return false;
            }
        }
    }
    auto const slots = std::bit_cast<GroupSlots>(spatial_slots(group));
    std::ranges::copy(slots, output.subspan(destination).begin());
    return true;
}
// TajsBVH uses a binary partition as input, but the GPU's leaf addresses
// index an independent, layout-specific permutation. Jobs on one level are
// consecutive so a group's inner links need only one base and a rank.
struct CompactGroup {
    std::array<float, 3>                   origin;
    unsigned                               header, child_base, triangle_base;
    std::array<unsigned char, 8>           links;
    std::array<std::array<unsigned, 2>, 6> planes;
};
static_assert(sizeof(CompactGroup) == 80 && offsetof(CompactGroup, planes) == 32);

void extend(RayBvhNode& bounds, DirectX::XMFLOAT3 p) {
    auto& lo = bounds.minimum;
    auto& hi = bounds.maximum;
    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
}

template <class TriangleAt> RayBvhNode leaf_bounds(unsigned first, unsigned count, TriangleAt triangle) {
    auto const a = triangle(first).a;
    RayBvhNode result{a, first, a, ray_bvh_leaf_flag | count};
    for (unsigned i = first; i < first + count; ++i) {
        auto const& t = triangle(i);
        extend(result, t.a);
        extend(result, t.b);
        extend(result, t.c);
    }
    return result;
}

bool compact_leaf(RayBvhNode const& node) { return leaf(node) && (node.right_or_count & ~ray_bvh_leaf_flag) <= 3; }

struct Branch {
    RayBvhNode bounds;
    unsigned   source;
};

// Find the least number of groups for each legal frontier width. Among
// equal-size trees minimize summed group surface area. This keeps overflow
// from a four-triangle leaf from routinely costing a whole extra group.
// Only the split decisions survive the recursion, one byte per width.
using Frontier = std::array<unsigned char, 9>;
struct GroupCost {
    unsigned groups = std::numeric_limits<unsigned>::max();
    double   area = 0;
    auto operator<=>(GroupCost const&) const = default;
};
using Costs = std::array<GroupCost, 9>;
Costs plan_groups(std::span<RayBvhNode const> nodes, unsigned index, std::span<Frontier> splits) {
    auto const& n = nodes[index];
    auto&       choice = splits[index];
    Costs       cost{};
    if (compact_leaf(n)) {
        cost[1] = {0, 0};
        choice[1] = 1;
        return cost;
    }
    if (leaf(n)) {
        cost[2] = {0, 0};
    } else {
        auto const left = plan_groups(nodes, n.left_or_first, splits);
        auto const right = plan_groups(nodes, n.right_or_count, splits);
        for (unsigned i = 1; i < 8; ++i) {
            if (left[i].groups == std::numeric_limits<unsigned>::max())
                continue;
            for (unsigned j = 1; i + j <= 8; ++j) {
                if (right[j].groups == std::numeric_limits<unsigned>::max())
                    continue;
                GroupCost const candidate{left[i].groups + right[j].groups, left[i].area + right[j].area};
                if (candidate < cost[i + j]) {
                    cost[i + j] = candidate;
                    choice[i + j] = static_cast<unsigned char>(i);
                }
            }
        }
    }
    auto const best = std::min_element(cost.begin() + 2, cost.end());
    choice[1] = static_cast<unsigned char>(best - cost.begin());
    double const x = double(n.maximum.x) - n.minimum.x, y = double(n.maximum.y) - n.minimum.y, z = double(n.maximum.z) - n.minimum.z;
    cost[1] = {best->groups + 1, best->area + x * y + x * z + y * z};
    return cost;
}

unsigned compact_frontier(PackedRayGeometry const& atlas, unsigned source, std::span<Frontier const> splits,
                          std::array<Branch, 8>& branches) {
    auto const nodes = atlas.nodes();
    unsigned   count = 0;
    auto       emit = [&](auto&& self, unsigned index, unsigned slots) -> void {
        auto const& node = nodes[index];
        if (slots == 1) {
            branches[count++] = {node, index};
        } else if (leaf(node)) {
            auto const get = [&](unsigned i) -> auto const& { return atlas.triangles()[i]; };
            branches[count++] = {leaf_bounds(node.left_or_first, 2, get), 0};
            branches[count++] = {leaf_bounds(node.left_or_first + 2, 2, get), 0};
        } else {
            auto const left = splits[index][slots];
            self(self, node.left_or_first, left);
            self(self, node.right_or_count, slots - left);
        }
    };
    emit(emit, source, splits[source][1]);
    // Assign child centers to signed corners before reserving consecutive
    // addresses. Refit keeps this assignment even when the bounds change.
    for (unsigned dst = 0; dst < count; ++dst) {
        auto score = [&](Branch const& b) {
            auto const& n = b.bounds;
            auto const  sum = [](float a, float b) { return double(a) + b; };
            return ((dst & 4) ? -1 : 1) * sum(n.minimum.x, n.maximum.x) + ((dst & 2) ? -1 : 1) * sum(n.minimum.y, n.maximum.y) +
                   ((dst & 1) ? -1 : 1) * sum(n.minimum.z, n.maximum.z);
        };
        auto begin = branches.begin() + dst;
        std::iter_swap(
            begin, std::min_element(begin, branches.begin() + count, [&](auto const& a, auto const& b) { return score(a) < score(b); }));
    }
    return count;
}

void build_compact(CompressedPartitions& plan, PackedRayGeometry const& atlas) {
    using Mode = CompressedPartitions::Mode;
    struct Source {
        unsigned node, mesh;
    };
    std::vector<Source>   sources;
    std::vector<unsigned> cursors;
    plan.triangle_order.resize(atlas.triangles().size());
    std::iota(plan.triangle_order.begin(), plan.triangle_order.end(), 0U);
    for (auto const& mesh : atlas.meshes()) {
        unsigned const src = atlas.root(*mesh);
        unsigned const first = atlas.first_triangle(static_cast<unsigned>(cursors.size()));
        cursors.push_back(first);
        auto const mode = !compressed_range(*mesh, true)                  ? Mode::BinaryRange
                          : first + mesh->triangles().size() > (1U << 29) ? Mode::BinarySize
                          : compact_leaf(atlas.nodes()[src])              ? Mode::SingleLeaf
                                                                          : Mode::Group;
        plan.meshes.push_back({src, plan.fallback_nodes, mode});
        if (!plan.meshes.back().gpu())
            plan.fallback_nodes += static_cast<unsigned>(mesh->nodes().size());
    }
    std::vector<Frontier> splits(atlas.nodes().size());
    unsigned              roots = plan.fallback_nodes;
    for (unsigned i = 0; i < plan.meshes.size(); ++i) {
        auto& m = plan.meshes[i];
        if (!m.gpu())
            continue;
        plan_groups(atlas.nodes(), m.source, splits);
        m.root = roots++;
        plan.jobs.push_back({m.root, 0, 0, 0});
        sources.push_back({m.source, i});
    }
    // A structured 32-byte root buffer can also be viewed as 16-byte
    // blocks. Round the entire payload once, never individual groups.
    std::size_t next = std::size_t(roots) * 2;
    for (unsigned index = 0; index < plan.jobs.size();) {
        unsigned const end = static_cast<unsigned>(plan.jobs.size());
        plan.levels.push_back(end);
        for (; index < end; ++index) {
            auto const [node, mesh] = sources[index];
            std::array<Branch, 8> branches{};
            unsigned const        count = compact_frontier(atlas, node, splits, branches);
            plan.jobs[index].first = static_cast<unsigned>(plan.children.size());
            plan.jobs[index].count = count;
            if (count > 1) {
                if (next + 5 > alternate_root)
                    throw std::length_error("Compact BVH exceeds its group address range.");
                plan.jobs[index].destination = static_cast<unsigned>(next);
                next += 5;
            }
            for (auto const& branch : std::span(branches).first(count)) {
                if (compact_leaf(branch.bounds)) {
                    auto       n = branch.bounds;
                    auto&      cursor = cursors[mesh];
                    auto const length = n.right_or_count & ~ray_bvh_leaf_flag;
                    for (unsigned j = 0; j < length; ++j)
                        plan.triangle_order[cursor + j] = n.left_or_first + j;
                    n.left_or_first = cursor;
                    plan.children.push_back(compressed_leaf(n));
                    cursor += length;
                } else {
                    plan.children.push_back(static_cast<unsigned>(plan.jobs.size()));
                    plan.jobs.push_back({alternate_root, 0, 0, 0});
                    sources.push_back({branch.source, mesh});
                }
            }
        }
    }
    plan.node_count = static_cast<unsigned>((next + 1) / 2);
}
} // namespace

bool gpu_bvh_supported(PackedRayGeometry const& atlas) {
    // ByteAddressBuffer offsets are uints. This also keeps every absolute
    // triangle and node index below the high bit used to tag alternate roots.
    return !atlas.meshes().empty() && atlas.triangles().size_bytes() <= std::numeric_limits<std::uint32_t>::max() &&
           std::ranges::all_of(atlas.meshes(), [](auto const& mesh) { return !mesh->triangles().empty(); });
}

bool gpu_bvh_can_refit(PackedRayGeometry const& previous, PackedRayGeometry const& current) {
    return gpu_bvh_supported(current) && std::ranges::equal(previous.meshes(), current.meshes(), [](auto const& before, auto const& after) {
               // A fresh CPU build (including a quality or topology reset) must also
               // discard the GPU ordering. try_refit checks the mesh index stream.
               return before == after ||
                      (after->refit_count() == before->refit_count() + 1U && before->build_method() == after->build_method() &&
                       std::ranges::equal(before->nodes(), after->nodes(),
                                          [](auto const& a, auto const& b) {
                                              return a.left_or_first == b.left_or_first && a.right_or_count == b.right_or_count;
                                          }) &&
                       std::ranges::equal(before->triangles(), after->triangles(), {}, &RayGeometryTriangle::source_triangle,
                                          &RayGeometryTriangle::source_triangle));
           });
}

CompressedPartitions::CompressedPartitions(PackedRayGeometry const& atlas, bool compact_layout) : compact(compact_layout) {
    if (compact) {
        build_compact(*this, atlas);
        return;
    }
    auto const nodes = atlas.nodes();
    // One contiguous prefix holds the exceptions. No completed record of a
    // GPU-built mesh enters this upload, including a one-leaf mesh.
    for (auto const& mesh : atlas.meshes()) {
        auto const source = atlas.root(*mesh);
        auto const size = static_cast<unsigned>(mesh->nodes().size());
        auto const mode = !compressed_range(*mesh)                                   ? Mode::BinaryRange
                          : size == 1U                                               ? Mode::SingleLeaf
                          : group_count(nodes, source, 0U) * group_slots + 1U > size ? Mode::BinarySize
                                                                                     : Mode::Group;
        auto&      placement = meshes.emplace_back(Mesh{source, fallback_nodes, mode});
        if (!placement.gpu())
            fallback_nodes += size;
    }

    node_count = fallback_nodes;
    std::vector<std::uint32_t> sources;
    for (auto& mesh : meshes) {
        if (!mesh.gpu())
            continue;
        mesh.root = node_count++;
        auto const destination = node_count;
        if (mesh.mode == Mode::Group)
            node_count += group_slots;
        jobs.push_back({mesh.root, destination, 0, 0});
        sources.push_back(mesh.source);
    }
    for (unsigned index = 0; index < jobs.size();) {
        auto const end = static_cast<unsigned>(jobs.size());
        levels.push_back(end);
        for (; index < end; ++index) {
            std::array<std::uint32_t, compressed_width> group{};
            std::uint32_t                               count = 0;
            collect_children(nodes, sources[index], 3U, group, count);
            jobs[index].first = static_cast<unsigned>(children.size());
            jobs[index].count = count;
            for (auto source : std::span(group).first(count)) {
                if (leaf(nodes[source])) {
                    auto const reference = compressed_leaf(nodes[source]);
                    if (!reference)
                        throw std::length_error("Compressed GPU leaf exceeds the packed address range.");
                    children.push_back(reference);
                } else {
                    children.push_back(static_cast<unsigned>(jobs.size()));
                    jobs.push_back({ray_bvh_leaf_flag, node_count, 0, 0});
                    node_count += group_slots;
                    sources.push_back(source);
                }
            }
        }
    }
}

PackedGpuRayNodes CompressedPartitions::encode_compact(PackedRayGeometry const& atlas) const {
    if (!compact || triangle_order.size() != atlas.triangles().size())
        throw std::invalid_argument("Expected the matching compact BVH topology.");
    PackedGpuRayNodes out;
    out.nodes = fallback(atlas);
    out.nodes.resize(node_count);
    for (auto const& m : meshes)
        out.roots.emplace(m.source, m.root);
    std::vector<RayBvhNode> bounds(jobs.size());
    auto const              get = [&](unsigned index) -> auto const& { return atlas.triangles()[triangle_order[index]]; };
    auto const              bytes = std::as_writable_bytes(std::span(out.nodes));
    // Same bottom-up jobs, byte planes and absolute bases as BuildCompactBvh.
    for (auto index = jobs.size(); index-- > 0;) {
        auto const&               job = jobs[index];
        auto&                     parent = bounds[index];
        CompactGroup              group{};
        std::array<RayBvhNode, 8> boxes{};
        unsigned                  inner = 0, triangles = 0;
        for (unsigned slot = 0; slot < job.count; ++slot) {
            auto const ref = children[job.first + slot];
            auto&      box = boxes[slot];
            if (ref & ray_bvh_leaf_flag) {
                unsigned const first = ref & 0x1fffffffU, count = ((ref >> 29) & 3U) + 1;
                box = leaf_bounds(first, count, get);
                if (!triangles)
                    group.triangle_base = first;
                group.links[slot] = static_cast<unsigned char>((((1U << count) - 1U) << 5) | triangles);
                triangles += count;
            } else {
                box = bounds[ref];
                if (!inner)
                    group.child_base = jobs[ref].destination;
                inner |= 1U << slot;
                group.links[slot] = static_cast<unsigned char>(56U + slot);
            }
            if (slot == 0)
                parent = box;
            else {
                extend(parent, box.minimum);
                extend(parent, box.maximum);
            }
        }
        if (job.count == 1) {
            out.nodes[job.root] = parent;
            continue;
        }
        parent.left_or_first = alternate_root | job.destination;
        parent.right_or_count = sizeof(CompactGroup);
        if (job.root != alternate_root)
            out.nodes[job.root] = parent;
        CompressedGroup encoded{};
        if (!quantize(encoded, parent, std::span(boxes).first(job.count)))
            throw std::logic_error("Compact bounds exceed supported range.");
        group.origin = encoded.origin;
        group.header = (encoded.header & 0x00ffffffU) | (inner << 24);
        for (unsigned axis = 0; axis < 3; ++axis) {
            group.planes[axis] = {encoded.planes[axis][0], encoded.planes[axis][1]};
            group.planes[3 + axis] = {encoded.planes[axis][2], encoded.planes[axis][3]};
        }
        std::memcpy(bytes.data() + std::size_t(job.destination) * 16, &group, sizeof(group));
    }
    return out;
}

bool CompressedPartitions::accepts_bounds(PackedRayGeometry const& atlas) const {
    return std::ranges::equal(meshes, atlas.meshes(), [this](Mesh const& layout, auto const& mesh) {
        return (layout.mode != Mode::BinaryRange) == compressed_range(*mesh, compact);
    });
}

bool CompressedPartitions::accepts_replacement(unsigned slot, RayBlas const& old_mesh, RayBlas const& replacement) const {
    // Leaf offsets index the new triangle records. Their source IDs and order
    // can change provided that all leaf ranges and internal links are identical.
    return meshes.at(slot).gpu() && compressed_range(replacement, compact) &&
           std::ranges::equal(old_mesh.nodes(), replacement.nodes(), [](auto const& a, auto const& b) {
               return a.left_or_first == b.left_or_first && a.right_or_count == b.right_or_count;
           });
}

std::vector<CompressedPartitions::Interval> CompressedPartitions::intervals(unsigned slot) const {
    if (!meshes.at(slot).gpu())
        throw std::invalid_argument("A binary exception has no compressed dispatch range.");
    // Breadth-first emission keeps a mesh's children adjacent at every level.
    unsigned first = 0;
    for (unsigned index = 0; index < slot; ++index)
        first += meshes[index].gpu();
    std::vector<Interval> ranges{{first, first + 1U}};
    for (;;) {
        auto const parent = ranges.back();
        Interval   next{};
        for (auto index = parent.first; index < parent.end; ++index) {
            auto const& job = jobs[index];
            for (auto child : std::span(children).subspan(job.first, job.count)) {
                if (child & ray_bvh_leaf_flag)
                    continue;
                if (next.end == 0U)
                    next.first = next.end = child;
                if (child != next.end)
                    throw std::logic_error("Non-contiguous compressed atlas level.");
                ++next.end;
            }
        }
        if (!next.end)
            break;
        ranges.push_back(next);
    }
    return ranges;
}

std::vector<RayBvhNode> CompressedPartitions::fallback(PackedRayGeometry const& atlas) const {
    std::vector<RayBvhNode> result;
    result.reserve(fallback_nodes);
    for (unsigned i = 0; i < meshes.size(); ++i) {
        auto const& layout = meshes[i];
        if (layout.gpu())
            continue;
        for (auto node : atlas.nodes().subspan(layout.source, atlas.meshes()[i]->nodes().size())) {
            if (!leaf(node)) {
                node.left_or_first -= layout.source - layout.root;
                node.right_or_count -= layout.source - layout.root;
            }
            result.push_back(node);
        }
    }
    return result;
}

scene::RayTraversalMethod gpu_ray_traversal(RayBvhNode const& root) {
    if ((root.left_or_first & alternate_root) == 0U) {
        return scene::RayTraversalMethod::Binary;
    }
    if (root.right_or_count == 0U) {
        return scene::RayTraversalMethod::Stackless;
    }
    if (root.right_or_count == 80U)
        return scene::RayTraversalMethod::Compact8;
    return root.right_or_count == compressed_width ? scene::RayTraversalMethod::Compressed8 : scene::RayTraversalMethod::Wide4;
}

PackedGpuRayNodes gpu_ray_nodes(PackedRayGeometry const& atlas, scene::RayTraversalMethod method) {
    if (method == scene::RayTraversalMethod::Compact8)
        throw std::invalid_argument("Compact8 requires atlas publication with reordered triangles.");
    auto const        binary = atlas.nodes();
    PackedGpuRayNodes packed;
    packed.roots.reserve(atlas.meshes().size());
    // No encoding may use more slots than its binary input. The original
    // atlas's 31-bit index limit therefore applies to every relocated root.
    auto& nodes = packed.nodes;
    nodes.resize(binary.size());
    std::uint32_t next = 0;
    for (auto const& mesh : atlas.meshes()) {
        auto const source = atlas.root(*mesh);
        auto const root = next;
        auto const size = mesh->nodes().size();
        packed.roots.emplace(source, root);
        nodes[next++] = binary[source];
        if (leaf(binary[source])) {
            continue;
        }
        if (method == scene::RayTraversalMethod::Wide4) {
            write_wide(binary, nodes, source, root, next);
            nodes[root].left_or_first |= alternate_root;
            continue;
        }
        if (method == scene::RayTraversalMethod::Compressed8 &&
            write_compressed(binary, std::span(nodes).first(root + size), source, next)) {
            nodes[root].left_or_first = alternate_root | (root + 1U);
            nodes[root].right_or_count = compressed_width;
            continue;
        }
        // A failed conversion can leave partial groups behind. Replace the
        // entire mesh and relocate both child links, never triangle offsets.
        next = root;
        for (auto node : binary.subspan(source, size)) {
            if (!leaf(node)) {
                node.left_or_first -= source - root;
                node.right_or_count -= source - root;
            }
            nodes[next++] = node;
        }
        if (method == scene::RayTraversalMethod::Stackless) {
            link_escapes(nodes, root, next);
            nodes[root].left_or_first |= alternate_root;
        }
    }
    nodes.resize(next);
    return packed;
}

RayPartitions ray_partitions(PackedRayGeometry const& atlas, std::optional<unsigned> slot) {
    constexpr unsigned height = 8U;
    struct Task {
        unsigned source, output, mesh;
    };
    auto const            nodes = atlas.nodes();
    RayPartitions         result;
    std::vector<Task>     current;
    std::vector<unsigned> cursors;
    if (slot && *slot >= atlas.meshes().size())
        throw std::invalid_argument("Invalid GPU partition slot.");
    result.changed = slot;
    auto const selected = slot ? atlas.meshes().subspan(*slot, 1U) : atlas.meshes();
    current.reserve(selected.size());
    cursors.reserve(selected.size());
    // Reserve the original mesh roots. All other slots are assigned in
    // each mesh's own interval, so TLAS root offsets remain unchanged.
    for (auto const& mesh : selected) {
        auto const root = atlas.root(*mesh);
        current.push_back({root, root, static_cast<unsigned>(cursors.size())});
        cursors.push_back(root + 1U);
    }
    if (atlas.triangles().size() > (1U << 26U)) {
        throw std::length_error("Binary GPU partitions exceed the triangle address range.");
    }
    result.words.reserve(((slot ? selected.front()->nodes().size() : nodes.size()) + current.size()) / 2U);
    std::vector<std::vector<RayPartitions::Job>> levels;
    // A non-root task inherits its reserved output slot from its parent.
    // The remaining slots are assigned sequentially within each mesh.
    while (!current.empty()) {
        auto&             jobs = levels.emplace_back();
        std::vector<Task> next;
        jobs.reserve(current.size());
        for (auto const& task : current) {
            auto const first = static_cast<unsigned>(result.words.size());
            auto&      base = cursors[task.mesh];
            unsigned   split = 0;
            auto const emit = [&](auto const& self, unsigned source, unsigned depth, unsigned separator) -> void {
                auto const& node = nodes[source];
                if (leaf(node)) {
                    unsigned const count = node.right_or_count & ~ray_bvh_leaf_flag;
                    result.words.push_back((separator << 28U) | (node.left_or_first << 2U) | (count - 1U));
                } else if (depth == height) {
                    next.push_back({source, base + static_cast<unsigned>(result.words.size()) - first, task.mesh});
                    result.words.push_back(0x80000000U | (separator << 28U));
                } else {
                    self(self, node.left_or_first, depth + 1U, depth);
                    if (depth == 0U)
                        split = static_cast<unsigned>(result.words.size()) - first - 1U;
                    self(self, node.right_or_count, depth + 1U, separator);
                }
            };
            emit(emit, task.source, 0U, 0U);
            unsigned const count = static_cast<unsigned>(result.words.size()) - first;
            jobs.push_back({first, count, task.output, base, split});
            base += 2U * count - 2U;
        }
        current = std::move(next);
    }
    // Children must finish before the parent dispatch reads a subtree root.
    for (auto const& level : levels | std::views::reverse) {
        result.jobs.append_range(level);
        result.levels.push_back(static_cast<unsigned>(result.jobs.size()));
    }
    return result;
}
} // namespace tajs::renderer
