#include "engine/assets/animation_edit.h"

#include "engine/assets/asset_database.h"

#include <cmath>
#include <stdexcept>
#include <utility>

namespace tajs::assets {
namespace {
std::size_t key_offset(AnimationTrack const& track, std::size_t key) {
    auto const cubic = track.interpolation == AnimationInterpolation::CubicSpline;
    if (key >= track.times.size() || track.components == 0 ||
        track.values.size() != track.times.size() * (cubic ? 3U : 1U) * track.components) {
        throw std::invalid_argument("Animation key does not match the track.");
    }
    return (cubic ? key * 3U + 1U : key) * track.components;
}
} // namespace

bool editable_animation_track(AnimationTrack const& track) {
    return track.target == AnimationTarget::Node && !track.times.empty() && track.components <= 4U &&
           (track.property == "translation" || track.property == "rotation" || track.property == "scale" || track.property == "weights");
}

std::span<float const> animation_key_values(AnimationTrack const& track, std::size_t key) {
    return std::span(track.values).subspan(key_offset(track, key), track.components);
}

bool edit_animation_key(AssetDatabase& database, AssetId animation, AnimationKeyEdit const& edit, float value) {
    auto const* record = database.find(animation);
    auto const* source = record ? record->get<AnimationSetAsset>() : nullptr;
    if (!source || record->revision != edit.revision) {
        throw std::invalid_argument("Animation changed. Select the key again.");
    }
    if (record->import_provenance || !record->source.empty()) {
        throw std::invalid_argument("Make an editable animation copy before changing imported keys.");
    }
    auto const& clip = source->clips.at(edit.clip);
    auto const& track = clip.tracks.at(edit.track);
    if (!std::isfinite(value) || !editable_animation_track(track) || edit.key >= track.times.size() ||
        (edit.component && *edit.component >= track.components)) {
        throw std::invalid_argument("Choose a supported animation key and enter a finite number.");
    }
    auto  next = *source;
    auto& changed = next.clips[edit.clip].tracks[edit.track];
    if (!edit.component) {
        if (value == track.times[edit.key]) {
            return false;
        }
        if (value < 0 || value > clip.duration_seconds || (edit.key && value <= track.times[edit.key - 1U]) ||
            (edit.key + 1U < track.times.size() && value >= track.times[edit.key + 1U])) {
            throw std::invalid_argument("Key time must stay inside the clip and between neighboring keys.");
        }
        changed.times[edit.key] = value;
    } else {
        auto values = std::span(changed.values).subspan(key_offset(track, edit.key), track.components);
        if (values[*edit.component] == value) {
            return false;
        }
        values[*edit.component] = value;
        if (track.property == "rotation") {
            double length_squared = 0;
            for (float channel : values) {
                length_squared += static_cast<double>(channel) * channel;
            }
            if (length_squared == 0) {
                throw std::invalid_argument("A rotation quaternion must have nonzero length.");
            }
            double const length = std::sqrt(length_squared);
            for (auto& channel : values) {
                channel = static_cast<float>(channel / length);
            }
        }
    }
    database.replace(animation, std::move(next));
    return true;
}
} // namespace tajs::assets
