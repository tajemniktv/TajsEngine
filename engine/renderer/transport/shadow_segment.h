#pragma once

#include "engine/scene/render_world.h"

#include <cstdint>
#include <optional>
#include <span>

namespace tajs::renderer {
class RayAcceleration;

struct ShadowPublication {
    std::uint64_t renderer_id = 0;
    std::uint64_t scene_revision = 0;
    bool operator==(ShadowPublication const&) const = default;
};

enum class ShadowSegmentStatus { InvalidSegment, Unprepared, Stale, Unavailable, Blocked, Clear, Incomplete };
enum class ShadowOmission { None, AlphaCoverage, CoarseGeometry, MissingTriangles, ExcludedCell, UnknownBounds };

struct ShadowSegmentResult {
    ShadowSegmentStatus status = ShadowSegmentStatus::Unprepared;
    ShadowPublication   publication;
    ShadowOmission      omission = ShadowOmission::None;
    // A witness for Blocked or one relevant omission for Incomplete.
    // Other geometry may be closer to the receiver.
    scene::EntityId              entity = 0;
    unsigned                     primitive = 0;
    std::optional<std::uint32_t> source_triangle{};
};

// Borrowed for one synchronous query. All rows and the acceleration must come
// from the same publication and remain unchanged for the duration of trace().
struct ShadowSegmentView {
    ShadowPublication                                  publication;
    RayAcceleration const*                             acceleration = nullptr;
    std::span<scene::EvaluatedStaticMeshSection const> sections{};
    std::span<scene::EntityId const>                   excluded_cells{};
    scene::RenderCellSource const*                     cell_source = nullptr;

    [[nodiscard]] ShadowSegmentResult trace(DirectX::XMFLOAT3 receiver_m, DirectX::XMFLOAT3 emitter_m,
                                            std::optional<ShadowPublication> expected = {}) const;
};
} // namespace tajs::renderer
