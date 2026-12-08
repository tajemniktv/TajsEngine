#pragma once

#include "engine/core/asset_id.h"

#include <DirectXMath.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tajs::assets {
enum class AnimationInterpolation { Step, Linear, CubicSpline };
enum class AnimationTarget { Node, Camera, Light, Material };

struct AnimationTrack {
    AnimationTarget target = AnimationTarget::Node;
    std::uint32_t   index = 0;
    // Native node paths are translation, rotation, scale, weights and visibility.
    // Optical/material properties retain their glTF-relative JSON pointer.
    std::string            property;
    AnimationInterpolation interpolation = AnimationInterpolation::Linear;
    std::uint32_t          components = 0;
    std::vector<float>     times;
    // Cubic tracks store incoming tangent, value, outgoing tangent for each key.
    std::vector<float> values;
};

struct AnimationClip {
    std::string                 name, key;
    float                       duration_seconds = 0;
    std::vector<AnimationTrack> tracks;
};

struct AnimationNode {
    std::string                  name;
    std::optional<std::uint32_t> parent{};
    DirectX::XMFLOAT3            translation{};
    DirectX::XMFLOAT4            rotation{0, 0, 0, 1};
    DirectX::XMFLOAT3            scale{1, 1, 1};
    DirectX::XMFLOAT4X4          local_transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    bool                         matrix_authored = false;
    std::optional<std::uint32_t> skin{}, camera{}, light{};
    float                        light_intensity = 1; // Source candela/lux, including initially black lights.
    std::vector<float>           morph_weights;
};

struct AnimationSkin {
    std::string                      name;
    std::vector<std::uint32_t>       joints;
    std::vector<DirectX::XMFLOAT4X4> inverse_bind_matrices;
};

// Immutable animation/rig data shared by every placed instance. Node indices are
// scoped to a player hierarchy; they are not global entity IDs.
struct AnimationSetAsset {
    std::vector<AnimationNode> nodes;
    std::vector<AnimationSkin> skins;
    std::vector<AnimationClip> clips;
    // Source material indices resolve to native assets at import time.
    std::vector<AssetId> materials;
    std::uint32_t        camera_count = 0, light_count = 0;
};

void validate_animation_set(AnimationSetAsset const& animation);
void sample_animation_track(AnimationTrack const& track, float time_seconds, std::span<float> output);
} // namespace tajs::assets
