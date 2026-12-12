#include "engine/renderer/transport/ray_layout.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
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

bool write_compressed(std::span<RayBvhNode const> binary, std::span<RayBvhNode> output, std::uint32_t source, std::uint32_t& next) {
    if (next + group_slots > output.size()) {
        return false;
    }
    auto const destination = next;
    next += group_slots;
    std::array<std::uint32_t, compressed_width> children{};
    std::uint32_t                               count = 0;
    collect_children(binary, source, 3U, children, count);

    CompressedGroup group{};
    group.header = count << 24U;
    group.origin = std::bit_cast<std::array<float, 3>>(binary[source].minimum);
    auto const maximum = std::bit_cast<std::array<float, 3>>(binary[source].maximum);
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
            auto const& child = binary[children[i]];
            auto const  low = std::bit_cast<std::array<float, 3>>(child.minimum);
            auto const  high = std::bit_cast<std::array<float, 3>>(child.maximum);
            auto const  shift = (i % 4U) * 8U;
            if (!encode_bound(low[axis], origin, scale, false, planes[i / 4U], shift) ||
                !encode_bound(high[axis], origin, scale, true, planes[2U + i / 4U], shift)) {
                return false;
            }
        }
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        auto const& child = binary[children[i]];
        if (leaf(child)) {
            auto const size = child.right_or_count & ~ray_bvh_leaf_flag;
            if (size == 0 || size > 4 || child.left_or_first >= (1U << 29U)) {
                return false;
            }
            group.references[i] = ray_bvh_leaf_flag | ((size - 1U) << 29U) | child.left_or_first;
        } else {
            group.references[i] = next;
            if (!write_compressed(binary, output, children[i], next)) {
                return false;
            }
        }
    }
    auto const slots = std::bit_cast<GroupSlots>(group);
    std::ranges::copy(slots, output.subspan(destination).begin());
    return true;
}
} // namespace

scene::RayTraversalMethod gpu_ray_traversal(RayBvhNode const& root) {
    if ((root.left_or_first & alternate_root) == 0U) {
        return scene::RayTraversalMethod::Binary;
    }
    if (root.right_or_count == 0U) {
        return scene::RayTraversalMethod::Stackless;
    }
    return root.right_or_count == compressed_width ? scene::RayTraversalMethod::Compressed8 : scene::RayTraversalMethod::Wide4;
}

PackedGpuRayNodes gpu_ray_nodes(PackedRayGeometry const& atlas, scene::RayTraversalMethod method) {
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

RayPartitions ray_partitions(PackedRayGeometry const& atlas) {
    constexpr unsigned height = 8U;
    struct Task {
        unsigned source, output, mesh;
    };
    auto const            nodes = atlas.nodes();
    RayPartitions         result;
    std::vector<Task>     current;
    std::vector<unsigned> cursors;
    current.reserve(atlas.meshes().size());
    cursors.reserve(atlas.meshes().size());
    // Reserve the original mesh roots. All other slots are assigned in
    // each mesh's own interval, so TLAS root offsets remain unchanged.
    for (auto const& mesh : atlas.meshes()) {
        auto const root = atlas.root(*mesh);
        current.push_back({root, root, static_cast<unsigned>(cursors.size())});
        cursors.push_back(root + 1U);
    }
    if (atlas.triangles().size() > (1U << 26U)) {
        throw std::length_error("Binary GPU partitions exceed the triangle address range.");
    }
    result.words.reserve((nodes.size() + current.size()) / 2U);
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
