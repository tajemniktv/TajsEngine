#pragma once

#include "engine/entity_graph/entity_graph.h"

namespace tajs::scene {
// Reserve simulation state independently of the current animation sample.
// A bound node can override its visibility, but never a disabled layer or
// the visibility of an unbound ancestor.
inline bool can_simulate_effect(EntityWorld const& graph, EntityId entity) {
    if (!entity_layer_active(graph, entity)) {
        return false;
    }
    for (; entity; entity = graph.get<ParentComponent>(entity).entity) {
        if (auto const* visibility = graph.try_get<VisibilityComponent>(entity); visibility && !visibility->visible) {
            auto const* node = graph.try_get<AnimationNodeComponent>(entity);
            if (!node || !node->apply_transform) {
                return false;
            }
        }
    }
    return true;
}
} // namespace tajs::scene
