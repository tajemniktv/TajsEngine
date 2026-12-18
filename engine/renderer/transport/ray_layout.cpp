#include "engine/renderer/transport/ray_layout.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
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

bool compressed_range(RayBlas const& mesh) {
    // Keep every nonzero coordinate, difference and quantization step normal,
    // including cancellation of nearby FP32 values. Extreme data stays binary.
    auto safe = [](float value) {
        auto const magnitude = std::bit_cast<std::uint32_t>(value) & 0x7fff'ffffU;
        return magnitude == 0U || (magnitude >= (47U << 23U) && magnitude <= (207U << 23U)); // [2^-80, 2^80]
    };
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

CompressedPartitions::CompressedPartitions(PackedRayGeometry const& atlas) {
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

bool CompressedPartitions::accepts_bounds(PackedRayGeometry const& atlas) const {
    return std::ranges::equal(meshes, atlas.meshes(), [this](Mesh const& layout, auto const& mesh) {
        return (layout.mode != Mode::BinaryRange) == compressed_range(*mesh);
    });
}

bool CompressedPartitions::accepts_replacement(unsigned slot, RayBlas const& old_mesh, RayBlas const& replacement) const {
    // Leaf offsets index the new triangle records. Their source IDs and order
    // can change provided that all leaf ranges and internal links are identical.
    return meshes.at(slot).gpu() && compressed_range(replacement) &&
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

RayPartitions ray_partitions(PackedRayGeometry const& atlas, std::span<unsigned const> slots) {
    constexpr unsigned height = 8U;
    struct Task {
        unsigned source, output, mesh;
    };
    auto const            nodes = atlas.nodes();
    RayPartitions         result;
    std::vector<Task>     current;
    std::vector<unsigned> cursors;
    result.partial = !slots.empty();
    auto const selected_count = result.partial ? slots.size() : atlas.meshes().size();
    current.reserve(selected_count);
    cursors.reserve(selected_count);
    std::size_t selected_nodes = 0;
    // Keep roots and node allocations stable across disjoint pose edits.
    for (std::size_t i = 0; i < selected_count; ++i) {
        auto const slot = result.partial ? slots[i] : i;
        if (slot >= atlas.meshes().size() || (result.partial && i && slot <= slots[i - 1]))
            throw std::invalid_argument("GPU partition slots must be in range and strictly increasing.");
        auto const& mesh = atlas.meshes()[slot];
        selected_nodes += mesh->nodes().size();
        auto const root = atlas.root(*mesh);
        current.push_back({root, root, static_cast<unsigned>(cursors.size())});
        cursors.push_back(root + 1U);
    }
    if (atlas.triangles().size() > (1U << 26U)) {
        throw std::length_error("Binary GPU partitions exceed the triangle address range.");
    }
    result.words.reserve((selected_nodes + current.size()) / 2U);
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
