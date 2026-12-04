#include "engine/renderer/emitters/lights.h"
#include "engine/renderer/geometry/scene.h"
#include "engine/scene/document.h"

#include <cmath>
#include <fstream>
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

SceneObject &add(SceneDocument &document, Shape shape, XMFLOAT3 position, EntityId parent = 0) {
    auto &object = document.objects.emplace_back();
    object.id = allocate_entity_id(document);
    object.shape = shape;
    object.position = position;
    object.parent = parent;
    return object;
}

void verify_publication() {
    using namespace tajs::renderer;
    SceneDocument document;
    auto &group = add(document, Shape::Group, {10, 20, 30});
    const auto group_id = group.id;
    set_basis(group, XMMatrixScaling(2, 3, 4) * XMMatrixRotationY(XM_PIDIV2));

    auto &box = add(document, Shape::Box, {2, 1, -1}, group_id);
    box.size = {1, 2, 4};
    const auto box_id = box.id;
    const auto spotlight_id = add(document, Shape::SpotLight, {0, 1, 0}, box_id).id;
    document.objects.back().light.direction = {0, 0, 1};
    document.objects.back().light.range = 8.25f;
    std::swap(document.objects.front(), document.objects.back());

    const SceneTransforms transforms(document);
    require(transforms.index(spotlight_id) == 0 && transforms.index(group_id) == 2,
            "Unordered scene rows must resolve to their stable entities.");
    near(transforms.position(1), {6, 23, 26}, "The child must inherit the parent's scaled rotation in world space.");
    const auto published = build_scene(document, transforms);
    require(published.instances.size() == 1 && published.instances.front().id == box_id,
            "Only drawable geometry should enter scene instances.");
    near(published.min, {-2, 20, 25}, "The published minimum must bound transformed primitive geometry.");
    near(published.max, {14, 26, 27}, "The published maximum must bound transformed primitive geometry.");
    const auto lights = build_lights(document, transforms);
    require(lights.size() == 2, "The group contributes no analytic lights.");
    near(lights.back().position, {6, 26, 26}, "Lights inherit the parent transform, excluding mesh dimensions.");
    near(lights.back().direction, {1, 0, 0}, "Spot directions use the inherited world rotation.");
    require(lights.back().range == 8.25f, "Hierarchy scaling must preserve the authored photometric range.");

    const auto other_id = add(document, Shape::Group, {-10, 2, 4}).id;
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

void write_fixture(const std::filesystem::path &path, std::string_view contents) {
    std::ofstream output(path);
    output << "camera 0 1 -9 0 0 0\nlight 0 1 0\n" << contents;
    output.close();
    require(static_cast<bool>(output), "Write test scene.");
}

void verify_scene_io(const std::filesystem::path &directory) {
    std::filesystem::create_directories(directory);
    const auto source = directory / "tree.scene";
    write_fixture(source, "box 1 2 3 1 1 1 1 1 1 \"Child\" parent 17 id 42\n"
                          "group 2 3 4 \"Root\" basis -2 0 0 0 3 0 0 0 4 id 17\n");
    auto document = read_scene(source);
    auto transforms = SceneTransforms(document);
    near(transforms.position(0), {0, 9, 16}, "Read parents and local bases before evaluating world position.");
    require(document.next_entity_id == 43, "The ID allocator must remain above the hierarchy's authored IDs.");
    const auto saved = directory / "roundtrip.scene";
    {
        std::ofstream output(saved);
        write_scene(output, document, saved);
    }
    document = read_scene(saved);
    require(document.objects.size() == 2 && document.objects.front().parent == 17 &&
             document.objects.back().shape == Shape::Group, "Serialize the hierarchy and transform-only entities.");
    near_matrix(SceneTransforms(document).world(0), transforms.world(0), "Hierarchy transforms must survive save and reopen.");

    write_fixture(source, "box 1 2 3 4 5 6 1 1 1\n");
    document = read_scene(source);
    const auto &legacy = document.objects.front();
    require(legacy.id == 1 && legacy.parent == 0 && XMMatrixIsIdentity(XMLoadFloat4x4(&legacy.local_basis)),
            "Legacy scenes must attach to the root with their original transforms.");
    near(SceneTransforms(document).position(0), {1, 2, 3}, "Legacy root placement must remain unchanged.");

    for (const auto invalid : {"group 0 0 0 parent 19 id 2\n",
                               "group 0 0 0 parent 1 id 2\ngroup 0 0 0\n",
                               "group 0 0 0 parent 11 id 11\n",
                               "group 0 0 0 parent 15 id 14\ngroup 0 0 0 parent 14 id 15\n",
                               "group 0 0 0 basis 0 0 0 0 1 0 0 0 1 id 7\n"}) {
        write_fixture(source, invalid);
        bool rejected = false;
        try {
            static_cast<void>(read_scene(source));
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, "Malformed hierarchy accepted.");
    }
}

void verify_depth() {
    SceneDocument document;
    constexpr unsigned depth = 8192;
    for (unsigned row = 0; row < depth; ++row) {
        add(document, Shape::Group, {0, 0, 1}, row == depth - 1 ? 0 : row + 2);
    }
    const SceneTransforms transforms(document);
    near(transforms.position(0), {0, 0, static_cast<float>(depth)}, "Deep graphs must evaluate without recursion.");
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        require(argc == 2, "Pass the test fixture directory.");
        verify_publication();
        verify_scene_io(argv[1]);
        verify_depth();
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
