#include "render_fixture.h"
#include "engine/scene/authoring.h"
#include "engine/scene/primitive_authoring.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

void require(bool result, const char* message) {
    if (!result) {
        throw std::runtime_error(message);
    }
}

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
    auto  level = scene::open_level(test::lab_level("Courtyard.tlevel"));
    auto& document = level.document;
    require(!document.objects.empty() && document.objects.front().id != 0, "Authored entities need nonzero IDs.");

    std::ranges::reverse(document.objects);
    const auto geometry =
        std::ranges::find_if(document.objects, [](const auto& entity) { return entity.components.static_mesh.has_value(); });
    scene::remove_entity(document, geometry->id);
    const auto unused = scene::allocate_entity_id(document);
    document.render_settings.ao_radius = 1.7f;
    document.render_settings.exposure_ev = 1.25f;
    document.render_settings.screen_reflections = true;

    document.render_overrides.set();
    auto restored = scene::decode_native_level(scene::encode_native_level({assets::new_asset_id(), "Roundtrip", 1, document})).document;
    require(std::ranges::equal(document.objects, restored.objects, {}, &scene::SceneObject::id, &scene::SceneObject::id),
            "Remaining entity IDs should survive reordering, deletion, and reopening.");
    require(scene::allocate_entity_id(restored) > unused, "Reopening should retain the next available entity ID.");
    require(restored.render_settings == document.render_settings, "Authored render settings should round-trip.");
}

void run(const std::filesystem::path& assets, bool validate) {
    constexpr unsigned width = 320;
    constexpr unsigned height = 180;
    scene::Camera      camera;
    camera.position = {0, 0, -6};
    auto document = scene::create_default_level(camera);
    document.render_settings.ambient_occlusion = false;
    document.render_settings.shadow_technique = static_cast<unsigned>(renderer::Technique::RayTraced);

    assets::AssetDatabase library;
    const auto            mesh = scene::ensure_primitive_asset(library, assets::PrimitiveKind::Box);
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

    graphics::Device   device(nullptr, true, validate);
    renderer::Renderer renderer(device, assets);
    renderer.resize(width, height);
    const auto frame = renderer::frame_options(document.render_settings);
    const auto initial = renderer.set_world(scene::evaluate_world(document, library), true);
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
    const auto material_edit = renderer.set_world(scene::evaluate_world(document, library), true);
    require(material_edit.meshes_in_use == 1 && material_edit.instance_bytes == sizeof(renderer::InstanceData) &&
                !material_edit.ray_tlas_rebuilt,
            "A material edit must only upload the edited instance.");
    const auto rougher = capture();
    require(half_changed(original, rougher, width, false), "Roughness should change the edited box's lighting.");
    require(!half_changed(original, rougher, width, true), "The second box's lighting should stay identical.");

    scene::apply_property_edit(document, {left, "name", "Renamed"});
    const auto rename = renderer.set_world(scene::evaluate_world(document, library), true);
    require(rename.instance_bytes == 0 && !rename.ray_tlas_rebuilt, "Renaming should leave GPU geometry alone.");

    scene::apply_property_edit(document, {left, "transform.position.y", "75 cm"});
    const auto moved = renderer.set_world(scene::evaluate_world(document, library), true);
    require(moved.meshes_in_use == 1 && moved.instance_bytes == sizeof(renderer::InstanceData) && moved.ray_tlas_refitted &&
                !moved.ray_blas_uploaded,
            "A transform edit with ray shadows should refit instances and preserve the mesh BLAS.");
    require(half_changed(rougher, capture(), width, false), "Moving the box should change the viewport.");

    scene::apply_property_edit(document, {left, "static_mesh.scale.y", "1.2"});
    const auto raster = renderer.set_world(scene::evaluate_world(document, library), false);
    require(raster.instance_bytes == sizeof(renderer::InstanceData) && !raster.ray_tlas_rebuilt,
            "A transform edit under raster shadows should defer ray BVH work.");
    const auto enable_ray = renderer.set_world(scene::evaluate_world(document, library), true);
    require(enable_ray.instance_bytes == 0 && enable_ray.ray_tlas_refitted && !enable_ray.ray_blas_uploaded,
            "Enabling ray shadows should refit the stale TLAS without re-uploading meshes or instances.");
    require(!renderer.set_world(scene::evaluate_world(document, library), true).ray_tlas_rebuilt,
            "Republishing an unchanged scene should reuse the BVH.");
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc < 2) {
            throw std::runtime_error("Provide the staged asset directory.");
        }
        check_roundtrip();
        run(argv[1], argc > 2 && std::wstring_view(argv[2]) == L"--validate");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
