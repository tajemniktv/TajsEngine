#include "engine/renderer/emitters/lights.h"
#include "engine/scene/evaluated_world.h"
#include "engine/scene/native_level.h"
#include "engine/scene/primitive_authoring.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace DirectX;
using namespace tajs::scene;

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void near(XMFLOAT3 actual, XMFLOAT3 expected, const char *message) {
    const float distance = XMVectorGetX(XMVector3Length(XMLoadFloat3(&actual) - XMLoadFloat3(&expected)));
    require(distance < 0.0001f, message);
}

void near_matrix(FXMMATRIX actual, CXMMATRIX expected, const char *message) {
    for (unsigned row = 0; row < 4; ++row) {
        require(XMVector4NearEqual(actual.r[row], expected.r[row], XMVectorReplicate(0.0001f)), message);
    }
}

void set_basis(SceneObject &object, FXMMATRIX matrix) {
    XMStoreFloat4x4(&object.local_basis, matrix);
}

SceneObject &add(SceneDocument &document, XMFLOAT3 position, EntityId parent = 0) {
    auto &object = document.objects.emplace_back();
    object.id = allocate_entity_id(document);
    object.position = position;
    object.parent = parent;
    return object;
}

void verify_publication() {
    using namespace tajs::renderer;
    SceneDocument document;
    auto &group = add(document, {10, 20, 30});
    const auto group_id = group.id;
    set_basis(group, XMMatrixScaling(2, 3, 4) * XMMatrixRotationY(XM_PIDIV2));

    tajs::assets::AssetDatabase assets;
    auto &box = add(document, {2, 1, -1}, group_id);
    box.components.mesh_renderer = StaticMeshComponent{
        .mesh = ensure_primitive_asset(assets, tajs::assets::PrimitiveKind::Box),
        .scale = {1, 2, 4},
    };
    const auto box_id = box.id;
    auto &spot = add(document, {0, 1, 0}, box_id);
    const auto spotlight_id = spot.id;
    spot.components.light = LightComponent{.kind = LightKind::Spot};
    spot.components.light->properties.direction = {0, 0, 1};
    spot.components.light->properties.range = 8.25f;
    std::swap(document.objects.front(), document.objects.back());

    const SceneTransforms transforms(document);
    require(transforms.index(spotlight_id) == 0 && transforms.index(group_id) == 2,
            "Unordered scene rows must resolve to their stable entities.");
    near(transforms.position(1), {6, 23, 26}, "The child must inherit the parent's scaled rotation in world space.");
    const auto published = evaluate_world(document, assets);
    require(published.sections.size() == 1 && published.sections.front().id == box_id,
            "Only drawable geometry should enter scene instances.");
    near(published.bounds.min, {-2, 20, 25}, "The published minimum must bound transformed primitive geometry.");
    near(published.bounds.max, {14, 26, 27}, "The published maximum must bound transformed primitive geometry.");
    const auto lights = build_lights(published);
    require(lights.size() == 2, "The group contributes no analytic lights.");
    near(lights.back().position, {6, 26, 26}, "Lights inherit the parent transform, excluding mesh dimensions.");
    near(lights.back().direction, {1, 0, 0}, "Spot directions use the inherited world rotation.");
    require(lights.back().range == 8.25f, "Hierarchy scaling must preserve the authored photometric range.");

    const auto other_id = add(document, {-10, 2, 4}).id;
    set_basis(document.objects.back(), XMMatrixScaling(-2, 1, 3) * XMMatrixRotationZ(XM_PIDIV4));
    reparent(document, box_id, other_id);
    auto current = SceneTransforms(document);
    near_matrix(current.world(1), transforms.world(1), "A reparent must preserve the affine world transform.");
    near_matrix(current.world(0), transforms.world(0), "A reparent must preserve descendant transforms.");

    bool cycle_rejected = false;
    try {
        reparent(document, other_id, spotlight_id);
    } catch (const std::invalid_argument &) {
        cycle_rejected = true;
    }
    require(cycle_rejected && document.objects.back().parent == 0 && document.objects[1].parent == other_id,
            "Reject a cycle before changing the scene.");

    set_world_position(document, box_id, {0, 1, 2});
    current = SceneTransforms(document);
    near(current.position(1), {0, 1, 2}, "A world-space drag must convert through the parent basis.");
    near(current.position(0), {0, 4, 2}, "A world-space drag must carry the child along.");
    remove_entity(document, box_id);
    const SceneTransforms removed(document);
    require(!removed.index(box_id) && document.objects.front().parent == other_id,
            "Deleting a parent promotes its direct children to its own parent.");
    near_matrix(removed.world(0), current.world(0), "Promoted children must preserve their affine world transforms.");

    reparent(document, spotlight_id, 0);
    require(document.objects.front().parent == 0, "Root is a valid reparent destination.");
    near_matrix(SceneTransforms(document).world(0), removed.world(0), "Detaching must preserve the world transform.");
}

void verify_level_io() {
    SceneDocument document;
    document.objects = {{.name = "Child", .position = {1, 2, 3}, .id = 42, .parent = 17},
                        {.name = "Root", .position = {2, 3, 4}, .id = 17}};
    document.next_entity_id = 43;
    set_basis(document.objects.back(), XMMatrixScaling(-2, 3, 4));
    const SceneTransforms transforms(document);
    near(transforms.position(0), {0, 9, 16}, "Read parents and local bases before evaluating world position.");
    const auto id = tajs::assets::new_asset_id();
    const auto saved = encode_native_level({id, "Tree", 1, document});
    const auto reopened = decode_native_level(saved);
    require(reopened.id == id && reopened.document.next_entity_id == 43 &&
                reopened.document.objects.size() == 2 && reopened.document.objects.front().parent == 17,
            "The serialized hierarchy must retain transform-only entities and its ID allocator.");
    near_matrix(SceneTransforms(reopened.document).world(0), transforms.world(0),
                "Hierarchy transforms must survive save and reopen.");

    const auto reject = [&](SceneDocument invalid) {
        bool rejected = false;
        try {
            static_cast<void>(encode_native_level({id, "Invalid", 1, std::move(invalid)}));
        } catch (const std::exception &) {
            rejected = true;
        }
        require(rejected, "Malformed hierarchy accepted.");
    };
    auto invalid = document;
    invalid.objects.front().parent = 19;
    reject(invalid);
    invalid = document;
    invalid.objects.front().parent = 42;
    reject(invalid);
    invalid = document;
    invalid.objects.back().parent = 42;
    reject(invalid);
    invalid = document;
    set_basis(invalid.objects.back(), XMMatrixScaling(0, 3, 4));
    reject(invalid);
}

void verify_depth() {
    SceneDocument document;
    constexpr unsigned depth = 8192;
    for (unsigned row = 0; row < depth; ++row) {
        add(document, {0, 0, 1}, row == depth - 1 ? 0 : row + 2);
    }
    const SceneTransforms transforms(document);
    near(transforms.position(0), {0, 0, static_cast<float>(depth)}, "Deep graphs must evaluate without recursion.");
}
} // namespace

int main() {
    try {
        verify_publication();
        verify_level_io();
        verify_depth();
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
