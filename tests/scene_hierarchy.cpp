#include "engine/renderer/emitters/lights.h"
#include "engine/scene/authoring.h"
#include "engine/scene/render_world.h"
#include "engine/scene/native_level.h"
#include "engine/scene/primitive_authoring.h"

#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace {
using namespace DirectX;
using namespace tajs::scene;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void near(XMFLOAT3 actual, XMFLOAT3 expected, const char* message) {
    const float distance = XMVectorGetX(XMVector3Length(XMLoadFloat3(&actual) - XMLoadFloat3(&expected)));
    require(distance < 0.0001f, message);
}

void near_matrix(FXMMATRIX actual, CXMMATRIX expected, const char* message) {
    for (unsigned row = 0; row < 4; ++row) {
        require(XMVector4NearEqual(actual.r[row], expected.r[row], XMVectorReplicate(0.0001f)), message);
    }
}

void set_basis(EntityRecord& object, FXMMATRIX matrix) { XMStoreFloat4x4(&object.local_basis, matrix); }

EntityRecord& add(LevelDocument& document, XMFLOAT3 position, EntityId parent = 0) {
    auto& object = document.objects.emplace_back();
    object.id = allocate_entity_id(document);
    object.position = position;
    object.parent = parent;
    return object;
}

void verify_primitive_reuse() {
    using namespace tajs::assets;
    const auto verify = [](auto change_geometry) {
        AssetDatabase database;
        const auto    original = ensure_primitive_asset(database, PrimitiveKind::Box);
        auto          asset = *database.find(original)->get<StaticMeshAsset>();
        asset.primitives.front().mesh = std::make_shared<MeshAsset>(*asset.primitives.front().mesh);
        database.replace(original, asset);
        require(ensure_primitive_asset(database, PrimitiveKind::Box) == original,
                "Separately stored, matching built-in geometry should reuse the existing asset.");

        auto altered = std::make_shared<MeshAsset>(*asset.primitives.front().mesh);
        change_geometry(*altered);
        asset.primitives.front().mesh = altered;
        database.replace(original, asset);
        require(ensure_primitive_asset(database, PrimitiveKind::Box) != original,
                "A mesh with different bounds or texture-coordinate metadata cannot stand in for a built-in Box.");
    };
    verify([](MeshAsset& mesh) { mesh.min.x = -1.0f; });
    verify([](MeshAsset& mesh) { mesh.texcoord_mask = 0; });
}

void verify_publication() {
    using namespace tajs::renderer;
    LevelDocument document;
    auto&         group = add(document, {10, 20, 30});
    const auto    group_id = group.id;
    set_basis(group, XMMatrixScaling(2, 3, 4) * XMMatrixRotationY(XM_PIDIV2));

    tajs::assets::AssetDatabase assets;
    auto&                       box = add(document, {2, 1, -1}, group_id);
    const auto                  box_id = box.id;
    auto&                       geometry = add(document, {}, box_id);
    const auto                  geometry_id = geometry.id;
    geometry.components.static_mesh = StaticMeshComponent{.mesh = ensure_primitive_asset(assets, tajs::assets::PrimitiveKind::Box)};
    set_basis(geometry, XMMatrixScaling(1, 2, 4));
    auto&      spot = add(document, {0, 1, 0}, box_id);
    const auto spotlight_id = spot.id;
    spot.components.light = LightComponent{.kind = LightKind::Spot};
    spot.components.light->properties.range = 8.25f;
    std::swap(document.objects.front(), document.objects.back());

    const EntityTransforms transforms(document);
    require(transforms.index(spotlight_id) == 0 && transforms.index(group_id) == 3,
            "Unordered scene rows must resolve to their stable entities.");
    near(transforms.position(1), {6, 23, 26}, "The child must inherit the parent's scaled rotation in world space.");
    const auto published = extract_render_world(document, assets);
    require(published.sections.size() == 1 && published.sections.front().id == geometry_id,
            "Only drawable geometry should enter scene instances.");
    near(published.bounds.min, {-2, 20, 25}, "The published minimum must bound transformed primitive geometry.");
    near(published.bounds.max, {14, 26, 27}, "The published maximum must bound transformed primitive geometry.");
    const auto lights = build_lights(published);
    require(lights.size() == 2, "The group contributes no analytic lights.");
    near(lights.back().position, {6, 26, 26}, "Lights inherit the parent transform independently of sibling mesh dimensions.");
    near(lights.back().direction, {1, 0, 0}, "Spot directions use the inherited world rotation.");
    require(lights.back().range == 8.25f, "Hierarchy scaling must preserve the authored photometric range.");

    const auto other_id = add(document, {-10, 2, 4}).id;
    set_basis(document.objects.back(), XMMatrixScaling(-2, 1, 3) * XMMatrixRotationZ(XM_PIDIV4));
    reparent(document, box_id, other_id);
    auto current = EntityTransforms(document);
    near_matrix(current.world(1), transforms.world(1), "A reparent must preserve the affine world transform.");
    near_matrix(current.world(0), transforms.world(0), "A reparent must preserve descendant transforms.");

    bool cycle_rejected = false;
    try {
        reparent(document, other_id, spotlight_id);
    } catch (const std::invalid_argument&) {
        cycle_rejected = true;
    }
    require(cycle_rejected && document.objects.back().parent == 0 && document.objects[1].parent == other_id,
            "Reject a cycle before changing the scene.");

    set_world_position(document, box_id, {0, 1, 2});
    current = EntityTransforms(document);
    near(current.position(1), {0, 1, 2}, "A world-space drag must convert through the parent basis.");
    near(current.position(0), {0, 4, 2}, "A world-space drag must carry the child along.");
    remove_entity(document, box_id);
    const EntityTransforms removed(document);
    require(!removed.index(box_id) && document.objects.front().parent == other_id,
            "Deleting a parent promotes its direct children to its own parent.");
    near_matrix(removed.world(0), current.world(0), "Promoted children must preserve their affine world transforms.");

    reparent(document, spotlight_id, 0);
    require(document.objects.front().parent == 0, "Root is a valid reparent destination.");
    near_matrix(EntityTransforms(document).world(0), removed.world(0), "Detaching must preserve the world transform.");
}

