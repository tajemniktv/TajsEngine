#include "render_fixture.h"

#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
constexpr unsigned        width = 65;
constexpr unsigned        height = 49;
constexpr std::size_t     center = (height / 2U) * width + width / 2U;
constexpr scene::EntityId durable_id = 0x1234'5678'9ABCULL;

void require(bool const condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void require_color(renderer::Renderer& renderer) {
    auto const       image = renderer.capture_linear();
    std::array const expected{0.2F, 0.4F, 0.7F};
    for (unsigned channel = 0; channel < 3; ++channel) {
        auto const actual = image.pixels[center * 4U + channel];
        require(std::isfinite(actual) && std::abs(actual - expected[channel]) < 0.0002F,
                "Primary visibility and transport modes must preserve an unlit material's linear radiance.");
    }
}

void verify_modes(renderer::Renderer& renderer) {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto object = test::section(durable_id);
    object.material.unlit = true;
    object.material.base_color = {0.2F, 0.4F, 0.7F};
    // Toggling unlit must bypass optical values retained from a lit material in
    // raster, software primary, and both path estimators.
    object.material.transmission = 1;
    object.material.index_of_refraction = 1.52F;
    object.material.thickness_m = 0.7F;
    object.material.attenuation_distance_m = 0.4F;
    object.material.attenuation_color = {0.1F, 0.3F, 0.6F};
    object.material.dispersion = 0.25F;
    test::set_scale(object, {-3, 3, 0.2F});
    world.sections.push_back(object);
    static_cast<void>(test::publish(renderer, world, true));
    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    renderer.draw(world.camera, frame);
    require_color(renderer);
    require(renderer.capture_surface_ids().pixels[center] == durable_id, "Raster picking must retain all 64 durable identity bits.");
    frame.output = renderer::Output::BaseColor;
    renderer.draw(world.camera, frame);
    auto const raster_material = renderer.capture();

    frame.software_primary = true;
    renderer.draw(world.camera, frame);
    auto const software_material = renderer.capture();
    for (unsigned channel = 0; channel < 3; ++channel) {
        require(raster_material[center * 4U + channel] == software_material[center * 4U + channel],
                "Raster and software shared surfaces must expose the same material diagnostic.");
    }
    require(renderer.capture_surface_ids().pixels[center] == durable_id,
            "Software first-hit visibility must resolve durable IDs through its current source row.");
    frame.output = renderer::Output::Lighting;
    renderer.draw(world.camera, frame);
    require_color(renderer);
    require(renderer.frame_plan().primary.effective == renderer::FrameProvider::SoftwarePrimary &&
                !renderer.frame_plan().executes(renderer::Stage::Culling),
            "Requested software primary visibility must execute its real provider.");

    test::set_translation(world.sections.front(), {0.25F, 0, 0});
    static_cast<void>(test::publish(renderer, world, true));
    frame.output = renderer::Output::MotionVectors;
    renderer.draw(world.camera, frame);
    auto const motion = renderer.capture_linear(renderer::Output::MotionVectors);
    require(std::abs(motion.pixels[center * 4U]) > 0.001F && motion.pixels[center * 4U + 3U] > 0.5F,
            "Software primary motion must use the prior transform of the same durable surface.");

    frame.output = renderer::Output::Lighting;
    frame.software_primary = false;
    frame.path_transport = true;
    frame.reference_bounces = 1;
    frame.reference_samples = 2;
    renderer.draw(world.camera, frame);
    require_color(renderer);
    require(renderer.path_samples() == 1 && renderer.frame_plan().raster_path_primary &&
                renderer.frame_plan().output_producer.effective == renderer::FrameProvider::RasterPath &&
                !renderer.frame_plan().executes(renderer::Stage::Lighting),
            "Raster-assisted path mode must start transport from the shared raster interaction.");
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 2, "Jittering raster primary visibility must not reset path accumulation.");
    require_color(renderer);

    frame.software_primary = true;
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 1 && !renderer.frame_plan().raster_path_primary,
            "Changing the primary path estimator must start a fresh accumulation history.");
    require_color(renderer);
    frame.reference_denoise = true;
    renderer.draw(world.camera, frame);
    require(renderer.frame_plan().executes(renderer::Stage::Surface) && renderer.frame_plan().effective.software_primary &&
                renderer.frame_plan().executes(renderer::Stage::Denoise),
            "Software path reconstruction must publish physical first-hit guides before filtering.");

    // Invalidating only the ray publication must preserve a declared, usable raster fallback.
    test::set_translation(world.sections.front(), {0, 0, 0});
    static_cast<void>(test::publish(renderer, world, false));
    frame.path_transport = false;
    frame.reference_denoise = false;
    renderer.draw(world.camera, frame);
    require_color(renderer);
    require(!renderer.frame_plan().effective.software_primary &&
                renderer.frame_plan().primary.fallback == renderer::FrameFallback::RaySceneUnavailable,
            "Missing ray data must select and report the raster primary fallback.");

    // A back-facing, single-sided unlit sheet must not become an optical-volume
    // boundary merely because its retained thickness and transmission are positive.
    auto sheet_mesh = std::make_shared<assets::MeshAsset>();
    sheet_mesh->vertices = {
        {.position = {-4, -4, 0}, .normal = {0, 0, 1}},
        {.position = {4, -4, 0}, .normal = {0, 0, 1}},
        {.position = {0, 4, 0}, .normal = {0, 0, 1}},
    };
    sheet_mesh->indices = {0, 1, 2};
    sheet_mesh->min = {-4, -4, 0};
    sheet_mesh->max = {4, 4, 0};
    auto sheet = test::section(durable_id + 1);
    sheet.mesh = sheet_mesh;
    sheet.authored_outward_normals = false;
    sheet.material = object.material;
    sheet.material.base_color = {0.9F, 0.1F, 0.05F};
    sheet.material.double_sided = false;
    sheet.casts_shadows = false;
    test::set_translation(sheet, {0, 0, -1});
    world.sections.push_back(sheet);
    static_cast<void>(test::publish(renderer, world, true));
    frame = {};
    frame.ambient_occlusion = false;
    renderer.draw(world.camera, frame);
    require_color(renderer);
    require(renderer.capture_surface_ids().pixels[center] == durable_id,
            "Raster primary must reject a single-sided unlit back face despite stale optical settings.");
    frame.software_primary = true;
    renderer.draw(world.camera, frame);
    require_color(renderer);
    require(renderer.capture_surface_ids().pixels[center] == durable_id,
            "Software primary must apply ordinary sidedness to an unlit material with stale optical settings.");
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc < 2) {
            throw std::invalid_argument("Provide the staged asset directory.");
        }
        bool warp = true;
        bool validate = false;
        bool debug_layer = false;
        for (int index = 2; index < argc; ++index) {
            std::wstring_view const option = argv[index];
            warp &= option != L"--hardware";
            validate |= option == L"--validate";
            debug_layer |= option == L"--debug-layer";
        }
        auto const         validation = validate      ? graphics::ValidationMode::Gpu
                                        : debug_layer ? graphics::ValidationMode::Api
                                                      : graphics::ValidationMode::Default;
        graphics::Device   device(warp, validation);
        renderer::Renderer renderer(device, argv[1]);
        renderer.resize(width, height);
        verify_modes(renderer);
        device.wait_idle();
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
