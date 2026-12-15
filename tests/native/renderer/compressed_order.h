#pragma once

#include "engine/renderer/transport/ray_acceleration.h"

#include <algorithm>
#include <array>
#include <bit>
#include <span>
#include <stdexcept>
#include <utility>

namespace tajs::test {
// Recover binary order independently of spatial assignment. Every subtree
// covers a contiguous, disjoint range in the unchanged triangle stream.
inline auto compressed_source_order(std::span<renderer::RayBvhNode const> nodes, unsigned base) {
    if (base >= nodes.size() || nodes.size() - base < 3)
        throw std::runtime_error("Invalid compressed root");
    auto const first = [&](auto const& self, unsigned group, unsigned depth) -> unsigned {
        if (depth > 11 || group >= nodes.size() || nodes.size() - group < 3)
            throw std::runtime_error("Invalid compressed group");
        auto const words = std::bit_cast<std::array<unsigned, 24>>(std::array{nodes[group], nodes[group + 1], nodes[group + 2]});
        auto const count = words[3] >> 24;
        if (count < 2 || count > 8)
            throw std::runtime_error("Invalid compressed group width");
        unsigned result = ~0U;
        for (unsigned i = 0; i < count; ++i) {
            unsigned ref = words[16 + i];
            result = std::min(result, (ref & renderer::ray_bvh_leaf_flag) ? ref & 0x1fffffffU : self(self, ref, depth + 1));
        }
        return result;
    };
    auto const              words = std::bit_cast<std::array<unsigned, 24>>(std::array{nodes[base], nodes[base + 1], nodes[base + 2]});
    std::array<unsigned, 8> order{0, 1, 2, 3, 4, 5, 6, 7}, offsets{};
    unsigned                count = words[3] >> 24;
    if (count < 2 || count > 8)
        throw std::runtime_error("Invalid compressed group width");
    for (unsigned i = 0; i < count; ++i) {
        unsigned ref = words[16 + i];
        offsets[i] = (ref & renderer::ray_bvh_leaf_flag) ? ref & 0x1fffffffU : first(first, ref, 1);
    }
    // Each published slot must be the best remaining projection toward
    // its signed corner. Use source offsets as the deterministic tie break.
    for (unsigned dst = 0; dst < count; ++dst) {
        auto key = [&](unsigned slot) {
            int score = 0;
            for (unsigned axis = 0; axis < 3; ++axis) {
                unsigned plane = 4 + 4 * axis + slot / 4;
                auto     byte = [&](unsigned word) { return int((words[word] >> (8 * (slot % 4))) & 255u); };
                int      center = byte(plane) + byte(plane + 2);
                score += (dst & (4u >> axis)) ? -center : center;
            }
            return std::pair{score, offsets[slot]};
        };
        for (unsigned other = dst + 1; other < count; ++other)
            if (key(other) < key(dst))
                throw std::runtime_error("Compressed children are out of octant order");
    }
    std::ranges::sort(std::span(order).first(count), {}, [&](unsigned slot) { return offsets[slot]; });
    return order;
}
} // namespace tajs::test
