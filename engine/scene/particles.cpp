#include "engine/scene/particles.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <stdexcept>

namespace tajs::scene {
namespace {
using namespace DirectX;

std::shared_ptr<assets::MeshAsset const> const& particle_mesh() {
    static std::shared_ptr<assets::MeshAsset const> const mesh = [] {
        auto value = std::make_shared<assets::MeshAsset>();
        value->min = {-1, -1, -1};
        value->max = {1, 1, 1};
        constexpr std::array<XMFLOAT3, 6> corners{{{1, 0, 0}, {0, 0, 1}, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}, {0, -1, 0}}};
        for (auto const corner : corners) {
            value->vertices.push_back({.position = corner, .normal = corner});
        }
        for (unsigned i = 0; i < 4; ++i) {
            auto const next = (i + 1U) % 4;
            value->indices.insert(value->indices.end(), {4U, next, i, 5U, i, next});
        }
        return value;
    }();
    return mesh;
}

// Integer avalanche with an exact 24-bit conversion. Each spawn has its own
// sequence, independent of frame rate, culling, and the number of emitters.
std::uint32_t scramble(std::uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    return x ^ (x >> 16);
}
} // namespace

std::vector<EvaluatedStaticMeshSection> evaluate_particles(EntityId const entity, ParticleEmitterComponent const& emitter,
                                                           DirectX::FXMMATRIX placement, std::chrono::nanoseconds const elapsed,
                                                           std::size_t const remaining) {
    validate_particle_emitter(emitter);
    if (elapsed.count() < 0) {
        throw std::invalid_argument("Particle playback needs a nonnegative time.");
    }
    if (!emitter.rate || !remaining) {
        return {};
    }
    constexpr std::uint64_t second = 1'000'000'000;
    auto const              ns = static_cast<std::uint64_t>(elapsed.count());
    auto const              scaled = (ns % second) * emitter.rate;
    auto const              latest = (ns / second) * emitter.rate + scaled / second;
    auto const              fraction = static_cast<double>(scaled % second) / static_cast<double>(second);
    auto const              limit = std::min(particle_emitter_limit, remaining);
    auto const&             mesh = particle_mesh();
    assets::SurfaceMaterial material;
    material.base_color = {emitter.red, emitter.green, emitter.blue};
    material.emission = material.base_color;
    material.emission_strength = emitter.luminance;
    material.roughness = 0.8F;
    std::vector<EvaluatedStaticMeshSection> result;
    result.reserve(std::min(limit, static_cast<std::size_t>(std::ceil(static_cast<double>(emitter.lifetime_s) * emitter.rate))));
    for (std::size_t i = 0; i < limit; ++i) {
        auto const age = (static_cast<double>(i) + fraction) / emitter.rate;
        if (age >= emitter.lifetime_s || (!emitter.prewarm && i > latest)) {
            break;
        }
        auto const ordinal = latest + particle_emitter_limit - i;
        auto const key =
            scramble(static_cast<std::uint32_t>(ordinal)) ^ scramble(static_cast<std::uint32_t>(ordinal >> 32)) ^ scramble(emitter.seed);
        auto const random = [key](std::uint32_t dimension) {
            return static_cast<float>(scramble(key + dimension * 0x9e3779b9U) >> 8) * (1.F / 16777216.F);
        };
        float const t = static_cast<float>(age);
        float const size = emitter.radius_m * (0.65F + 0.35F * random(0));
        float const x = (random(1) - 0.5F) * emitter.width_m + t * (emitter.wind_x_mps + (random(2) - 0.5F) * emitter.scatter_mps);
        float const y = t * (emitter.rise_mps - 0.5F * emitter.gravity_mps2 * t);
        float const z = (random(3) - 0.5F) * emitter.width_m + t * (emitter.wind_z_mps + (random(4) - 0.5F) * emitter.scatter_mps);
        auto const  transform = XMMatrixScaling(size, size, size) * XMMatrixTranslation(x, y, z) * placement;
        XMFLOAT4X4  matrix;
        XMStoreFloat4x4(&matrix, transform);
        // Keep motion history with its spawn, including when a newer particle
        // takes the oldest one's place. Reserve the low range for authored meshes.
        auto const primitive = 0x80000000U | static_cast<unsigned>(ordinal & 0x7fffffffU);
        result.push_back({.mesh = mesh,
                          .transform = matrix,
                          .material = material,
                          .bounds = mesh_bounds(*mesh, transform),
                          .id = entity,
                          .primitive = primitive,
                          .authored_outward_normals = true,
                          .casts_shadows = false});
    }
    return result;
}
} // namespace tajs::scene
