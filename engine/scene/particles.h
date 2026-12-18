#pragma once

#include "engine/scene/render_world.h"

#include <chrono>
#include <cstddef>
#include <vector>

namespace tajs::scene {
inline constexpr std::size_t particle_emitter_limit = 256;
inline constexpr std::size_t particle_world_limit = 2048;

// Compact, camera-independent input. Owners share one immutable batch
// across views. Ordinals descend from newest to oldest in submission order.
struct ParticleBatch {
    static constexpr unsigned  primitive_tag = 0x80000000U;
    EvaluatedStaticMeshSection prototype{};
    ParticleEmitterComponent   emitter;
    std::uint64_t              newest = 0;
    double                     fraction = 0;
    unsigned                   count = 0;

    [[nodiscard]] unsigned primitive(unsigned row) const { return primitive_tag | static_cast<unsigned>((newest - row) & ~primitive_tag); }
};

[[nodiscard]] ParticleBatch particle_batch(EntityId entity, ParticleEmitterComponent const& emitter, DirectX::FXMMATRIX placement,
                                           std::chrono::nanoseconds elapsed, std::size_t remaining = particle_emitter_limit);
[[nodiscard]] Bounds particle_bounds(ParticleBatch const& batch);
[[nodiscard]] std::vector<EvaluatedStaticMeshSection> evaluate_particles(ParticleBatch const& batch);
void materialize_particles(RenderWorldSnapshot& world);

// Evaluate a bounded window of spawn ordinals directly. This permits exact
// seeking in the editor without keeping a per-emitter simulation or RNG alive.
std::vector<EvaluatedStaticMeshSection> evaluate_particles(EntityId entity, ParticleEmitterComponent const& emitter,
                                                           DirectX::FXMMATRIX placement, std::chrono::nanoseconds elapsed,
                                                           std::size_t remaining = particle_emitter_limit);
} // namespace tajs::scene
