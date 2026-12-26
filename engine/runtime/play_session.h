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
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::runtime {
enum class SessionMode { PlayWithPlayer, PlayWithoutPlayer, Simulate };

struct PlayVersion {
    std::uint64_t epoch = 0, sequence = 0, tick = 0, scene = 0, motion = 0;
    bool operator==(PlayVersion const&) const = default;
};

struct PlayPublication {
    PlayVersion   version;
    scene::Camera camera;
    scene::Camera listener;

    [[nodiscard]] scene::RenderWorldSnapshot snapshot() const;
    [[nodiscard]] scene::EntityId camera_id() const { return camera_entity; }
    [[nodiscard]] std::span<scene::EvaluatedStaticMeshSection const> sections() const;

private:
    friend class PlaySession;
    // The extraction's original camera may be older than this publication.
    // Only expose the shared geometry or a fully composed snapshot.
    std::shared_ptr<scene::RenderWorldSnapshot const> scene_data;
    scene::EntityId                                   camera_entity = 0;
};

// One cursor per live reader. Preparing a newer observation supersedes pending
// work, but only a successful submission advances the history predecessor.
class PlayReader {
public:
    [[nodiscard]] PlayVersion const& prepared() const { return prepared_; }
    [[nodiscard]] bool prepare(PlayVersion version, std::uint64_t active_epoch);
    [[nodiscard]] std::optional<std::uint64_t> submit(PlayVersion version, std::uint64_t active_epoch);

private:
    PlayVersion prepared_, submitted_;
};

// Owns a disposable live ECS world and presentation state on the calling thread.
// The starting Scene and catalog may be saved data or the editor's current drafts.
class PlaySession {
public:
    PlaySession(scene::SceneDocument const& root, assets::AssetDatabase const& database, scene::RenderExtraction extraction = {},
                SessionMode mode = SessionMode::PlayWithPlayer);

    void advance(std::chrono::nanoseconds elapsed);
    // Both calls reuse the live session's fixed-step physics world.
    physics::PhysicsWorld& enable_physics();
    void enable_collision_walk();
    // Adopt a host-controlled camera without changing the live Scene or its authored camera.
    void set_preview_camera(scene::Camera const& camera);
    // An observer changes visual residency only. The player retains collision demand and the gameplay listener.
    void set_observer_camera(std::optional<scene::Camera> camera);
    [[nodiscard]] std::optional<scene::Camera> const& observer_camera() const { return observer_; }
    void set_light_intensity(scene::EntityId id, float intensity);
    // The host supplies the stable authored Scene ID. Restore builds a fresh
    // session, with new ECS and physics handles and no inherited held input.
    [[nodiscard]] std::string save_state(assets::AssetId root_scene) const;
    [[nodiscard]] static std::unique_ptr<PlaySession> restore_state(std::string_view bytes, assets::AssetId root_scene,
                                                                    scene::SceneDocument const& root, assets::AssetDatabase const& database,
                                                                    scene::RenderExtraction extraction = {},
                                                                    SessionMode             mode = SessionMode::PlayWithPlayer);
    void transition_animation(scene::EntityId player, std::uint32_t clip, float duration_seconds);
    [[nodiscard]] std::vector<scene::AnimationPlayback> animation_playback() const { return animation_.playback(); }
    void input(core::InputEvent const& event) {
        if (controls_) {
            controls_->input(event);
        }
    }
    [[nodiscard]] SessionMode mode() const { return mode_; }
    [[nodiscard]] bool has_player() const { return controls_.has_value(); }
    [[nodiscard]] PlayerControls& controls() { return controls_.value(); }

    [[nodiscard]] scene::SceneDocument const& level() const { return simulation_.level(); }
    [[nodiscard]] std::uint64_t completed_fixed_ticks() const { return simulation_.completed_fixed_ticks(); }
    [[nodiscard]] scene::RenderWorldSnapshot const& world() const { return world_; }
    [[nodiscard]] PlayPublication publish();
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
    SessionMode const                           mode_;
    std::optional<PlayerControls>               controls_;
    std::optional<scene::Camera>                observer_;
    LevelSimulation                             simulation_;
    std::shared_ptr<scene::AnimationExtraction> animation_cache_;
    scene::RenderWorldSnapshot                  world_;
    PlayPublication                             publication_;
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
