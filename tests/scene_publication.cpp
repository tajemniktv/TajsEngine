#include "engine/renderer/frame/renderer.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

void require(bool result, const char *message) {
    if (!result) {
        throw std::runtime_error(message);
    }
}

bool half_changed(const std::vector<std::uint8_t> &before, const std::vector<std::uint8_t> &after,
                  unsigned width, bool right) {
    const std::size_t pitch = 4 * width;
    const std::size_t start = right ? pitch / 2 : 0;
    for (auto offset = start; offset < before.size(); offset += pitch) {
        if (!std::equal(before.begin() + offset, before.begin() + offset + pitch / 2, after.begin() + offset)) {
            return true;
        }
    }
    return false;
}

void check_roundtrip(const std::filesystem::path &assets) {
    auto document = scene::read_scene(assets / "courtyard.scene");
    const auto legacy = scene::read_scene(assets / "courtyard.scene");
    require(!document.objects.empty(), "The courtyard should contain legacy objects.");
    require(std::ranges::equal(document.objects, legacy.objects, {}, &scene::SceneObject::id, &scene::SceneObject::id)
            && document.objects.front().id != 0, "Legacy objects need deterministic, nonzero IDs.");

    std::ranges::reverse(document.objects);
    document.objects.pop_back();
    const auto unused = scene::allocate_entity_id(document);
    document.render_settings.ao_radius = 1.7f;
    document.render_settings.exposure_ev = 1.25f;
    document.render_settings.screen_reflections = true;

    const auto file = assets.parent_path() / "scene-publication-roundtrip.scene";
    {
        std::ofstream output(file, std::ios::binary);
        scene::write_scene(output, document);
        output.close();
        require(static_cast<bool>(output), "The round-trip scene could not be written.");
    }
    auto restored = scene::read_scene(file);
    std::filesystem::remove(file);
    require(std::ranges::equal(document.objects, restored.objects, {}, &scene::SceneObject::id, &scene::SceneObject::id),
            "Remaining entity IDs should survive reordering, deletion, and reopening.");
    require(scene::allocate_entity_id(restored) > unused, "Reopening should retain the next available entity ID.");
    require(restored.render_settings == document.render_settings, "Authored render settings should round-trip.");
}

void run(const std::filesystem::path &assets, bool validate) {
    constexpr unsigned width = 320;
    constexpr unsigned height = 180;
    scene::SceneDocument document;
    document.camera.position = {0, 0, -6};
    document.render_settings.ambient_occlusion = false;
    document.render_settings.shadow_technique = static_cast<unsigned>(renderer::Technique::RayTraced);

    for (const float x : {-1.3f, 1.3f}) {
        scene::SceneObject box;
        box.id = scene::allocate_entity_id(document);
        box.position = {x, 0, 0};
        box.material.roughness = 0.15f;
        box.material.metallic = 0.75f;
        document.objects.push_back(box);
    }

    graphics::Device device(nullptr, true, validate);
    renderer::Renderer renderer(device, assets);
    renderer.resize(width, height);
    const auto frame = renderer::frame_options(document.render_settings);
    const auto initial = renderer.set_scene(document, true);
    require(initial.meshes_in_use == 1 && initial.instance_bytes == 2 * sizeof(renderer::InstanceData) &&
                initial.ray_tlas_rebuilt && initial.ray_blas_uploaded, "Two boxes should use one mesh, two instances, and an initial ray BVH.");

    const auto capture = [&] {
        renderer.draw(document.camera, frame);
        return renderer.capture();
    };
    const auto original = capture();
    require(original.size() == 4 * width * height, "The initial capture has the wrong dimensions.");

    document.objects.front().material.roughness = 0.95f;
    const auto material_edit = renderer.set_scene(document, true);
    require(material_edit.meshes_in_use == 1 && material_edit.instance_bytes == sizeof(renderer::InstanceData) &&
                !material_edit.ray_tlas_rebuilt, "A material edit must only upload the edited instance.");
    const auto rougher = capture();
    require(half_changed(original, rougher, width, false), "Roughness should change the edited box's lighting.");
    require(!half_changed(original, rougher, width, true), "The second box's lighting should stay identical.");

    document.objects.front().name = "Renamed";
    const auto rename = renderer.set_scene(document, true);
    require(rename.instance_bytes == 0 && !rename.ray_tlas_rebuilt, "Renaming should leave GPU geometry alone.");

    document.objects.front().position.y += 0.75f;
    const auto moved = renderer.set_scene(document, true);
    require(moved.meshes_in_use == 1 && moved.instance_bytes == sizeof(renderer::InstanceData) &&
                moved.ray_tlas_refitted && !moved.ray_blas_uploaded,
            "A transform edit with ray shadows should refit instances and preserve the mesh BLAS.");
    require(half_changed(rougher, capture(), width, false), "Moving the box should change the viewport.");

    document.objects.front().size.y = 1.2f;
    const auto raster = renderer.set_scene(document, false);
    require(raster.instance_bytes == sizeof(renderer::InstanceData) && !raster.ray_tlas_rebuilt,
            "A transform edit under raster shadows should defer ray BVH work.");
    const auto enable_ray = renderer.set_scene(document, true);
    require(enable_ray.instance_bytes == 0 && enable_ray.ray_tlas_refitted && !enable_ray.ray_blas_uploaded,
            "Enabling ray shadows should refit the stale TLAS without re-uploading meshes or instances.");
    require(!renderer.set_scene(document, true).ray_tlas_rebuilt, "Republishing an unchanged scene should reuse the BVH.");
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        if (argc < 2) {
            throw std::runtime_error("Provide the staged asset directory.");
        }
        check_roundtrip(argv[1]);
        run(argv[1], argc > 2 && std::wstring_view(argv[2]) == L"--validate");
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
