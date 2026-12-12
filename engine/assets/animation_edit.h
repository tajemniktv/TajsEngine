#pragma once

#include "engine/assets/animation_asset.h"

#include <cstddef>

namespace tajs::assets {
class AssetDatabase;

struct AnimationKeyEdit {
    std::uint64_t           revision;
    std::size_t             clip, track, key;
    std::optional<unsigned> component{}; // Omitted to edit the key time.
};

[[nodiscard]] bool editable_animation_track(AnimationTrack const& track);
[[nodiscard]] std::span<float const> animation_key_values(AnimationTrack const& track, std::size_t key);
// Edits native copies only. A stale selection or invalid time never changes the database.
bool edit_animation_key(AssetDatabase& database, AssetId animation, AnimationKeyEdit const& edit, float value);
} // namespace tajs::assets
