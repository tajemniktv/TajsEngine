#include "engine/assets/animation_retarget.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace tajs::assets {
namespace {
using namespace DirectX;

float length(FXMVECTOR value) { return XMVectorGetX(XMVector3Length(value)); }
float dot(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }

struct Bones {
    XMFLOAT3 upper, lower;
    XMFLOAT4 root_rotation, middle_rotation;
};

Bones chain_bones(AnimationSetAsset const& rig, TwoBoneChain chain) {
    validate_animation_set(rig);
    auto const& root = rig.nodes.at(chain.root);
    auto const& middle = rig.nodes.at(chain.middle);
    auto const& end = rig.nodes.at(chain.end);
    auto const  rigid = [](AnimationNode const& node) {
        return !node.matrix_authored && node.scale.x == 1 && node.scale.y == 1 && node.scale.z == 1;
    };
    if (middle.parent != chain.root || end.parent != chain.middle || !rigid(root) || !rigid(middle) || !rigid(end)) {
        throw std::invalid_argument("Two-bone IK requires three consecutive rigid TRS nodes.");
    }
    float const a = length(XMLoadFloat3(&middle.translation));
    float const b = length(XMLoadFloat3(&end.translation));
    if (!(a > 0 && b > 0 && std::isfinite(a + b))) {
        throw std::invalid_argument("Two-bone IK requires finite nonzero bone lengths.");
    }
    return {middle.translation, end.translation, root.rotation, middle.rotation};
}

XMVECTOR forward(Bones const& bones) {
    auto const lower = XMVector3Rotate(XMLoadFloat3(&bones.lower), XMQuaternionNormalize(XMLoadFloat4(&bones.middle_rotation)));
    return XMVector3Rotate(XMVectorAdd(XMLoadFloat3(&bones.upper), lower), XMQuaternionNormalize(XMLoadFloat4(&bones.root_rotation)));
}

// Swing the rest direction onto the solved bone while retaining the rig's
// rest twist. Straight and antiparallel directions need no cross normalization.
XMVECTOR aim(XMFLOAT3 const& bone, XMFLOAT4 const& rest, FXMVECTOR direction) {
    auto const  rotation = XMQuaternionNormalize(XMLoadFloat4(&rest));
    auto const  a = XMVector3Normalize(XMVector3Rotate(XMLoadFloat3(&bone), rotation));
    auto const  b = XMVector3Normalize(direction);
    auto const  cross = XMVector3Cross(a, b);
    float const sine = length(cross);
    float const cosine = dot(a, b);
    if (sine < 1e-6F && cosine >= 0) {
        return rotation;
    }
    auto const axis = sine < 1e-6F ? XMVector3Orthogonal(a) : cross;
    auto const swing = XMQuaternionRotationAxis(axis, std::atan2(sine, cosine));
    return XMQuaternionNormalize(XMQuaternionMultiply(rotation, swing));
}

TwoBonePose solve(Bones bones, FXMVECTOR goal, FXMVECTOR pole) {
    float const reach = length(goal);
    if (!std::isfinite(reach) || !std::isfinite(length(pole))) {
        throw std::invalid_argument("Two-bone IK requires finite goal and pole offsets.");
    }
    auto const direction = reach > 0 ? XMVector3Normalize(goal) : XMVectorSet(1, 0, 0, 0);
    auto       bend = XMVectorSubtract(pole, XMVectorScale(direction, dot(direction, pole)));
    if (length(bend) <= 1e-6F * std::max(1.F, length(pole))) {
        bend = XMVector3Orthogonal(direction);
    }
    bend = XMVector3Normalize(bend);
    double const a = length(XMLoadFloat3(&bones.upper));
    double const b = length(XMLoadFloat3(&bones.lower));
    double const distance = std::clamp(static_cast<double>(reach), std::abs(a - b), a + b);
    // Project the intersection of the two reach spheres onto the goal axis.
    double const axial = distance == 0 ? 0 : (a * a - b * b + distance * distance) / (2 * distance);
    double const radial = std::sqrt(std::max(0., a * a - axial * axial));
    auto const   elbow = XMVectorAdd(XMVectorScale(direction, static_cast<float>(axial)), XMVectorScale(bend, static_cast<float>(radial)));
    auto const   forearm = XMVectorSubtract(XMVectorScale(direction, static_cast<float>(distance)), elbow);
    auto const   root = aim(bones.upper, bones.root_rotation, elbow);
    auto const   middle = aim(bones.lower, bones.middle_rotation, XMVector3InverseRotate(forearm, root));
    XMStoreFloat4(&bones.root_rotation, root);
    XMStoreFloat4(&bones.middle_rotation, middle);
    TwoBonePose pose{bones.root_rotation, bones.middle_rotation, {}};
    XMStoreFloat3(&pose.end_offset, forward(bones));
    return pose;
}

void append_rotation(AnimationTrack& track, float time, XMFLOAT4 value) {
    auto& keys = track.values;
    if (!keys.empty()) {
        auto const offset = keys.size() - 4U;
        if (value.x * keys[offset] + value.y * keys[offset + 1U] + value.z * keys[offset + 2U] + value.w * keys[offset + 3U] < 0) {
            value = {-value.x, -value.y, -value.z, -value.w};
        }
    }
    track.times.push_back(time);
    keys.insert(keys.end(), {value.x, value.y, value.z, value.w});
}
} // namespace