void verify_camera_pose() {
    auto       document = create_default_level();
    auto&      parent = add(document, {10, 20, 30});
    auto const parent_id = parent.id;
    set_basis(parent, XMMatrixScaling(2, 3, 4) * XMMatrixRotationY(XM_PIDIV2));
    auto&      camera = add(document, {1, 2, 3}, parent_id);
    auto const camera_id = camera.id;
    camera.components.camera = CameraComponent{.vertical_fov_degrees = 43.0F};

    auto view = evaluate_entity_camera(document, camera_id);
    near(view.position, {22, 26, 28}, "Camera position uses its entity hierarchy.");
    XMFLOAT3 forward{};
    XMStoreFloat3(&forward, view.forward());
    near(forward, {1, 0, 0}, "Camera forward uses its entity's +Z axis.");
    require(document.active_camera != camera_id && std::abs(view.vertical_fov_degrees - 43.0F) < 0.001F,
            "Evaluating a Camera does not make it active or change its authored optics.");

    Camera const viewport{.position = {4, 2, 7}, .yaw = -XM_PIDIV2, .vertical_fov_degrees = 67.0F};
    set_world_view(document, camera_id, viewport);
    document.active_camera = camera_id;
    auto const reopened = decode_native_level(encode_native_level({tajs::assets::new_asset_id(), "Camera", 1, document}));
    view = evaluate_scene_camera(reopened.document);
    near(view.position, {4, 2, 7}, "Aligning a parented Camera authors its entity's world position.");
    XMStoreFloat3(&forward, view.forward());
    near(forward, {-1, 0, 0}, "Aligning a parented Camera authors its entity's world direction.");
    require(std::abs(view.vertical_fov_degrees - 43.0F) < 0.001F, "Aligning a Camera does not copy the viewport lens.");
}

