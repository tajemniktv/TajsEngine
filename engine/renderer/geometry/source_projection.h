#pragma once

#include "engine/scene/render_world.h"

#include <cstdint>
#include <optional>
#include <span>

namespace tajs::renderer {
class RayAcceleration;

struct GeometryPublication {
    std::uint64_t renderer_id = 0;
    std::uint64_t scene_revision = 0;
    bool operator==(GeometryPublication const&) const = default;
};

enum class ProjectionStatus { Invalid, Unavailable, Stale, Incomplete, Miss, Ambiguous, Unique };

struct SourceProjection {
    ProjectionStatus  status;
    unsigned          source_triangle = ~0U;
    DirectX::XMFLOAT2 barycentrics{};
    DirectX::XMFLOAT3 position_m{};
};

// Synchronous geometry-only lookup on a single evaluated surface. Callers
// supply a bounded segment across their proxy and the publication it came from.
struct SourceProjectionView {
    GeometryPublication                                publication;
    RayAcceleration const*                             acceleration;
    std::span<scene::EvaluatedStaticMeshSection const> sections;
    std::span<unsigned const>                          ray_rows{};

    [[nodiscard]] SourceProjection project(GeometryPublication expected, scene::EvaluatedSurfaceKey surface, DirectX::XMFLOAT3 start,
                                           DirectX::XMFLOAT3 end) const;
};
} // namespace tajs::renderer
