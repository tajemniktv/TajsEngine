#pragma once

#include "engine/assets/asset_database.h"

#include <memory>
#include <span>
#include <vector>

namespace tajs::scene {
struct AnimationPlayback {
    EntityId        entity = 0;
    assets::AssetId source;
    std::uint32_t   clip = 0;
    float           time_seconds = 0;
    float           duration_seconds = 0;
    bool            playing = false;
    bool            loop = true;
};

// Transient state for one scene/view. evaluate() only modifies a resolved copy
// of the authored ECS world. Clips, skeletons and bind geometry stay immutable.
class AnimationSystem {
public:
    AnimationSystem();
    ~AnimationSystem();
    AnimationSystem(AnimationSystem&&) noexcept;
    AnimationSystem& operator=(AnimationSystem&&) noexcept;
    AnimationSystem(AnimationSystem const&) = delete;
    AnimationSystem& operator=(AnimationSystem const&) = delete;

    void evaluate(EntityWorld& graph, assets::AssetDatabase const& database);
    bool advance(float seconds);
    [[nodiscard]] bool playing() const;
    [[nodiscard]] std::vector<AnimationPlayback> playback() const;
    void play(EntityId player, bool value);
    void seek(EntityId player, float seconds);
    void select_clip(EntityId player, std::uint32_t clip);
    void reset();

    [[nodiscard]] std::shared_ptr<assets::MeshAsset const> mesh(EntityId entity, unsigned primitive,
                                                                std::shared_ptr<assets::MeshAsset const> const& source,
                                                                EntityTransforms const& transforms, bool world_space = false);
    [[nodiscard]] assets::SurfaceMaterial const& material(EntityId entity, assets::AssetId id,
                                                          assets::SurfaceMaterial const& authored) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace tajs::scene
