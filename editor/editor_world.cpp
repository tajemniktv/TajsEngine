#include "editor/editor_world.h"

#include "engine/scene/components.h"
#include <stdexcept>

namespace tajs::editor {
void EditorWorld::synchronize(scene::SceneDocument const& document, assets::AssetDatabase const& database) {
    auto const* environment = scene::authored_environment(document);
    auto const  clock = environment && scene::environment_sky(*environment, database) ? environment->sky_clock : std::nullopt;
    if (clock != authored_clock_ || document.active_environment != clock_entity_) {
        clock_entity_ = document.active_environment;
        authored_clock_ = clock_ = clock;
        minutes_ = 0.0;
        sky_finished_ = false;
        if (sky_playing()) {
            play_sky(true);
        }
        ++revision_.sky;
    }
    has_particles_ = document.registry().count<scene::ParticleEmitterComponent>() != 0;
    if (!has_particles_) {
        particles_playing_ = false;
        particle_time_ = {};
    }
}

void EditorWorld::advance(std::uint64_t update, float elapsed) {
    if (last_update_ == update) {
        return;
    }
    last_update_ = update;
    if (frozen_ || elapsed == 0.F) {
        return;
    }
    if (animation_.advance(elapsed)) {
        ++revision_.pose;
    }
    if (authored_clock_ && sky_playing()) {
        minutes_ += static_cast<double>(elapsed) * authored_clock_->minutes_per_second;
        auto start = *authored_clock_;
        start.playing = true;
        auto const next = scene::advance_sky_clock(start, minutes_);
        if (clock_ != next) {
            clock_ = next;
            sky_finished_ = !next.playing;
            ++revision_.sky;
        }
    }
    if (particles_playing_) {
        using namespace std::chrono;
        if (elapsed >= duration<float>(nanoseconds::max() - particle_time_).count()) {
            throw std::overflow_error("Particle preview exceeded its time range.");
        }
        particle_time_ += duration_cast<nanoseconds>(duration<float>(elapsed));
        ++revision_.particles;
    }
}

void EditorWorld::play(scene::EntityId player, bool playing) {
    animation_.play(player, playing);
    ++revision_.pose;
}

void EditorWorld::seek(scene::EntityId player, float seconds) {
    animation_.seek(player, seconds);
    animation_.play(player, false);
    ++revision_.pose;
    ++revision_.cut;
}

void EditorWorld::reset_pose(scene::EntityId player, scene::AnimationPlayerComponent const& authored) {
    animation_.select_clip(player, authored.clip);
    seek(player, authored.time_seconds);
}

void EditorWorld::play_sky(bool playing) {
    if (!authored_clock_) {
        throw std::invalid_argument("Enable the active Environment's sky clock to preview it.");
    }
    if (playing && sky_finished_) {
        minutes_ = 0.0;
    }
    auto start = *authored_clock_;
    start.playing = playing;
    clock_ = scene::advance_sky_clock(start, minutes_);
    sky_finished_ = playing && !clock_->playing;
    ++revision_.sky;
}

void EditorWorld::play_particles(bool playing) {
    if (playing && !has_particles_) {
        throw std::invalid_argument("Add a Particle Emitter to preview particles.");
    }
    particles_playing_ = playing;
}

void EditorWorld::reset(scene::SceneDocument const& document) {
    for (auto const& player : playback()) {
        if (player.clip_count && document.has<scene::AnimationPlayerComponent>(player.entity)) {
            reset_pose(player.entity, document.get<scene::AnimationPlayerComponent>(player.entity));
        }
    }
    clock_ = authored_clock_;
    if (clock_) {
        clock_->playing = false;
    }
    minutes_ = 0.0;
    particle_time_ = {};
    particles_playing_ = sky_finished_ = frozen_ = false;
    ++revision_.pose;
    ++revision_.sky;
    ++revision_.particles;
    ++revision_.cut;
}
} // namespace tajs::editor
