#include "engine/runtime/play_session.h"

#include "engine/core/document_json.h"
#include "engine/runtime/play_preview.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace tajs::runtime {
namespace {
using namespace document_json;

double seconds(Json const& value) {
    if (!value.is_number() || !std::isfinite(value.get<double>()) || value.get<double>() < 0) {
        throw std::invalid_argument("Playback time must be finite and nonnegative.");
    }
    return value.get<double>();
}

Json clip_ref(assets::AnimationSetAsset const& source, std::uint32_t index) {
    return {{"index", index}, {"key", source.clips.at(index).key}};
}

std::uint32_t resolve_clip(assets::AnimationSetAsset const& source, Json const& ref) {
    require_fields(ref, {"index", "key"});
    auto const  index = read_unsigned<std::uint32_t>(ref.at("index"));
    auto const& key = ref.at("key").get_ref<std::string const&>();
    auto const& clips = source.clips;
    if (index < clips.size() && clips[index].key == key) {
        return index;
    }
    // Reimport can reorder clips. A unique source key survives the reorder.
    if (key.empty() || std::ranges::count(clips, key, &assets::AnimationClip::key) != 1) {
        throw std::invalid_argument("Saved animation clip cannot be resolved.");
    }
    auto const found = std::ranges::find(clips, key, &assets::AnimationClip::key);
    return static_cast<std::uint32_t>(found - clips.begin());
}

Json save_playback(scene::AnimationPlayback const& state, assets::AnimationSetAsset const& source) {
    Json value{{"entity", state.entity},
               {"source", assets::asset_id_string(state.source)},
               {"clip", clip_ref(source, state.clip)},
               {"time", state.time_seconds},
               {"playing", state.playing}};
    if (auto const& fade = state.transition) {
        value["fade"] = {{"from", clip_ref(source, fade->from_clip)},
                         {"time", fade->from_time_seconds},
                         {"duration", fade->duration_seconds},
                         {"elapsed", fade->elapsed_seconds}};
    }
    return value;
}

void restore_playback(scene::AnimationSystem& animation, scene::SceneDocument const& world, assets::AssetDatabase const& database,
                      Json const& values) {
    require_array(values);
    std::unordered_set<scene::EntityId> players;
    for (auto const& value : values) {
        require_fields(value, {"entity", "source", "clip", "time", "playing", "fade"});
        auto const  id = read_unsigned(value.at("entity"));
        auto const* player = world.try_get<scene::AnimationPlayerComponent>(id);
        if (!player || player->source != read_id(value.at("source")) || !players.insert(id).second) {
            throw std::invalid_argument("Saved animation player is missing, replaced or duplicated.");
        }
        auto const&                               source = *database.find(player->source)->get<assets::AnimationSetAsset>();
        std::optional<scene::AnimationTransition> fade;
        if (auto const it = value.find("fade"); it != value.end()) {
            require_fields(*it, {"from", "time", "duration", "elapsed"});
            fade = scene::AnimationTransition{.from_clip = resolve_clip(source, it->at("from")),
                                              .duration_seconds = read_number(it->at("duration")),
                                              .from_time_seconds = seconds(it->at("time")),
                                              .elapsed_seconds = seconds(it->at("elapsed"))};
        }
        animation.restore_clock(id, resolve_clip(source, value.at("clip")), seconds(value.at("time")), value.at("playing").get<bool>(),
                                fade);
    }
}
} // namespace

void PlaySession::set_light_intensity(scene::EntityId id, float intensity) {
    simulation_.set_light_intensity(id, intensity);
    changed_lights_.insert(id);
    simulation_changed_ = true;
}

std::string PlaySession::save_state(assets::AssetId root_scene) const {
    if (!root_scene) {
        throw std::invalid_argument("A runtime checkpoint requires a root Scene identity.");
    }
    auto const& camera = world_.camera;
    Json        result{{"play_state", 1U},
                       {"scene", assets::asset_id_string(root_scene)},
                       {"camera", world_.camera_entity},
                       {"position", {camera.position.x, camera.position.y, camera.position.z}},
                       {"yaw", camera.yaw},
                       {"pitch", camera.pitch},
                       {"walking", walking_character_.has_value()},
                       {"particle_ns", particle_time_.count()},
                       {"lights", Json::array()},
                       {"animations", Json::array()}};
    for (auto id : changed_lights_) {
        auto const& light = level().get<scene::LightComponent>(id);
        result["lights"].push_back(
            {{"entity", id}, {"kind", static_cast<unsigned>(light.kind)}, {"intensity", light.properties.intensity}});
    }
    for (auto const& state : animation_.playback()) {
        if (state.clip_count != 0) {
            result["animations"].push_back(save_playback(state, *database_.find(state.source)->get<assets::AnimationSetAsset>()));
        }
    }
    if (auto const* env = level().try_get<scene::Environment>(level().active_environment); env && env->sky_clock) {
        auto const& clock = *env->sky_clock;
        result["sky"] = {{"entity", level().active_environment}, {"date", clock.date}, {"hours", clock.hours}, {"playing", clock.playing}};
    }
    return result.dump();
}

