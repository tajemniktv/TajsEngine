#include "engine/renderer/transport/ray_layout.h"

#include <array>

namespace tajs::renderer {
namespace {
// Packed indices are smaller than 2^31. ray-query.slang tests this bit in
// the root's left word. The leaf flag remains in the right word.
constexpr std::uint32_t alternate_root = 0x8000'0000U;

bool leaf(RayBvhNode const& node) { return (node.right_or_count & ray_bvh_leaf_flag) != 0; }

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
    for (auto const child : {node.left_or_first, node.right_or_count}) {
        auto const& branch = binary[child];
        if (leaf(branch)) {
            children[count++] = child;
        } else {
            children[count++] = branch.left_or_first;
            children[count++] = branch.right_or_count;
        }
    }
    node.left_or_first = next;
    node.right_or_count = count;
    next += count;
    for (std::uint32_t i = 0; i < count; ++i) {
        write_wide(binary, wide, children[i], node.left_or_first + i, next);
    }
}
} // namespace

std::vector<RayBvhNode> gpu_ray_nodes(PackedRayGeometry const& atlas, scene::RayTraversalMethod method) {
    auto const              binary = atlas.nodes();
    std::vector<RayBvhNode> nodes(binary.begin(), binary.end());
    if (method == scene::RayTraversalMethod::Binary) {
        return nodes;
    }
    for (auto const& mesh : atlas.meshes()) {
        auto const root = atlas.root(*mesh);
        if (leaf(binary[root])) {
            continue;
        }
        if (method == scene::RayTraversalMethod::Stackless) {
            link_escapes(nodes, root, root + static_cast<std::uint32_t>(mesh->nodes().size()));
        } else {
            auto next = root + 1U;
            write_wide(binary, nodes, root, root, next);
        }
        nodes[root].left_or_first |= alternate_root;
    }
    return nodes;
}
} // namespace tajs::renderer
