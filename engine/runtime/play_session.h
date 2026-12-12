#pragma once

#include "engine/runtime/level_simulation.h"
#include "engine/runtime/player_controls.h"
#include "engine/scene/animation.h"
#include "engine/scene/render_settings.h"
#include "engine/scene/render_world.h"
#include "engine/scene/sky_bake_queue.h"

#include <chrono>
#include <cstdint>
#include <optional>

namespace tajs::runtime {
// Owns a disposable live ECS world and presentation state on the calling thread.
// The starting Scene and catalog may be saved data or the editor's current drafts.
class PlaySession {
public:
    PlaySession(scene::SceneDocument const& root, assets::AssetDatabase const& database, scene::RenderSettings settings = {});

    void advance(std::chrono::nanoseconds elapsed);
    void input(core::InputEvent const& event) { controls_.input(event); }
    [[nodiscard]] PlayerControls& controls() { return controls_; }
    [[nodiscard]] PlayerControls const& controls() const { return controls_; }

    [[nodiscard]] scene::SceneDocument const& level() const { return simulation_.level(); }
    [[nodiscard]] scene::RenderWorldSnapshot const& world() const { return world_; }
    [[nodiscard]] scene::RenderSettings const& settings() const { return settings_; }
    // Changes when the host needs to publish the render world again. Camera-only updates use world().camera.
    [[nodiscard]] std::uint64_t scene_revision() const { return scene_revision_; }
    [[nodiscard]] std::uint64_t camera_revision() const { return camera_revision_; }

private:
    assets::AssetDatabase const    database_;
    scene::RenderSettings const    settings_;
    scene::AnimationSystem         animation_;
    scene::SkyBakeQueue            sky_bake_;
    PlayerControls                 controls_;
    LevelSimulation                simulation_;
    scene::RenderWorldSnapshot     world_;
    std::optional<scene::SkyClock> requested_clock_;
    std::uint64_t                  scene_revision_ = 1;
    std::uint64_t                  camera_revision_ = 1;
    bool                           animation_changed_ = false;
};
} // namespace tajs::runtime
