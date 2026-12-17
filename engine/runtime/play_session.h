#pragma once

#include "engine/runtime/level_simulation.h"
#include "engine/runtime/player_controls.h"
#include "engine/scene/animation.h"
#include "engine/scene/render_settings.h"
#include "engine/scene/render_world.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::runtime {
// Owns a disposable live ECS world and presentation state on the calling thread.
// The starting Scene and catalog may be saved data or the editor's current drafts.
class PlaySession {
public:
    PlaySession(scene::SceneDocument const& root, assets::AssetDatabase const& database, scene::RenderExtraction extraction = {});

    void advance(std::chrono::nanoseconds elapsed);
    // Both calls reuse the live session's fixed-step physics world.
    physics::PhysicsWorld& enable_physics();
    void enable_collision_walk();
    // Adopt a host-controlled camera without changing the live Scene or its authored camera.
    void set_preview_camera(scene::Camera const& camera);
    void set_light_intensity(scene::EntityId id, float intensity);
    // The host supplies the stable authored Scene ID. Restore builds a fresh
    // session, with new ECS and physics handles and no inherited held input.
    [[nodiscard]] std::string save_state(assets::AssetId root_scene) const;
    [[nodiscard]] static std::unique_ptr<PlaySession> restore_state(std::string_view bytes, assets::AssetId root_scene,
                                                                    scene::SceneDocument const& root, assets::AssetDatabase const& database,
                                                                    scene::RenderExtraction extraction = {});
    void transition_animation(scene::EntityId player, std::uint32_t clip, float duration_seconds);
    [[nodiscard]] std::vector<scene::AnimationPlayback> animation_playback() const { return animation_.playback(); }
    void input(core::InputEvent const& event) { controls_.input(event); }
    [[nodiscard]] PlayerControls& controls() { return controls_; }
    [[nodiscard]] PlayerControls const& controls() const { return controls_; }

    [[nodiscard]] scene::SceneDocument const& level() const { return simulation_.level(); }
    [[nodiscard]] std::uint64_t completed_fixed_ticks() const { return simulation_.completed_fixed_ticks(); }
    [[nodiscard]] scene::RenderWorldSnapshot const& world() const { return world_; }
    [[nodiscard]] scene::RenderSettings const& settings() const { return extraction_.settings; }
    [[nodiscard]] scene::RenderExtraction const& extraction() const { return extraction_; }
    // Changes when the host needs to publish the render world again. Camera-only updates use world().camera.
    [[nodiscard]] std::uint64_t cached_pose_updates() const { return cached_pose_updates_; }
    [[nodiscard]] std::uint64_t scene_revision() const { return scene_revision_; }
    [[nodiscard]] std::uint64_t camera_revision() const { return camera_revision_; }

private:
    void step_camera(std::chrono::nanoseconds elapsed);

    assets::AssetDatabase const                 database_;
    scene::RenderExtraction const               extraction_;
    scene::ParticleExtraction const             particle_extraction_;
    scene::AnimationSystem                      animation_;
    PlayerControls                              controls_;
    LevelSimulation                             simulation_;
    std::shared_ptr<scene::AnimationExtraction> animation_cache_;
    scene::RenderWorldSnapshot                  world_;
    std::optional<scene::SkyClock>              published_clock_;
    std::uint64_t                               scene_revision_ = 1;
    std::uint64_t                               cached_pose_updates_ = 0;
    std::uint64_t                               camera_revision_ = 1;
    std::chrono::nanoseconds                    particle_time_{};
    bool                                        particles_active_ = false;
    bool                                        cloth_active_ = false;
    bool                                        simulation_changed_ = false;
    std::optional<physics::CharacterId>         walking_character_;
    std::set<scene::EntityId>                   changed_lights_;
    bool                                        walking_advanced_ = false;
};
} // namespace tajs::runtime