void verify_level_io() {
    LevelDocument document;
    document.objects = {{.name = "Child", .position = {1, 2, 3}, .id = 42, .parent = 17},
                        {.name = "Root", .position = {2, 3, 4}, .id = 17}};
    document.next_entity_id = 43;
    set_basis(document.objects.back(), XMMatrixScaling(-2, 3, 4));
    const EntityTransforms transforms(document);
    near(transforms.position(0), {0, 9, 16}, "Read parents and local bases before evaluating world position.");
    const auto id = tajs::assets::new_asset_id();
    const auto saved = encode_native_level({id, "Tree", 1, document});
    const auto reopened = decode_native_level(saved);
    require(reopened.id == id && reopened.document.next_entity_id == 43 && reopened.document.objects.size() == 2 &&
                reopened.document.objects.front().parent == 17,
            "The serialized hierarchy must retain transform-only entities and its ID allocator.");
    near_matrix(EntityTransforms(reopened.document).world(0), transforms.world(0), "Hierarchy transforms must survive save and reopen.");

    const auto reject = [&](LevelDocument invalid) {
        bool rejected = false;
        try {
            static_cast<void>(encode_native_level({id, "Invalid", 1, std::move(invalid)}));
        } catch (const std::exception&) {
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

void verify_transform_authoring() {
    LevelDocument document;
    const auto    parent = add(document, {10, 1, 0}).id;
    const auto    child = add(document, {1, 1, 0}, parent).id;
    add(document, {0, 0, 2}, child);

    require(apply_property_edit(document, {parent, "transform.scale.x", "2"}) &&
                apply_property_edit(document, {parent, "transform.rotation.z", "90"}),
            "Authoring must expose independent local rotation and scale.");
    auto transforms = EntityTransforms(document);
    near(transforms.position(1), {9, 3, 0}, "Children inherit the full entity rotation and scale.");
    near(local_transform_values(document.objects.front()).scale, {2, 1, 1}, "Rotation must preserve local scale.");
    require(!apply_property_edit(document, {parent, "transform.rotation.z", "450"}),
            "An equivalent rotation must preserve the exact existing basis.");

    rotate_entity(document, child, 2, 90, TransformSpace::World);
    transforms = EntityTransforms(document);
    near(transforms.position(1), {9, 3, 0}, "World rotation must keep the entity pivot under a nonuniform parent.");
    XMFLOAT3 world_x, world_y;
    XMStoreFloat3(&world_x, transforms.world(1).r[0]);
    XMStoreFloat3(&world_y, transforms.world(1).r[1]);
    near(world_x, {-2, 0, 0}, "World rotation must preserve stretch along the rotated axis.");
    near(world_y, {0, -1, 0}, "World rotation must respect the selected world axis.");

    rotate_entity(document, child, 1, 90, TransformSpace::Local);
    transforms = EntityTransforms(document);
    near(transforms.position(1), {9, 3, 0}, "Local rotation must also keep the parented pivot.");
    require(std::abs(transforms.position(2).z) < 0.0001f, "Local rotation must carry the child offset.");

    scale_entity(document, child, {1, 1, 3}, TransformSpace::Local);
    transforms = EntityTransforms(document);
    auto offset = transforms.position(2);
    near(offset, {3, 3, 0}, "Local scaling must carry descendant distances along the scaled axis.");
    scale_entity(document, child, {.5f, 1, 1}, TransformSpace::World);
    transforms = EntityTransforms(document);
    near(transforms.position(2), {6, 3, 0}, "World-axis scaling must convert through the nonuniform parent.");

    auto& grandchild = document.objects.back();
    set_basis(grandchild, XMMatrixSet(2, 0, 0, 0, 1, 3, 0, 0, .5f, .75f, -4, 0, 0, 0, 0, 1));
    const auto shear = XMLoadFloat4x4(&grandchild.local_basis);
    near(local_transform_values(grandchild).scale, {2, 3, -4}, "Mirrored shear must retain a signed scale.");
    set_local_rotation_axis(document, grandchild.id, 2, 90);
    near_matrix(XMLoadFloat4x4(&grandchild.local_basis), shear * XMMatrixRotationZ(XM_PIDIV2),
                "Editing rotation must retain the affine shear and reflection.");
    const auto valid = grandchild.local_basis;
    bool       rejected = false;
    try {
        static_cast<void>(apply_property_edit(document, {grandchild.id, "transform.scale.z", "0"}));
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "Zero scale must be rejected before the graph becomes singular.");
    near_matrix(XMLoadFloat4x4(&grandchild.local_basis), XMLoadFloat4x4(&valid),
                "An invalid scale edit must leave the original basis unchanged.");
    const auto saved = encode_native_level({tajs::assets::new_asset_id(), "Transforms", 1, document});
    near_matrix(EntityTransforms(decode_native_level(saved).document).world(2), EntityTransforms(document).world(2),
                "The edited affine hierarchy must survive a native Level round trip.");
}

void verify_depth() {
    LevelDocument      document;
    constexpr unsigned depth = 8192;
    for (unsigned row = 0; row < depth; ++row) {
        add(document, {0, 0, 1}, row == depth - 1 ? 0 : row + 2);
    }
    const EntityTransforms transforms(document);
    near(transforms.position(0), {0, 0, static_cast<float>(depth)}, "Deep graphs must evaluate without recursion.");
}

void verify_authored_angles() {
    LevelDocument document;
    auto&         light = add(document, {});
    light.components.light = LightComponent{.kind = LightKind::Directional};
    // The old-format Fixture Level light at (65, 25, 1) degrees.
    set_basis(light, XMMatrixSet(.90616953F, .01581727F, -.42261818F, 0.F, .37558818F, .42923865F, .82139379F, 0.F, .19439618F, -.90305263F,
                                 .38302201F, 0.F, 0.F, 0.F, 0.F, 1.F));
    auto const id = light.id;
    auto const angles = [&] { return local_transform_values(light).rotation_degrees; };
    require(apply_property_edit(document, {id, "transform.rotation.z", "0"}) && angles().z == 0.F,
            "Clearing roll on an existing directional light must display exact zero.");
    require(apply_property_edit(document, {id, "transform.rotation.y", "90"}) &&
                apply_property_edit(document, {id, "transform.rotation.z", "23"}),
            "Both rotation fields must remain editable at the Euler singularity.");
    near(angles(), {65.F, 90.F, 23.F}, "Changing roll at the singularity must preserve the authored pitch and yaw.");
    const auto saved = encode_native_level({tajs::assets::new_asset_id(), "Light", 1, document});
    document = decode_native_level(saved).document;
    require(apply_property_edit(document, {id, "transform.rotation.x", "50"}) &&
                apply_property_edit(document, {id, "transform.rotation.y", "125"}),
            "Authored rotation axes must remain independently editable after reopening.");
    auto const result = local_transform_values(document.objects.front());
    near(result.rotation_degrees, {50.F, 125.F, 23.F}, "Editing yaw past 90 degrees must preserve the other authored angles.");
    near(result.scale, {1.F, 1.F, 1.F}, "Editing the directional light's rotation must preserve all three scale axes.");
}
} // namespace

int main() {
    try {
        verify_primitive_reuse();
        verify_publication();
        verify_camera_pose();
        verify_level_io();
        verify_transform_authoring();
        verify_authored_angles();
        verify_depth();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
