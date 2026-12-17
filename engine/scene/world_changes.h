#pragma once

#include "engine/scene/render_world.h"

#include <array>
#include <memory>
#include <optional>
#include <span>

namespace tajs::scene {
// A cursor is a value, never a reference into the ring. A new incarnation of
// the same logical world must have a different generation.
struct WorldRevision {
    std::uint64_t world = 0, generation = 0, revision = 0;
    bool operator==(WorldRevision const&) const = default;
};

enum class ChangeConsumer { Probes, ShadowCasters };

struct WorldFootprint {
    EntityId entity;
    unsigned primitive;
    Bounds   bounds;
    bool     previous;
    bool     caster;
};

struct WorldChanges {
    static constexpr std::size_t         capacity = 64;
    std::array<WorldFootprint, capacity> footprints{};
    std::size_t                          count = 0;
    bool                                 geometry = false, mesh_or_pose = false, membership = false;
    bool                                 materials = false, lights = false, environment = false;
    bool                                 casters = false, unknown_bounds = false, unbounded_shadows = false;
    float                                shadow_range = 0;

    // GPU material and lighting comparisons belong to the publisher. They
    // include resolved texture slots, expanded lights and uploaded constants.
    [[nodiscard]] bool empty() const;
    void include_shadow_reach(bool directional, float range);
};

// For a stable layout, candidate rows are ordered and include every possible
// change. An empty list means no edits. A size change always checks all rows.
[[nodiscard]] WorldChanges compare_world_sections(std::span<EvaluatedStaticMeshSection const> previous,
                                                  std::span<EvaluatedStaticMeshSection const> current,
                                                  std::optional<std::span<unsigned const>>    candidates = std::nullopt);

struct WorldInvalidation {
    WorldRevision                              through;
    bool                                       full = false;
    float                                      shadow_range = 0;
    std::array<Bounds, WorldChanges::capacity> regions{};
    std::size_t                                count = 0;
    [[nodiscard]] std::span<Bounds const> bounds() const { return std::span(regions).first(count); }
};

// Single publication thread. Stage the diff before upload and advance only
// after success. No allocation, subscriptions or snapshot retention on commit.
class WorldChangeHistory {
public:
    static constexpr std::size_t depth = 8;
    explicit WorldChangeHistory(std::uint64_t world = 0);
    [[nodiscard]] WorldRevision current() const { return current_; }
    void publish(WorldChanges const& changes);
    [[nodiscard]] std::optional<WorldChanges> lookup(WorldRevision revision) const;
    [[nodiscard]] WorldInvalidation since(WorldRevision cursor, ChangeConsumer consumer) const;
    [[nodiscard]] static constexpr std::size_t retained_bytes() { return sizeof(WorldChangeHistory) + sizeof(Ring); }

private:
    using Ring = std::array<WorldChanges, depth>;
    WorldRevision         current_;
    std::unique_ptr<Ring> ring_ = std::make_unique<Ring>();
};
} // namespace tajs::scene
