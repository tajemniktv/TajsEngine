#pragma once

#include "engine/assets/asset_database.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace tajs::scene {
struct AnimationLayout;
struct AnimationTransition {
    std::uint32_t from_clip = 0;
    float         duration_seconds = 0;
    double        from_time_seconds = 0;
    double        elapsed_seconds = 0;
    [[nodiscard]] float weight() const { return duration_seconds > 0 ? static_cast<float>(elapsed_seconds / duration_seconds) : 1.F; }
};

struct AnimationPlayback {
    EntityId                           entity = 0;
    assets::AssetId                    source;
    std::uint32_t                      clip = 0;
    double                             time_seconds = 0;
    float                              duration_seconds = 0;
    bool                               playing = false;
    bool                               loop = true;
    std::size_t                        clip_count = 0;
    std::optional<AnimationTransition> transition{};
};

// Transient state for one scene/view. evaluate() only modifies a resolved copy
// of the authored ECS world. Clips, skeletons and bind geometry stay immutable.
class AnimationSystem {
public:
    enum class Playback { Authored, Manual };
    explicit AnimationSystem(Playback playback = Playback::Authored);
    ~AnimationSystem();
    AnimationSystem(AnimationSystem&&) noexcept;
    AnimationSystem& operator=(AnimationSystem&&) noexcept;
    AnimationSystem(AnimationSystem const&) = delete;
    AnimationSystem& operator=(AnimationSystem const&) = delete;

    // Only supply a layout for the same resolved topology and source catalog.
    void evaluate(EntityWorld& graph, assets::AssetDatabase const& database, std::shared_ptr<AnimationLayout const> const& layout = {});
    [[nodiscard]] bool player_owned(EntityId entity) const;
    bool advance(float seconds);
    [[nodiscard]] bool playing() const;
    [[nodiscard]] std::vector<AnimationPlayback> playback() const;
    void play(EntityId player, bool value);
    void seek(EntityId player, float seconds);
    void select_clip(EntityId player, std::uint32_t clip);
    // Starts playback of the destination. Both clips advance during a fade.
    // Seek or select_clip cancels the fade. A second fade must wait for completion.
    void transition(EntityId player, std::uint32_t clip, float duration_seconds);
    void restore_clock(EntityId player, std::uint32_t clip, double seconds, bool playing,
                       std::optional<AnimationTransition> const& transition);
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
