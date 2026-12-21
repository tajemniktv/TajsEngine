#include "tests/native/scene/scene_fixture.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/scene/authoring.h"
#include "engine/assets/engine_content.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

using tajs::test::require;

bool half_changed(const std::vector<std::uint8_t>& before, const std::vector<std::uint8_t>& after, unsigned width, bool right) {
    const std::size_t pitch = 4 * width;
    const std::size_t start = right ? pitch / 2 : 0;
    for (auto offset = start; offset < before.size(); offset += pitch) {
        if (!std::equal(before.begin() + offset, before.begin() + offset + pitch / 2, after.begin() + offset)) {
            return true;
        }
    }
    return false;
}

void check_roundtrip() {
    auto  level = scene::open_scene(test::lab_level("Courtyard.tscene"));
    auto& document = level.document;
    require(!document.empty() && document.record_at(0).id != 0, "Authored entities need nonzero IDs.");

    std::vector<scene::EntityId> order(document.entities().begin(), document.entities().end());
    std::ranges::reverse(order);
    document.reorder(order);
    const auto geometry = std::ranges::find_if(
        document.entities(), [&](scene::EntityId id) { return document.try_get<scene::StaticMeshComponent>(id) != nullptr; });
    require(geometry != document.entities().end(), "The fixture needs drawable geometry.");
    scene::remove_entity(document, *geometry);
    const auto unused = scene::allocate_entity_id(document);
    auto       restored = tajs::test::scene_from_bytes(tajs::test::scene_bytes(assets::new_asset_id(), "Roundtrip", document));
    require(std::ranges::equal(document.entities(), restored.entities()),
            "Remaining entity IDs should survive reordering, deletion, and reopening.");
    require(scene::allocate_entity_id(restored) > unused, "Reopening should retain the next available entity ID.");
}

void run(const std::filesystem::path& assets, graphics::ValidationMode validate) {
    constexpr unsigned width = 320;
    constexpr unsigned height = 180;
    scene::Camera      camera;
    camera.position = {0, 0, -6};
    auto                         document = scene::create_default_scene(camera);
    const renderer::FrameOptions frame{.technique = renderer::Technique::RayTraced, .ambient_occlusion = false};

    assets::AssetDatabase library;
    const auto            mesh = tajs::assets::engine_primitive_id(assets::PrimitiveKind::Box);
    assets::MaterialAsset smooth;
    smooth.surface.roughness = .15f;
    smooth.surface.metallic = .75f;
    const auto  left_material = library.create("Left", smooth);
    const auto  right_material = library.create("Right", smooth);
    const auto  left = scene::place_mesh(document, mesh, "Left box", {-1.3f, 0, 0});
    const auto  right = scene::place_mesh(document, mesh, "Right box", {1.3f, 0, 0});
    const auto& slot = library.find(mesh)->get<assets::StaticMeshAsset>()->slots.front().identifier();
    scene::set_material_slot(document, left, slot, left_material);
    scene::set_material_slot(document, right, slot, right_material);

    graphics::Device   device(validate);
    renderer::Renderer renderer(device, assets);
    renderer.resize(width, height);
    auto       ray_bytes = [&] { return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::RayTracing).allocated_bytes; };
    auto const baseline = ray_bytes();
    const auto initial = renderer.set_world(scene::extract_render_world(document, library), true);
    require(initial.meshes_in_use == 1 && initial.instance_bytes == 2 * sizeof(renderer::InstanceData) && initial.ray_tlas_rebuilt &&
                initial.ray_blas_uploaded,
            "Two boxes should use one mesh, two instances, and an initial ray BVH.");

    const auto capture = [&] {
        renderer.draw(camera, frame);
        return renderer.capture();
    };
    const auto original = capture();
    require(original.size() == 4 * width * height, "The initial capture has the wrong dimensions.");

    library.set_material_parameter(left_material, "roughness", "0.95");
    const auto material_edit = renderer.set_world(scene::extract_render_world(document, library), true);
    require(material_edit.meshes_in_use == 1 && material_edit.instance_bytes == sizeof(renderer::InstanceData) &&
                !material_edit.ray_tlas_rebuilt,
            "A material edit must only upload the edited instance.");
    const auto rougher = capture();
    require(half_changed(original, rougher, width, false), "Roughness should change the edited box's lighting.");
    require(!half_changed(original, rougher, width, true), "The second box's lighting should stay identical.");

    scene::apply_property_edit(document, {left, "name", "Renamed"});
    const auto rename = renderer.set_world(scene::extract_render_world(document, library), true);
    require(rename.instance_bytes == 0 && !rename.ray_tlas_rebuilt, "Renaming should leave GPU geometry alone.");

    scene::apply_property_edit(document, {left, "transform.position.y", "75 cm"});
    const auto moved = renderer.set_world(scene::extract_render_world(document, library), true);
    require(moved.meshes_in_use == 1 && moved.instance_bytes == sizeof(renderer::InstanceData) && moved.ray_tlas_refitted &&
                !moved.ray_blas_uploaded,
            "A transform edit with ray shadows should refit instances and preserve the mesh BLAS.");
    auto const translated = capture();
    require(half_changed(rougher, translated, width, false), "Moving the box should change the viewport.");

    scene::apply_property_edit(document, {left, "transform.scale.y", "1.2"});
    const auto raster = renderer.set_world(scene::extract_render_world(document, library), false);
    EXPECT_EQ(raster.instance_bytes, sizeof(renderer::InstanceData));
    EXPECT_FALSE(raster.ray_tlas_rebuilt);
    EXPECT_FALSE(raster.ray_tlas_refitted);
    EXPECT_FALSE(raster.ray_blas_uploaded);
    device.wait_idle();
    EXPECT_EQ(ray_bytes(), baseline);
    // The raster reader retains the mesh. No reader kept the ray atlas.
    const auto enable_ray = renderer.set_world(scene::extract_render_world(document, library), true);
    EXPECT_EQ(enable_ray.instance_bytes, 0U);
    EXPECT_EQ(enable_ray.mesh_uploads, 0U);
    EXPECT_TRUE(enable_ray.ray_tlas_rebuilt);
    EXPECT_TRUE(enable_ray.ray_blas_uploaded);
    EXPECT_GT(ray_bytes(), baseline);
    auto const scaled = capture();
    EXPECT_TRUE(half_changed(translated, scaled, width, false));
    auto const unchanged = renderer.set_world(scene::extract_render_world(document, library), true);
    EXPECT_FALSE(unchanged.ray_tlas_rebuilt);
    EXPECT_FALSE(unchanged.ray_blas_uploaded);
    EXPECT_EQ(capture(), scaled);
}
} // namespace

TEST(ScenePublication, PreservesAuthoredIdentity) { check_roundtrip(); }

TEST(ScenePublicationGpu, PublishesEditedWorld) { run(tajs::test::shader_assets(), tajs::test::validation()); }
