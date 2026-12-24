#include "tests/native/scene/scene_fixture.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/scene/authoring.h"
#include "engine/assets/engine_content.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

using tajs::test::require;

struct PixelRect {
    unsigned x0, y0, x1, y1;
};

PixelRect project_front_rect(scene::Camera const& camera, unsigned width, unsigned height, float x_min, float x_max, float y_min,
                             float y_max, float z_front) {
    float const dz = z_front - camera.position.z;
    float const half_tan_y = std::tan(camera.vertical_fov_degrees * 3.14159265358979323846F / 360.F);
    float const half_tan_x = half_tan_y * (static_cast<float>(width) / static_cast<float>(height));
    auto const  to_x = [&](float x) {
        float const u = .5F + .5F * (x / (dz * half_tan_x));
        return static_cast<unsigned>(std::clamp(std::lround(u * static_cast<float>(width)), 0L, static_cast<long>(width)));
    };
    auto const to_y = [&](float y) {
        float const v = .5F - .5F * (y / (dz * half_tan_y));
        return static_cast<unsigned>(std::clamp(std::lround(v * static_cast<float>(height)), 0L, static_cast<long>(height)));
    };
    return {to_x(x_min), to_y(y_max), to_x(x_max), to_y(y_min)};
}

struct RegionDelta {
    unsigned changed_pixels = 0;
    int      max_rgb_delta = 0;
    bool     any_byte_changed = false;
};

RegionDelta compare_region(std::vector<std::uint8_t> const& before, std::vector<std::uint8_t> const& after, unsigned width, PixelRect rect,
                           int rgb_noise_floor = 4) {
    RegionDelta delta{};
    for (unsigned y = rect.y0; y < rect.y1; ++y) {
        for (unsigned x = rect.x0; x < rect.x1; ++x) {
            auto const offset = (static_cast<std::size_t>(y) * width + x) * 4;
            int        pixel_rgb = 0;
            for (std::size_t c = 0; c < 3; ++c) {
                pixel_rgb = std::max(pixel_rgb, std::abs(static_cast<int>(before[offset + c]) - static_cast<int>(after[offset + c])));
            }
            if (pixel_rgb > rgb_noise_floor) {
                ++delta.changed_pixels;
            }
            delta.max_rgb_delta = std::max(delta.max_rgb_delta, pixel_rgb);
            for (std::size_t c = 0; c < 4; ++c) {
                delta.any_byte_changed = delta.any_byte_changed || before[offset + c] != after[offset + c];
            }
        }
    }
    return delta;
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

    PixelRect const right_half{width / 2, 0, width, height};
    PixelRect const far_left_control{0, 0, 64, height};
    PixelRect const initial_left_face = project_front_rect(camera, width, height, -1.7F, -.9F, -.4F, .4F, -.5F);

    library.set_material_parameter(left_material, "roughness", "0.95");
    const auto material_edit = renderer.set_world(scene::extract_render_world(document, library), true);
    require(material_edit.meshes_in_use == 1 && material_edit.instance_bytes == sizeof(renderer::InstanceData) &&
                !material_edit.ray_tlas_rebuilt,
            "A material edit must only upload the edited instance.");
    const auto rougher = capture();
    auto const roughness_delta = compare_region(original, rougher, width, initial_left_face);
    require(roughness_delta.changed_pixels >= 16 && roughness_delta.max_rgb_delta >= 8,
            "Roughness should visibly change RGB shading on the edited left box.");
    require(!compare_region(original, rougher, width, far_left_control).any_byte_changed,
            "Editing the left box material must not perturb unrelated left-half background pixels.");
    require(!compare_region(original, rougher, width, right_half).any_byte_changed, "The second box's lighting should stay identical.");

    scene::apply_property_edit(document, {left, "name", "Renamed"});
    const auto rename = renderer.set_world(scene::extract_render_world(document, library), true);
    require(rename.instance_bytes == 0 && !rename.ray_tlas_rebuilt, "Renaming should leave GPU geometry alone.");

    scene::apply_property_edit(document, {left, "transform.position.y", "75 cm"});
    const auto moved = renderer.set_world(scene::extract_render_world(document, library), true);
    require(moved.meshes_in_use == 1 && moved.instance_bytes == sizeof(renderer::InstanceData) && moved.ray_tlas_refitted &&
                !moved.ray_blas_uploaded,
            "A transform edit with ray shadows should refit instances and preserve the mesh BLAS.");
    auto const      translated = capture();
    PixelRect const vacated_lower = project_front_rect(camera, width, height, -1.7F, -.9F, -.45F, .15F, -.5F);
    PixelRect const covered_upper = project_front_rect(camera, width, height, -1.7F, -.9F, .55F, 1.2F, -.5F);
    require(compare_region(rougher, translated, width, vacated_lower).changed_pixels >= 16 &&
                compare_region(rougher, translated, width, covered_upper).changed_pixels >= 16,
            "Moving the left box +75 cm in Y must uncover its lower span and cover its predicted upper span.");
    require(!compare_region(rougher, translated, width, far_left_control).any_byte_changed,
            "Translating the left box in Y must not alter the far-left background control.");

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
    auto const      scaled = capture();
    PixelRect const upper_growth = project_front_rect(camera, width, height, -1.7F, -.9F, 1.22F, 1.34F, -.5F);
    PixelRect const lower_growth = project_front_rect(camera, width, height, -1.7F, -.9F, .16F, .28F, -.5F);
    EXPECT_GT(compare_region(translated, scaled, width, upper_growth).changed_pixels +
                  compare_region(translated, scaled, width, lower_growth).changed_pixels,
              8U);
    EXPECT_FALSE(compare_region(translated, scaled, width, far_left_control).any_byte_changed);
    auto const unchanged = renderer.set_world(scene::extract_render_world(document, library), true);
    EXPECT_FALSE(unchanged.ray_tlas_rebuilt);
    EXPECT_FALSE(unchanged.ray_blas_uploaded);
    EXPECT_EQ(capture(), scaled);
}
} // namespace

TEST(ScenePublication, PreservesAuthoredIdentity) { check_roundtrip(); }

TEST(ScenePublicationGpu, PublishesEditedWorld) { run(tajs::test::shader_assets(), tajs::test::validation()); }
