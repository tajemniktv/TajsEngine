#pragma once

#include "engine/assets/animation_asset.h"

namespace tajs::assets {
// Node indices are local to the supplied rig. The middle and end nodes
// must be direct children of the preceding node, with rigid TRS transforms.
struct TwoBoneChain {
    std::uint32_t root, middle, end;
};

struct TwoBonePose {
    DirectX::XMFLOAT4 root_rotation, middle_rotation;
    DirectX::XMFLOAT3 end_offset;
};

// Goal and bend pole are offsets from the chain root in its parent's frame.
// Unreachable goals clamp to the chain's reach. Bone lengths stay unchanged.
[[nodiscard]] TwoBonePose solve_two_bone_ik(AnimationSetAsset const& rig, TwoBoneChain chain, DirectX::XMFLOAT3 goal,
                                            DirectX::XMFLOAT3 pole);

struct RetargetedChain {
    AnimationClip clip;
    float         maximum_copied_error_m = 0;
    float         maximum_solved_error_m = 0;
};

// Transfers only the endpoint trajectory and bend side, assuming aligned
// root-parent frames. Returns detached local rotation tracks. Errors compare
// the sampled endpoint to copying the source rotations and to solving IK.
[[nodiscard]] RetargetedChain retarget_two_bone_clip(AnimationSetAsset const& source, std::uint32_t clip, TwoBoneChain from,
                                                     AnimationSetAsset const& target, TwoBoneChain to, unsigned samples_per_second = 30);
} // namespace tajs::assets
