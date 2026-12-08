#include "engine/assets/animation_asset.h"
#include "engine/assets/material_animation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <unordered_map>

namespace tajs::assets {
namespace {
bool rotation_track(AnimationTrack const& track) { return track.target == AnimationTarget::Node && track.property == "rotation"; }

void normalize_rotation(std::span<float> value) {
    double length = 0;
    for (unsigned component = 0; component < 4U; ++component) {
        length += static_cast<double>(value[component]) * value[component];
    }
    if (!std::isfinite(length) || length < 1e-24) {
        throw std::invalid_argument("An animation produced a zero-length or nonfinite quaternion.");
    }
    float const scale = static_cast<float>(1.0 / std::sqrt(length));
    for (unsigned component = 0; component < 4U; ++component) {
        value[component] *= scale;
    }
}
} // namespace

void validate_animation_set(AnimationSetAsset const& animation) {
    constexpr std::size_t limit = (1ULL << 30U) / sizeof(float);
    if (animation.nodes.empty() || animation.nodes.size() > limit / 32U) {
        throw std::invalid_argument("An animation set needs a bounded, nonempty node hierarchy.");
    }
    std::vector<std::uint8_t> visited(animation.nodes.size());
    for (std::size_t index = 0; index < animation.nodes.size(); ++index) {
        auto const& node = animation.nodes[index];
        auto const  finite3 = [](DirectX::XMFLOAT3 const& value) {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        };
        auto const*          matrix = &node.local_transform._11;
        std::array<float, 4> rotation{node.rotation.x, node.rotation.y, node.rotation.z, node.rotation.w};
        normalize_rotation(rotation);
        if ((node.parent && *node.parent >= animation.nodes.size()) || (node.skin && *node.skin >= animation.skins.size()) ||
            (node.camera && *node.camera >= animation.camera_count) || (node.light && *node.light >= animation.light_count) ||
            !std::isfinite(node.light_intensity) || node.light_intensity < 0 || !finite3(node.translation) || !finite3(node.scale) ||
            !std::all_of(
                matrix, matrix + 16U, [](float value) { return std::isfinite(value); }) ||
            !std::ranges::all_of(node.morph_weights, [](float value) { return std::isfinite(value); })) {
            throw std::invalid_argument("An animation rest node has an invalid transform, parent, skin, or morph weight.");
        }
        std::vector<std::uint32_t>   chain;
        std::optional<std::uint32_t> current = static_cast<std::uint32_t>(index);
        while (current && visited[*current] == 0U) {
            visited[*current] = 1U;
            chain.push_back(*current);
            current = animation.nodes[*current].parent;
            if (current && *current >= animation.nodes.size()) {
                throw std::invalid_argument("An animation parent index is out of bounds.");
            }
        }
        if (current && visited[*current] == 1U) {
            throw std::invalid_argument("An animation hierarchy contains a cycle.");
        }
        for (auto const node_index : chain) {
            visited[node_index] = 2U;
        }
    }
    for (auto const& skin : animation.skins) {
        if (skin.joints.empty() || skin.joints.size() != skin.inverse_bind_matrices.size()) {
            throw std::invalid_argument("A skin needs matching joints and inverse bind matrices.");
        }
        std::unordered_set<std::uint32_t> unique;
        for (std::size_t joint = 0; joint < skin.joints.size(); ++joint) {
            auto const* matrix = &skin.inverse_bind_matrices[joint]._11;
            if (skin.joints[joint] >= animation.nodes.size() || !unique.insert(skin.joints[joint]).second ||
                !std::all_of(matrix, matrix + 16U, [](float value) { return std::isfinite(value); })) {
                throw std::invalid_argument("A skin has invalid or duplicate joints, or nonfinite inverse bind matrices.");
            }
        }
    }
    std::size_t remaining = limit;
    for (auto const& clip : animation.clips) {
        if (!std::isfinite(clip.duration_seconds) || clip.duration_seconds < 0) {
            throw std::invalid_argument("An animation clip needs a finite, nonnegative duration.");
        }
        std::unordered_map<std::string, AnimationTrack const*> targets;
        for (auto const& track : clip.tracks) {
            auto const components = static_cast<std::size_t>(track.components);
            auto const segments = track.interpolation == AnimationInterpolation::CubicSpline ? 3U : 1U;
            auto const key = std::to_string(static_cast<unsigned>(track.target)) + "/" + std::to_string(track.index) + "/" + track.property;
            auto const [existing, inserted] = targets.try_emplace(key, &track);
            if (!inserted) {
                auto const& previous = *existing->second;
                // Khronos AnimationPointerUVs repeats four identical material
                // pointer channels. Preserve every channel and accept only
                // exact, idempotent assignments; differing curves are ambiguous.
                if (track.target != AnimationTarget::Material || previous.interpolation != track.interpolation ||
                    previous.components != track.components || previous.times != track.times || previous.values != track.values) {
                    throw std::invalid_argument("Conflicting duplicate animation target: " + key);
                }
            }
            if (track.target > AnimationTarget::Material || track.interpolation > AnimationInterpolation::CubicSpline || components == 0U ||
                components > 65536U || track.times.empty() || track.times.size() > remaining / (components * segments + 1U) ||
                track.values.size() != track.times.size() * components * segments || track.property.empty() ||
                (segments == 3U && track.times.size() < 2U) ||
                (track.target == AnimationTarget::Node && track.index >= animation.nodes.size()) ||
                (track.target == AnimationTarget::Material && track.index >= animation.materials.size()) ||
                (track.target == AnimationTarget::Camera && track.index >= animation.camera_count) ||
                (track.target == AnimationTarget::Light && track.index >= animation.light_count) ||
                !std::ranges::all_of(track.values, [](float value) { return std::isfinite(value); })) {
                throw std::invalid_argument("An animation track has invalid targets, interpolation, keys, or value storage.");
            }
            remaining -= track.values.size() + track.times.size();
            float previous = -1;
            for (auto const time : track.times) {
                if (!std::isfinite(time) || time < 0 || time <= previous || time > clip.duration_seconds) {
                    throw std::invalid_argument("Animation key times must increase strictly within the clip duration.");
                }
                previous = time;
            }
            if (track.target == AnimationTarget::Node) {
                auto const& node = animation.nodes[track.index];
                bool const  trs = track.property == "translation" || track.property == "rotation" || track.property == "scale";
                if ((!trs && track.property != "weights" && track.property != "visibility") || (trs && node.matrix_authored) ||
                    ((track.property == "translation" || track.property == "scale") && components != 3U) ||
                    (rotation_track(track) && components != 4U) ||
                    (track.property == "weights" && components != node.morph_weights.size()) ||
                    (track.property == "visibility" && (components != 1U || track.interpolation != AnimationInterpolation::Step))) {
                    throw std::invalid_argument("A node animation track disagrees with its target property's shape or interpolation.");
                }
                if (track.property == "visibility" &&
                    !std::ranges::all_of(track.values, [](float value) { return value == 0 || value == 1; })) {
                    throw std::invalid_argument("Animated visibility needs boolean STEP values.");
                }
            } else if (track.target == AnimationTarget::Material) {
                auto const expected = gltf_material_property_components(track.property);
                if (!expected || *expected != components) {
                    throw std::invalid_argument("Unsupported material animation property or shape: " + track.property);
                }
            } else if (track.target == AnimationTarget::Camera) {
                constexpr std::array<std::string_view, 8> paths{"perspective/yfov",   "perspective/aspectRatio", "perspective/znear",
                                                                "perspective/zfar",   "orthographic/xmag",       "orthographic/ymag",
                                                                "orthographic/znear", "orthographic/zfar"};
                if (components != 1U || std::ranges::find(paths, track.property) == paths.end()) {
                    throw std::invalid_argument("Unsupported camera animation property or shape: " + track.property);
                }
            } else if (track.target == AnimationTarget::Light) {
                constexpr std::array<std::string_view, 7> scalar_paths{
                    "color/0", "color/1", "color/2", "intensity", "range", "spot/innerConeAngle", "spot/outerConeAngle"};
                if ((track.property == "color" && components != 3U) ||
                    (track.property != "color" &&
                     (components != 1U || std::ranges::find(scalar_paths, track.property) == scalar_paths.end()))) {
                    throw std::invalid_argument("Unsupported light animation property or shape: " + track.property);
                }
            }
        }
    }
}

void sample_animation_track(AnimationTrack const& track, float const time_seconds, std::span<float> output) {
    auto const components = static_cast<std::size_t>(track.components);
    auto const segments = track.interpolation == AnimationInterpolation::CubicSpline ? 3U : 1U;
    if (components == 0U || output.size() < components || track.times.empty() || (rotation_track(track) && components != 4U) ||
        track.values.size() != track.times.size() * components * segments || !std::isfinite(time_seconds)) {
        throw std::invalid_argument("Cannot sample malformed animation storage or a nonfinite time.");
    }
    output = output.first(components);
    auto const copy_key = [&](std::size_t key) {
        auto const offset = (key * segments + (segments == 3U ? 1U : 0U)) * components;
        std::copy_n(track.values.data() + offset, components, output.data());
        if (rotation_track(track)) {
            normalize_rotation(output);
        }
    };
    if (time_seconds <= track.times.front()) {
        copy_key(0U);
        return;
    }
    if (time_seconds >= track.times.back()) {
        copy_key(track.times.size() - 1U);
        return;
    }
    auto const right =
        static_cast<std::size_t>(std::upper_bound(track.times.begin(), track.times.end(), time_seconds) - track.times.begin());
    auto const left = right - 1U;
    if (track.interpolation == AnimationInterpolation::Step) {
        copy_key(left);
        return;
    }
    float const duration = track.times[right] - track.times[left];
    float const t = (time_seconds - track.times[left]) / duration;
    auto const* a = track.values.data() + (left * segments + (segments == 3U ? 1U : 0U)) * components;
    auto const* b = track.values.data() + (right * segments + (segments == 3U ? 1U : 0U)) * components;
    if (segments == 3U) {
        float const t2 = t * t, t3 = t2 * t;
        for (std::size_t component = 0; component < components; ++component) {
            output[component] = (2 * t3 - 3 * t2 + 1) * a[component] + (t3 - 2 * t2 + t) * duration * a[components + component] +
                                (-2 * t3 + 3 * t2) * b[component] + (t3 - t2) * duration * (b - components)[component];
        }
    } else if (rotation_track(track)) {
        std::array<float, 4> qa{a[0], a[1], a[2], a[3]}, qb{b[0], b[1], b[2], b[3]};
        normalize_rotation(qa);
        normalize_rotation(qb);
        float dot = 0;
        for (unsigned component = 0; component < 4U; ++component) {
            dot += qa[component] * qb[component];
        }
        if (dot < 0) {
            dot = -dot;
            for (auto& component : qb) {
                component = -component;
            }
        }
        float wa = 1 - t, wb = t;
        if (dot < .9995F) {
            float const angle = std::acos(std::clamp(dot, -1.0F, 1.0F));
            float const inverse_sine = 1.0F / std::sin(angle);
            wa = std::sin((1 - t) * angle) * inverse_sine;
            wb = std::sin(t * angle) * inverse_sine;
        }
        for (unsigned component = 0; component < 4U; ++component) {
            output[component] = wa * qa[component] + wb * qb[component];
        }
    } else {
        for (std::size_t component = 0; component < components; ++component) {
            output[component] = (1 - t) * a[component] + t * b[component];
        }
    }
    if (rotation_track(track)) {
        normalize_rotation(output);
    }
    if (!std::ranges::all_of(output, [](float value) { return std::isfinite(value); })) {
        throw std::invalid_argument("Animation interpolation produced nonfinite output.");
    }
}
} // namespace tajs::assets
