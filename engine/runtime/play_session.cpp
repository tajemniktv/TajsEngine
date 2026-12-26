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

PlaySession::PlaySession(scene::SceneDocument const& root, assets::AssetDatabase const& database, scene::RenderExtraction extraction,
                         SessionMode mode)
    : database_(database), extraction_(extraction),
      particle_extraction_(extraction.compact_particles ? scene::ParticleExtraction::Compact : scene::ParticleExtraction::Sections),
      mode_(mode),
      simulation_(scene::instantiate_scene(root, database_), {},
                  {.fixed = {[this](scene::SceneDocument&, FixedTick const& tick) {
                       if (controls_) {
                           step_camera(tick.step);
                       }
                       if (controls_ && controls_->consume_next_clip()) {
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
      world_(scene::extract_render_world(level(), database_, &animation_, nullptr, {.clipping = settings().camera_clipping()}, {}, {},
                                         particle_extraction_, &animation_cache_)),
      published_clock_(scene::scene_environment(level()).sky_clock) {
    if (mode == SessionMode::PlayWithPlayer) {
        controls_.emplace();
    }
    if (extraction.terrain_cell_proxies) {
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
        world_.camera.near_distance_m = settings().camera_clipping().near_distance_m;
        world_.camera.far_distance_m = settings().camera_clipping().far_distance_m;
        scene::validate_camera_clip(world_.camera);
    }
}

scene::RenderWorldSnapshot PlayPublication::snapshot() const {
    if (!scene_data)
        throw std::logic_error("No Play World has been published.");
    auto result = *scene_data;
    result.camera = camera;
    result.camera_entity = camera_entity;
    return result;
}

std::span<scene::EvaluatedStaticMeshSection const> PlayPublication::sections() const {
    if (!scene_data)
        throw std::logic_error("No Play World has been published.");
    return scene_data->sections;
}

PlayPublication PlaySession::publish() {
    auto const prior = publication_.version;
    auto const epoch = level().registry().epoch();
    bool const changed_world = prior.epoch != epoch;
    if (changed_world || prior.scene != scene_revision_)
        publication_.scene_data = std::make_shared<scene::RenderWorldSnapshot const>(world_);
    if (changed_world || prior.scene != scene_revision_ || prior.motion != camera_revision_ || prior.tick != completed_fixed_ticks()) {
        publication_.version = {epoch, changed_world ? 1 : prior.sequence + 1, completed_fixed_ticks(), scene_revision_, camera_revision_};
        publication_.camera = observer_.value_or(world_.camera);
        publication_.listener = has_player() ? world_.camera : publication_.camera;
        publication_.camera_entity = observer_ ? 0 : world_.camera_entity;
    }
    return publication_;
}

bool PlayReader::prepare(PlayVersion version, std::uint64_t active_epoch) {
    if (!active_epoch || version.epoch != active_epoch || !version.sequence)
        return false;
    if (version.epoch == prepared_.epoch && version.sequence <= prepared_.sequence)
        return version == prepared_;
    prepared_ = version;
    return true;
}

std::optional<std::uint64_t> PlayReader::submit(PlayVersion version, std::uint64_t active_epoch) {
    if (!active_epoch || version.epoch != active_epoch || version != prepared_)
        return std::nullopt;
    auto const previous = version.epoch == submitted_.epoch ? submitted_.sequence : 0;
    submitted_ = version;
    return version.sequence > previous ? version.sequence - previous - 1 : 0;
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

void PlaySession::set_preview_camera(scene::Camera const& camera) {
    scene::validate_camera_clip(camera);
    if (walking_character_)
        throw std::logic_error("A walking character owns the session camera.");
    auto const previous = world_.camera.position;
    world_.camera = camera;
    world_.camera_entity = 0;
    ++camera_revision_;
    if (previous.x != camera.position.x || previous.y != camera.position.y || previous.z != camera.position.z) {
        if (auto* physics = simulation_.physics_world())
            physics->update_streaming(camera.position);
        if (!observer_ && scene::stream_render_cells(world_, camera.position))
            ++scene_revision_;
    }
}

void PlaySession::set_observer_camera(std::optional<scene::Camera> camera) {
    if (camera) {
        scene::validate_camera_clip(*camera);
    }
    if (scene::stream_render_cells(world_, camera ? camera->position : world_.camera.position)) {
        ++scene_revision_;
    }
    observer_ = std::move(camera);
    ++camera_revision_;
}

void PlaySession::enable_collision_walk() {
    if (!has_player()) {
        throw std::logic_error("Collision Walk requires a player.");
    }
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
        world->set_character_velocity(*walking_character_, controls_->walk(camera));
        if (yaw != camera.yaw || pitch != camera.pitch) {
            ++camera_revision_;
        }
        walking_advanced_ = true;
    } else if (controls_->step(camera, elapsed)) {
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
    if (simulation_changed_) {
        // Preserve the host camera while sampling live animation and sky clocks.
        auto const camera = world_.camera;
        if (animation_cache_ && scene::update_animation_world(world_, *animation_cache_, database_, animation_, clock ? &*clock : nullptr,
                                                              settings().camera_clipping())) {
            ++cached_pose_updates_;
            world_.camera = camera;
            published_clock_ = clock;
            simulation_changed_ = false;
            ++scene_revision_;
            return;
        }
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
        auto next = scene::extract_render_world(level(), database_, &animation_, nullptr, {.clipping = settings().camera_clipping()},
                                                particle_time_, cloth, particle_extraction_, &animation_cache_);
        published_clock_ = clock;
        next.camera = camera;
        next.camera_entity = world_.camera_entity;
        next.terrain_cell_proxies = world_.terrain_cell_proxies;
        scene::stream_render_cells(next, observer_ ? observer_->position : next.camera.position);
        world_ = std::move(next);
        simulation_changed_ = false;
        ++scene_revision_;
        return;
    }

    bool const sky_changed = world_.environment.celestial && clock && clock != published_clock_;
    if (sky_changed) {
        scene::update_sky_clock(world_, *clock);
        published_clock_ = clock;
    }
    auto const& position = world_.camera.position;
    bool const  moved = position.x != previous_position.x || position.y != previous_position.y || position.z != previous_position.z;
    if ((moved && !observer_ && scene::stream_render_cells(world_, position)) || sky_changed) {
        ++scene_revision_;
    }
}
} // namespace tajs::runtime