std::unique_ptr<PlaySession> PlaySession::restore_state(std::string_view bytes, assets::AssetId root_scene,
                                                        scene::SceneDocument const& root, assets::AssetDatabase const& database,
                                                        scene::RenderSettings settings) {
    using namespace document_json;
    try {
        auto const value = parse_json(bytes);
        require_fields(
            value, {"play_state", "scene", "camera", "position", "yaw", "pitch", "walking", "particle_ns", "lights", "animations", "sky"});
        if (read_unsigned(value.at("play_state")) != 1 || read_id(value.at("scene")) != root_scene) {
            throw std::invalid_argument("Checkpoint version or root Scene does not match.");
        }
        auto        session = std::make_unique<PlaySession>(root, database, settings);
        auto const& position = value.at("position");
        if (session->world_.camera_entity != read_unsigned(value.at("camera")) || !position.is_array() || position.size() != 3U) {
            throw std::invalid_argument("Saved camera is missing or invalid.");
        }
        auto& camera = session->world_.camera;
        camera.position = {read_number(position[0]), read_number(position[1]), read_number(position[2])};
        camera.yaw = read_number(value.at("yaw"));
        camera.pitch = read_number(value.at("pitch"));
        scene::validate_camera_clip(camera);
        // Cloth can create physics at the authored camera before the saved
        // pose is known. A stationary restored camera may never issue a move.
        if (auto* physics = session->simulation_.physics_world()) {
            physics->update_streaming(camera.position);
        }
        session->particle_time_ = std::chrono::nanoseconds{read_unsigned<std::int64_t>(value.at("particle_ns"))};
        require_array(value.at("lights"));
        for (auto const& saved : value.at("lights")) {
            require_fields(saved, {"entity", "kind", "intensity"});
            auto const  id = read_unsigned(saved.at("entity"));
            auto const* light = session->level().try_get<scene::LightComponent>(id);
            if (!light || static_cast<unsigned>(light->kind) != read_unsigned(saved.at("kind")) || session->changed_lights_.contains(id)) {
                throw std::invalid_argument("Saved light is missing, replaced or duplicated.");
            }
            session->set_light_intensity(id, read_number(saved.at("intensity")));
        }
        if (auto const sky = value.find("sky"); sky != value.end()) {
            require_fields(*sky, {"entity", "date", "hours", "playing"});
            session->simulation_.set_sky_time(read_unsigned(sky->at("entity")), read_unsigned<std::uint32_t>(sky->at("date")),
                                              read_number(sky->at("hours")), sky->at("playing").get<bool>());
            // The first restored frame must use the saved sky, even when the
            // initial session constructor already published its authored sky.
            session->sky_bake_.reset();
        }
        restore_playback(session->animation_, session->level(), session->database_, value.at("animations"));
        session->simulation_changed_ = true;
        session->advance(std::chrono::nanoseconds::zero());
        if (value.at("walking").get<bool>()) {
            session->enable_collision_walk();
        }
        return session;
    } catch (Json::exception const& error) {
        throw std::invalid_argument(std::string("Invalid runtime checkpoint. ") + error.what());
    }
}
PlayPreview::PlayPreview(assets::AssetId id, std::shared_ptr<scene::SceneDocument const> root,
                         std::shared_ptr<assets::AssetDatabase const> database, scene::RenderSettings settings)
    : id_(id), root_(std::move(root)), database_(std::move(database)) {
    if (!id_ || !root_ || !database_) {
        throw std::invalid_argument("Play needs a Scene ID, root draft and asset catalog.");
    }
    owned_ = std::make_unique<PlaySession>(*root_, *database_, settings);
}

void PlayPreview::save() {
    if (!supports_checkpoint()) {
        throw std::logic_error("A borrowed session has no draft for checkpoint restore.");
    }
    checkpoint_ = session().save_state(id_);
}

bool PlayPreview::restore() {
    if (!saved()) {
        return false;
    }
    owned_ = PlaySession::restore_state(checkpoint_, id_, *root_, *database_, session().settings());
    return true;
}
} // namespace tajs::runtime
