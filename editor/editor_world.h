#pragma once

#include "engine/scene/animation.h"
#include "engine/scene/document.h"

#include <chrono>
#include <optional>

namespace tajs::editor {
// The editor thread owns playback for one evaluated Scene. Every viewport
// remembers which inputs it extracted, including when its last draw is still queued.
class EditorWorld {
public:
    struct Revision {
        std::uint64_t pose = 0, sky = 0, particles = 0, cut = 0;
        bool operator==(Revision const&) const = default;
    };

    void synchronize(scene::SceneDocument const& document, assets::AssetDatabase const& database);
    void advance(std::uint64_t update, float elapsed);
    void play(scene::EntityId player, bool playing);
    void seek(scene::EntityId player, float seconds);
    void reset_pose(scene::EntityId player, scene::AnimationPlayerComponent const& authored);
    void play_sky(bool playing);
    void play_particles(bool playing);
    void freeze(bool frozen) { frozen_ = frozen; }
    void reset(scene::SceneDocument const& document);

    [[nodiscard]] bool frozen() const { return frozen_; }
    [[nodiscard]] bool sky_playing() const { return clock_ && clock_->playing; }
    [[nodiscard]] bool particles_playing() const { return particles_playing_; }
    [[nodiscard]] bool has_particles() const { return has_particles_; }
    [[nodiscard]] bool sky_finished() const { return sky_finished_; }
    [[nodiscard]] bool playing() const { return !frozen_ && (sky_playing() || particles_playing_ || animation_.playing()); }
    [[nodiscard]] std::vector<scene::AnimationPlayback> playback() const { return animation_.playback(); }
    [[nodiscard]] Revision revision() const { return revision_; }
    [[nodiscard]] scene::SkyClock const* clock() const { return clock_ ? &*clock_ : nullptr; }
    [[nodiscard]] std::chrono::nanoseconds particle_time() const { return particle_time_; }

private:
    friend class SceneViewport;
    scene::AnimationSystem         animation_{scene::AnimationSystem::Playback::Manual};
    std::optional<std::uint64_t>   last_update_;
    Revision                       revision_;
    scene::EntityId                clock_entity_ = 0;
    std::optional<scene::SkyClock> authored_clock_, clock_;
    double                         minutes_ = 0.0;
    std::chrono::nanoseconds       particle_time_{};
    bool                           has_particles_ = false, particles_playing_ = false;
    bool                           frozen_ = false, sky_finished_ = false;
};
} // namespace tajs::editor
