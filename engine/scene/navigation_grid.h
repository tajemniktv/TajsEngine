#pragma once

#include "engine/entity_graph/scene_document.h"

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <utility>

namespace tajs::scene::navigation {
struct ColumnRange {
    unsigned left, right, front, back;

    [[nodiscard]] std::size_t count() const { return static_cast<std::size_t>(right - left) * (back - front); }
};

inline float boundary(unsigned index, float low, float high, float cell_m) {
    return std::min(high, static_cast<float>(low + static_cast<double>(index) * cell_m));
}

// Use the same half-open range for authored and transient boxes. A padded
// face exactly on a grid boundary only touches the next column, leaving it
// traversable. Triangle rasterization separately handles zero-width walls.
inline ColumnRange obstacle_columns(NavigationSettings const& settings, unsigned columns, unsigned rows, Bounds const& box) {
    auto const radius = settings.agent_radius_m;
    auto const& [low, high] = settings.bounds;
    // Search the actual rounded polygon edges. Dividing by a non-binary
    // cell size can put a face on the wrong side of an exact float edge.
    auto const span = [&](float min_position, float max_position, float origin, float limit, unsigned length) {
        auto const cells = std::views::iota(0U, length);
        auto const edge = [&](unsigned i) { return boundary(i, origin, limit, settings.cell_m); };
        auto const first = std::ranges::partition_point(cells, [&](unsigned i) { return edge(i + 1U) <= min_position - radius; });
        auto const end = std::ranges::partition_point(cells, [&](unsigned i) { return edge(i) < max_position + radius; });
        return std::pair{static_cast<unsigned>(first - cells.begin()), static_cast<unsigned>(end - cells.begin())};
    };
    auto const [left, right] = span(box.min.x, box.max.x, low.x, high.x, columns);
    auto const [front, back] = span(box.min.z, box.max.z, low.z, high.z, rows);
    return {left, std::max(left, right), front, std::max(front, back)};
}
} // namespace tajs::scene::navigation
