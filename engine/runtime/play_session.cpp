#include "engine/runtime/play_session.h"

#include "engine/scene/scene_instances.h"

#include <utility>

namespace tajs::runtime {
PlaySession::PlaySession(scene::SceneDocument const& root, assets::AssetDatabase const& database, scene::RenderSettings settings)
    : database_(database), settings_(settings),
      simulation_(scene::instantiate_scene(root, database_), {},
                  {.fixed = {[this](scene::SceneDocument&, FixedTick const& tick) {
                       if (controls_.step(world_.camera, tick.step)) {
                           ++camera_revision_;
                       }
                       animation_changed_ |= animation_.advance(std::chrono::duration<float>(tick.step).count());
                   }}}),
      world_(scene::extract_render_world(level(), database_, &animation_, &sky_bake_, nullptr, {.clipping = settings_.camera_clipping()})),
      requested_clock_(scene::scene_environment(level()).sky_clock) {
    if (!world_.camera_entity) {
        world_.camera.near_distance_m = settings_.camera_clipping().near_distance_m;
        world_.camera.far_distance_m = settings_.camera_clipping().far_distance_m;
        scene::validate_camera_clip(world_.camera);
    }
}

void PlaySession::advance(std::chrono::nanoseconds elapsed) {
    auto const previous_position = world_.camera.position;
    simulation_.advance(elapsed);

    auto const& clock = scene::scene_environment(level()).sky_clock;
    bool const  sky_changed = world_.environment.celestial && clock != requested_clock_;
    if (animation_changed_ || sky_bake_.ready() || (sky_changed && !sky_bake_.pending())) {
        auto next =
            scene::extract_render_world(level(), database_, &animation_, &sky_bake_, nullptr, {.clipping = settings_.camera_clipping()});
        requested_clock_ = clock;
        if (animation_changed_ || next.environment != world_.environment) {
            next.camera = world_.camera;
            scene::stream_render_cells(next, next.camera.position);
            world_ = std::move(next);
            animation_changed_ = false;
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
