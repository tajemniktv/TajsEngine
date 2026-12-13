#include "engine/runtime/play_session.h"

#include "engine/scene/cloth.h"
#include "engine/scene/effect_visibility.h"
#include "engine/scene/scene_instances.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace tajs::runtime {
namespace {
constexpr float eye_height_m = physics::CharacterSettings{}.height_m * .9F;
}

PlaySession::PlaySession(scene::SceneDocument const& root, assets::AssetDatabase const& database, scene::RenderSettings settings,
                         scene::SkyBakeQueue::BakeImage sky_baker)
    : database_(database), settings_(settings), sky_bake_(std::move(sky_baker)),
      simulation_(scene::instantiate_scene(root, database_), {},
                  {.fixed = {[this](scene::SceneDocument&, FixedTick const& tick) {
                       step_camera(tick.step);
                       if (controls_.consume_next_clip()) {
                           for (auto const& player : animation_.playback()) {
                               if (player.clip_count > 1 && !player.transition && scene::entity_layer_active(level(), player.entity)) {
                                   auto const next = static_cast<std::uint32_t>((player.clip + 1U) % player.clip_count);
                                   transition_animation(player.entity, next, .25F);
                               }
                           }
                       }
                       simulation_changed_ |= animation_.advance(std::chrono::duration<float>(tick.step).count());
                       simulation_changed_ |= cloth_active_;
                       if (particles_active_) {
                           if (particle_time_ > std::chrono::nanoseconds::max() - tick.step) {
                               throw std::overflow_error("Particle playback exceeded its time range.");
                           }
                           particle_time_ += tick.step;
                           simulation_changed_ = true;
                       }
                   }}}),
      world_(scene::extract_render_world(
          level(), database_, &animation_, &sky_bake_, nullptr, {.clipping = settings_.camera_clipping()}, {}, {},
          settings_.gpu_particle_instances && !settings_.final_uses_rays() ? scene::ParticleExtraction::Compact
                                                                           : scene::ParticleExtraction::Sections)),
      requested_clock_(scene::scene_environment(level()).sky_clock) {
    if (settings_.terrain_cell_proxies && settings_.lighting_transport == scene::LightingTransport::Composable) {
        world_.terrain_cell_proxies = true;
        scene::stream_render_cells(world_, world_.camera.position);
    }
    level().each<scene::ParticleEmitterComponent>([this](scene::EntityId id, scene::ParticleEmitterComponent const& emitter) {
        particles_active_ |= emitter.rate != 0 && scene::can_simulate_effect(level(), id);
    });
    level().each<scene::ClothPanelComponent>(
        [this](scene::EntityId id, scene::ClothPanelComponent const&) { cloth_active_ |= scene::can_simulate_effect(level(), id); });
    if (cloth_active_) {
        enable_physics();
    }
    if (!world_.camera_entity) {
        world_.camera.near_distance_m = settings_.camera_clipping().near_distance_m;
        world_.camera.far_distance_m = settings_.camera_clipping().far_distance_m;
        scene::validate_camera_clip(world_.camera);
    }
}

void PlaySession::transition_animation(scene::EntityId player, std::uint32_t clip, float duration_seconds) {
    animation_.transition(player, clip, duration_seconds);
    simulation_changed_ = true;
}

physics::PhysicsWorld& PlaySession::enable_physics() {
    if (auto* current = simulation_.physics_world()) {
        return *current;
    }
    return simulation_.enable_physics(database_, world_.camera.position);
}

void PlaySession::enable_collision_walk() {
    if (!walking_character_) {
        auto feet = world_.camera.position;
        feet.y -= eye_height_m;
        walking_character_ = enable_physics().create_character(feet);
    }
}

void PlaySession::step_camera(std::chrono::nanoseconds elapsed) {
    auto& camera = world_.camera;
    auto* world = simulation_.physics_world();
    if (walking_character_) {
        auto const yaw = camera.yaw;
        auto const pitch = camera.pitch;
        world->update_streaming(world->character_position(*walking_character_));
        world->set_character_velocity(*walking_character_, controls_.walk(camera));
        if (yaw != camera.yaw || pitch != camera.pitch) {
            ++camera_revision_;
        }
        walking_advanced_ = true;
    } else if (controls_.step(camera, elapsed)) {
        if (world) {
            world->update_streaming(camera.position);
        }
        ++camera_revision_;
    }
}

void PlaySession::advance(std::chrono::nanoseconds elapsed) {
    auto const previous_position = world_.camera.position;
    simulation_.advance(elapsed);
    if (std::exchange(walking_advanced_, false)) {
        auto eye = simulation_.physics_world()->character_position(*walking_character_);
        eye.y += eye_height_m;
        if (eye.x != previous_position.x || eye.y != previous_position.y || eye.z != previous_position.z) {
            world_.camera.position = eye;
            ++camera_revision_;
        }
    }

    auto const& clock = scene::scene_environment(level()).sky_clock;
    bool const  sky_changed = world_.environment.celestial && clock != requested_clock_;
    if (simulation_changed_ || sky_bake_.ready() || (sky_changed && !sky_bake_.pending())) {
        std::vector<scene::ClothPose> cloth;
        if (cloth_active_) {
            cloth = simulation_.physics_world()->cloth_poses();
            // History tracks published frames, even when one frame runs several fixed ticks.
            for (auto& pose : cloth) {
                auto const prior = std::ranges::find_if(world_.sections, [&](auto const& section) {
                    return section.id == pose.entity && section.primitive == scene::cloth_primitive;
                });
                if (prior != world_.sections.end()) {
                    pose.previous_mesh = prior->mesh;
                }
            }
        }
        auto next = scene::extract_render_world(
            level(), database_, &animation_, &sky_bake_, nullptr, {.clipping = settings_.camera_clipping()}, particle_time_, cloth,
            settings_.gpu_particle_instances && !settings_.final_uses_rays() ? scene::ParticleExtraction::Compact
                                                                             : scene::ParticleExtraction::Sections);
        requested_clock_ = clock;
        if (simulation_changed_ || next.environment != world_.environment) {
            next.camera = world_.camera;
            next.terrain_cell_proxies = world_.terrain_cell_proxies;
            scene::stream_render_cells(next, next.camera.position);
            world_ = std::move(next);
            simulation_changed_ = false;
            ++scene_revision_;
            return;
        }
    }

    auto const& position = world_.camera.position;
    bool const  moved = position.x != previous_position.x || position.y != previous_position.y || position.z != previous_position.z;
    if (moved && scene::stream_render_cells(world_, position)) {
        ++scene_revision_;
    }
}
} // namespace tajs::runtime
