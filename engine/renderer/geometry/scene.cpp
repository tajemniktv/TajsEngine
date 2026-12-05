#include "engine/renderer/geometry/scene.h"

#include <utility>

namespace tajs::renderer {

Scene build_scene(const scene::SceneDocument &document) {
    return build_scene(document, scene::SceneTransforms(document));
}

Scene build_scene(const scene::SceneDocument &document, const scene::SceneTransforms &transforms) {
    auto world = scene::evaluate_world(document, transforms);
    return {std::move(world.sections), world.sun.direction_to_light, world.bounds.min, world.bounds.max};
}

} // namespace tajs::renderer