TwoBonePose solve_two_bone_ik(AnimationSetAsset const& rig, TwoBoneChain chain, XMFLOAT3 goal, XMFLOAT3 pole) {
    return solve(chain_bones(rig, chain), XMLoadFloat3(&goal), XMLoadFloat3(&pole));
}

RetargetedChain retarget_two_bone_clip(AnimationSetAsset const& source, std::uint32_t clip, TwoBoneChain from,
                                       AnimationSetAsset const& target, TwoBoneChain to, unsigned samples_per_second) {
    auto const  rest = chain_bones(source, from);
    auto const  destination = chain_bones(target, to);
    auto const& input = source.clips.at(clip);
    auto const  intervals = std::ceil(static_cast<double>(input.duration_seconds) * samples_per_second);
    if (samples_per_second == 0 || intervals > 65535) {
        throw std::invalid_argument("Retargeting requires a positive sample rate and at most 65536 keys per track.");
    }
    std::vector<AnimationTrack const*> channels;
    for (auto const& track : input.tracks) {
        if (track.target == AnimationTarget::Node && (track.index == from.root || track.index == from.middle || track.index == from.end) &&
            (track.property == "translation" || track.property == "rotation" || track.property == "scale")) {
            channels.push_back(&track);
        }
    }
    RetargetedChain result;
    result.clip.name = input.name + " (retargeted)";
    result.clip.key = "retargeted/" + input.key;
    result.clip.duration_seconds = input.duration_seconds;
    for (auto node : {to.root, to.middle}) {
        result.clip.tracks.push_back(
            {.target = AnimationTarget::Node, .index = node, .property = "rotation", .components = 4, .times = {}, .values = {}});
    }
    auto const count = static_cast<unsigned>(intervals);
    for (unsigned i = 0; i <= count; ++i) {
        auto const time = i == count ? input.duration_seconds : static_cast<float>(static_cast<double>(input.duration_seconds) * i / count);
        auto       pose = rest;
        for (auto const* track : channels) {
            std::array<float, 4> key{};
            sample_animation_track(*track, time, key);
            if (track->property == "scale" && (key[0] != 1 || key[1] != 1 || key[2] != 1)) {
                throw std::invalid_argument("Two-bone retargeting does not support animated scale.");
            }
            if (track->property == "rotation" && track->index != from.end) {
                auto& rotation = track->index == from.root ? pose.root_rotation : pose.middle_rotation;
                rotation = {key[0], key[1], key[2], key[3]};
            } else if (track->property == "translation" && track->index != from.root) {
                auto& offset = track->index == from.middle ? pose.upper : pose.lower;
                offset = {key[0], key[1], key[2]};
            }
        }
        auto const goal = forward(pose);
        auto const pole = XMVector3Rotate(XMLoadFloat3(&pose.upper), XMQuaternionNormalize(XMLoadFloat4(&pose.root_rotation)));
        auto const solved = solve(destination, goal, pole);
        append_rotation(result.clip.tracks[0], time, solved.root_rotation);
        append_rotation(result.clip.tracks[1], time, solved.middle_rotation);
        Bones const copied{destination.upper, destination.lower, pose.root_rotation, pose.middle_rotation};
        result.maximum_copied_error_m = std::max(result.maximum_copied_error_m, length(XMVectorSubtract(forward(copied), goal)));
        result.maximum_solved_error_m =
            std::max(result.maximum_solved_error_m, length(XMVectorSubtract(XMLoadFloat3(&solved.end_offset), goal)));
    }
    return result;
}
} // namespace tajs::assets
