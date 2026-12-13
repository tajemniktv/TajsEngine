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

ParticleBatch particle_batch(EntityId const entity, ParticleEmitterComponent const& emitter, DirectX::FXMMATRIX placement,
                             std::chrono::nanoseconds const elapsed, std::size_t const remaining) {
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
    ParticleBatch           batch;
    batch.newest = latest + particle_emitter_limit;
    batch.fraction = fraction;
    batch.emitter = emitter;
    auto& row = batch.prototype;
    row.id = entity;
    row.mesh = particle_mesh();
    row.authored_outward_normals = true;
    row.casts_shadows = false;
    XMStoreFloat4x4(&row.transform, placement);
    auto& material = row.material;
    material.base_color = {emitter.red, emitter.green, emitter.blue};
    material.emission = material.base_color;
    material.emission_strength = emitter.luminance;
    material.roughness = 0.8F;
    for (std::size_t i = 0; i < limit; ++i) {
        auto const age = (static_cast<double>(i) + fraction) / emitter.rate;
        if (age >= emitter.lifetime_s || (!emitter.prewarm && i > latest)) {
            break;
        }
        ++batch.count;
    }
    return batch;
}

Bounds particle_bounds(ParticleBatch const& batch) {
    if (!batch.prototype.mesh)
        throw std::invalid_argument("A compact batch needs a mesh.");
    auto const& mesh = *batch.prototype.mesh;
    auto const& emitter = batch.emitter;
    float const t = emitter.lifetime_s;
    float const width = .5F * (emitter.width_m + t * std::abs(emitter.scatter_mps));
    auto        extent = [&](float distance, float low, float high) {
        return (distance + emitter.radius_m * std::max(std::abs(low), std::abs(high))) * 1.00001F;
    };
    assets::MeshAsset local;
    local.max = {extent(width + t * std::abs(emitter.wind_x_mps), mesh.min.x, mesh.max.x),
                 extent(t * (std::abs(emitter.rise_mps) + .5F * t * std::abs(emitter.gravity_mps2)), mesh.min.y, mesh.max.y),
                 extent(width + t * std::abs(emitter.wind_z_mps), mesh.min.z, mesh.max.z)};
    local.min = {-local.max.x, -local.max.y, -local.max.z};
    return mesh_bounds(local, XMLoadFloat4x4(&batch.prototype.transform));
}

std::vector<EvaluatedStaticMeshSection> evaluate_particles(ParticleBatch const& batch) {
    if (batch.count > particle_emitter_limit || (batch.count && (!batch.prototype.mesh || !batch.emitter.rate))) {
        throw std::invalid_argument("Invalid compact particle batch.");
    }
    auto const&                             emitter = batch.emitter;
    std::vector<EvaluatedStaticMeshSection> result;
    result.reserve(batch.count);
    for (unsigned i = 0; i < batch.count; ++i) {
        auto const age = (static_cast<double>(i) + batch.fraction) / emitter.rate;
        auto const ordinal = batch.newest - i;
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
        auto const  transform =
            XMMatrixScaling(size, size, size) * XMMatrixTranslation(x, y, z) * XMLoadFloat4x4(&batch.prototype.transform);
        auto& row = result.emplace_back(batch.prototype);
        XMStoreFloat4x4(&row.transform, transform);
        row.primitive = batch.primitive(i);
        row.bounds = mesh_bounds(*row.mesh, transform);
    }
    return result;
}

std::vector<EvaluatedStaticMeshSection> evaluate_particles(EntityId entity, ParticleEmitterComponent const& emitter,
                                                           DirectX::FXMMATRIX placement, std::chrono::nanoseconds elapsed,
                                                           std::size_t remaining) {
    return evaluate_particles(particle_batch(entity, emitter, placement, elapsed, remaining));
}

void materialize_particles(RenderWorldSnapshot& world) {
    if (!world.particle_batch)
        return;
    auto rows = evaluate_particles(*world.particle_batch);
    // Match canonical Scene publication, including the ordinal wrap. GPU
    // history itself indexes a batch newest first.
    std::ranges::sort(rows, {}, &EvaluatedStaticMeshSection::primitive);
    world.sections.reserve(world.sections.size() + rows.size());
    for (auto& row : rows) {
        if (world.sections.empty())
            world.bounds = row.bounds;
        else {
            XMStoreFloat3(&world.bounds.min, XMVectorMin(XMLoadFloat3(&world.bounds.min), XMLoadFloat3(&row.bounds.min)));
            XMStoreFloat3(&world.bounds.max, XMVectorMax(XMLoadFloat3(&world.bounds.max), XMLoadFloat3(&row.bounds.max)));
        }
        world.sections.push_back(std::move(row));
    }
    world.particle_batch.reset();
}
} // namespace tajs::scene
