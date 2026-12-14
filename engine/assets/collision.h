#pragma once
#include "engine/assets/asset_database.h"
#include <future>

namespace tajs::assets {
struct CollisionShape;
struct CookedCollision {
    assets::SharedCollisionGeometry       geometry{};
    std::shared_ptr<CollisionShape const> native;
    unsigned                              parts{};
    bool                                  dynamic{};
    // Ray segment in asset coordinates. Returns a fraction in [0,1].
    [[nodiscard]] std::optional<float> cast(DirectX::XMFLOAT3 origin, DirectX::XMFLOAT3 delta) const;
};
using Collision = std::shared_ptr<CookedCollision const>;
using CollisionFuture = std::shared_future<Collision>;
CollisionFuture request_collision(assets::StaticMeshAsset const& asset, bool regenerate = false);
// Synchronous physics and bake consumers may claim a queued dependency.
// Explicit Mesh colliders use the selected authored mesh's full topology.
Collision require_collision(assets::StaticMeshAsset const& asset, bool authored_mesh = false);
}
