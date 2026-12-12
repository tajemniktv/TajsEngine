#pragma once

#include "engine/scene/render_world.h"

#include <chrono>
#include <cstddef>
#include <vector>

namespace tajs::scene {
inline constexpr std::size_t particle_emitter_limit = 256;
inline constexpr std::size_t particle_world_limit = 2048;

// Evaluate a bounded window of spawn ordinals directly. This permits exact
// seeking in the editor without keeping a per-emitter simulation or RNG alive.
std::vector<EvaluatedStaticMeshSection> evaluate_particles(EntityId entity, ParticleEmitterComponent const& emitter,
                                                           DirectX::FXMMATRIX placement, std::chrono::nanoseconds elapsed,
                                                           std::size_t remaining = particle_emitter_limit);
} // namespace tajs::scene
