#include "tests/support/graphics.h"
#include "tests/support/path_inspection.h"
#include "engine/assets/primitive_mesh.h"
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <format>
#include <iostream>
#include <iterator>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

constexpr unsigned width = 96;
constexpr unsigned height = 64;
using Rgb = std::array<float, 3>;

using tajs::test::require;

class EnvironmentFixture {
public:
    EnvironmentFixture()
        : path_(std::filesystem::current_path() / (L"reference-path-" + std::to_wstring(GetCurrentProcessId()) + L".hdr")) {
        std::ofstream output(path_, std::ios::binary);
        output << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 2\n";
        // RGBE decodes to each mantissa bin's midpoint. Both texels are identical.
        constexpr std::array<std::uint8_t, 8> pixels{128, 64, 16, 132, 128, 64, 16, 132};
        output.write(reinterpret_cast<const char*>(pixels.data()), pixels.size());
        output.close();
        require(static_cast<bool>(output), "Could not save reference HDR fixture.");
    }

    ~EnvironmentFixture() {
        std::error_code error;
        std::filesystem::remove(path_, error);
    }

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

auto read_environment(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("Could not read the HDR fixture.");
    return std::make_shared<const std::vector<std::uint8_t>>(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void check_shape(const platform::LinearImage& capture) {
    require(capture.width == width && capture.height == height && capture.pixels.size() == width * height * 4,
            "Reference readback must be screen-sized RGBA float data.");
    require(std::ranges::all_of(capture.pixels, [](float value) { return std::isfinite(value) && value >= 0; }),
            "Reference readback must contain finite nonnegative channels.");
}

void check_pixel(const platform::LinearImage& capture, unsigned x, unsigned y, Rgb expected, float tolerance = 0.0001f) {
    const auto* pixel = capture.pixels.data() + (y * capture.width + x) * 4;
    for (std::size_t channel = 0; channel < expected.size(); ++channel) {
        if (!std::isfinite(pixel[channel]) || std::abs(pixel[channel] - expected[channel]) > tolerance) {
            throw std::runtime_error(
                std::format("Reference pixel ({}, {}) channel {} was {}, expected {}.", x, y, channel, pixel[channel], expected[channel]));
        }
    }
    require(pixel[3] == 1.0f, "Reference output must carry opaque alpha.");
}

scene::EvaluatedStaticMeshSection& add_patch(scene::RenderWorldSnapshot& document) {
    auto& patch = document.sections.emplace_back(test::section(document.sections.size() + 1));
    test::set_scale(patch, {4, 4, 0.1f});
    return patch;
}

renderer::FrameOptions reference_options() {
    renderer::FrameOptions frame;
    frame.output = renderer::Output::PathReference;
    return frame;
}

void verify_direct(renderer::Renderer& viewer) {
    constexpr double pi = std::numbers::pi_v<double>;
    auto             document = test::world();
    document.camera.position = {0, 0, -6};
    document.lights.front().properties.direction = {0, 0, -1};
    document.lights.front().properties.color = {1, 1, 1};
    document.lights.front().properties.intensity = 10;
    auto& patch = add_patch(document);
    patch.material.base_color = {1, 1, 1};
    patch.material.roughness = 1;
    patch.material.metallic = 1;
    auto frame = reference_options();
    frame.reference_bounces = 1;
    frame.reference_samples = 1;
    const auto capture = [&] {
        test::publish(viewer, document, true);
        viewer.draw(document.camera, frame);
        return viewer.capture_linear(frame.output);
    };
    const auto check_center = [&](float expected, float tolerance) {
        check_pixel(capture(), width / 2, height / 2, {expected, expected, expected}, tolerance);
    };
    // Unity-Fresnel GGX, alpha=1, normal incidence: F=1, D=1/pi, visibility=1/4.
    const auto perpendicular = static_cast<float>(10 / (4 * pi));
    check_center(perpendicular, 0.001f);

    // Check both reuse and a fresh integration. Identical pixels from a
    // cached mean alone would not demonstrate isolation in the integrator.
    auto const baseline = viewer.capture_linear(frame.output);
    frame.direct_diffuse = frame.direct_specular = frame.surface_emission = false;
    frame.transmission = frame.participating_media = frame.visible_background = frame.environment_lighting = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.technique = renderer::Technique::Off;
    frame.reference_denoise = frame.temporal_antialiasing = frame.eye_adaptation = frame.frame_generation = true;
    frame.secondary.entries = 4096;
    frame.exposure_ev = -3;
    EXPECT_TRUE(capture().pixels == baseline.pixels);
    EXPECT_FALSE(viewer.frame_plan().executes(renderer::Stage::Reference));
    viewer.reset_surface_history();
    auto const isolated = capture();
    EXPECT_EQ(viewer.path_samples(), 1U);
    ASSERT_TRUE(viewer.frame_plan().executes(renderer::Stage::Reference));
    EXPECT_TRUE(isolated.pixels == baseline.pixels);
    check_pixel(isolated, width / 2, height / 2, {perpendicular, perpendicular, perpendicular}, .001F);
    for (auto stage : {renderer::Stage::Denoise, renderer::Stage::Upscaling, renderer::Stage::Reconstruction,
                       renderer::Stage::EyeAdaptation, renderer::Stage::Lighting, renderer::Stage::Probes})
        EXPECT_FALSE(viewer.frame_plan().executes(stage));

    // Keep the hostile mask for the point-light and blocker checks below.
    document.lights.front().properties.intensity = 0;
    auto& point = document.lights.emplace_back();
    point.entity = 2;
    point.position = {2, 0, -2.05f};
    point.properties.range = 20;
    point.properties.intensity = 80;
    // 80 cd / (2^2 + 2^2) = 10 lx perpendicular to the ray. A 45-degree
    // receiver and the rough GGX lobe give the remaining normal and masking terms.
    const double incidence_cosine = std::sqrt(0.5);
    const auto   point_expected = static_cast<float>(10 * incidence_cosine / (2 * pi * (1 + incidence_cosine)));
    check_center(point_expected, 0.035f);
    point.position = {4, 0, -4.05f};
    check_center(point_expected / 4, 0.008f);

    auto& blocker = document.sections.emplace_back(test::section(document.sections.size() + 1));
    test::set_translation(blocker, {1, 0, -1.05f});
    test::set_scale(blocker, {0.35f, 0.5f, 0.35f});
    check_center(0, 0.0001f);
    document.lights.back().properties.shadows = false;
    check_center(point_expected / 4, 0.008f);
}

void verify_primary_projection(renderer::Renderer& viewer, const std::filesystem::path& environment) {
    auto document = test::world();
    document.lights.front().properties.intensity = 0;
    document.environment.encoded = read_environment(environment);
    document.environment.strength = 0;
    document.camera.position = {10'000, -10'000, -6};
    document.camera.near_distance_m = 0.001f;
    document.camera.far_distance_m = 100'000;
    auto& patch = add_patch(document);
    test::set_translation(patch, {10'000, -10'000, 0});
    patch.material.emission = {2, 3, 5};
    auto frame = reference_options();
    frame.reference_bounces = 1;
    frame.reference_samples = 2;
    const auto check_center = [&](Rgb expected) {
        viewer.draw(document.camera, frame);
        check_pixel(viewer.capture_linear(frame.output), width / 2, height / 2, expected);
    };
    test::publish(viewer, document, true);
    check_center({2, 3, 5});
    document.camera.far_distance_m = 3;
    check_center({0, 0, 0});
    require(viewer.path_samples() == 1, "Changing only the far clip must restart the path mean.");
    document.camera.near_distance_m = 7;
    document.camera.far_distance_m = 100'000;
    check_center({0, 0, 0});
}

void verify_shading_normal(renderer::Renderer& viewer) {
    constexpr double pi = std::numbers::pi_v<double>;
    auto             document = test::world();
    document.camera.position = {0, 0, -6};
    document.lights.front().properties.direction = {1, 0, -1};
    document.lights.front().properties.color = {1, 1, 1};
    document.lights.front().properties.intensity = 10;
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices = {{{-10, -10, 0}, {0.8f, 0, -0.6f}}, {{0, 10, 0}, {0, 0, -1}}, {{10, -10, 0}, {0.8f, 0, -0.6f}}};
    mesh->indices = {0, 1, 2};
    mesh->min = {-10, -10, 0};
    mesh->max = {10, 10, 0};
    auto& object = document.sections.emplace_back(test::section(1));
    object.authored_outward_normals = false;
    object.mesh = mesh;
    object.material.base_color = {1, 1, 1};
    object.material.roughness = 1;
    object.material.metallic = 1;
    auto frame = reference_options();
    frame.reference_bounces = 1;
    test::publish(viewer, document, true);
    viewer.draw(document.camera, frame);
    // The center's barycentrics are [1/4, 1/2, 1/4]. The resulting normal is
    // normalize([0.4, 0, -0.8]), even though the geometric normal is [0, 0, -1].
    const double normal_z = 2 / std::sqrt(5.0);
    const double cosine_to_light = 3 / std::sqrt(10.0);
    const auto   expected = static_cast<float>(10 * cosine_to_light / (2 * pi * (cosine_to_light + normal_z)));
    check_pixel(viewer.capture_linear(frame.output), width / 2, height / 2, {expected, expected, expected}, 0.01f);
}

void verify_volume_attenuation(renderer::Renderer& viewer) {
    auto document = test::world();
    document.camera.position = {0, 0, -6};
    document.lights.front().properties.intensity = 0;
    auto& emitter = add_patch(document);
    emitter.transform._43 = 5.0f;
    test::set_scale(emitter, {12.0f, 12.0f, 0.1f});
    emitter.material.emission = {4, 2, 1};

    const auto add_volume = [&](float depth, DirectX::XMFLOAT3 color) {
        auto& volume = add_patch(document);
        test::set_scale(volume, {depth + 6.0f, depth + 6.0f, depth});
        volume.material.base_color = {1, 1, 1};
        volume.material.transmission = 1;
        volume.material.index_of_refraction = 1;
        volume.material.thickness_m = 0.1f;
        volume.material.attenuation_color = color;
        volume.material.attenuation_distance_m = 2;
    };
    auto frame = reference_options();
    frame.reference_samples = 1;
    frame.reference_bounces = 5;
    const auto check_center = [&](Rgb expected) {
        test::publish(viewer, document, true);
        viewer.draw(document.camera, frame);
        check_pixel(viewer.capture_linear(frame.output), width / 2, height / 2, expected, 0.003f);
    };
    add_volume(2, {0.25f, 0.5f, 1});
    // Matched IORs transmit straight through. The ray crosses two metres of
    // the box, so Beer attenuation equals the authored color at that distance.
    check_center({1, 1, 1});

    // No scattering medium, indirect reflection or camera emission is
    // needed for a delta transmission through an absorbing solid.
    auto interactive = frame;
    interactive.output = renderer::Output::Lighting;
    interactive.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    interactive.path_transport = true;
    interactive.participating_media = interactive.surface_emission = false;
    interactive.diffuse_indirect = scene::DiffuseIndirect::Off;
    interactive.specular_indirect = scene::SpecularIndirect::Off;
    interactive.path_pixel = std::array{width / 2, height / 2};
    viewer.draw(document.camera, interactive);
    check_pixel(viewer.capture_linear(), width / 2, height / 2, {1, 1, 1}, .003F);
    test::check_path_sample(*viewer.latest_completed_frame(), viewer.capture_linear(), renderer::TransportTerm::Transmission);
    interactive.transmission = false;
    viewer.draw(document.camera, interactive);
    check_pixel(viewer.capture_linear(), width / 2, height / 2, {0, 0, 0});
    test::check_path_sample(*viewer.latest_completed_frame(), viewer.capture_linear());

    document.sections[1].transform._33 = 4;
    check_center({0.25f, 0.5f, 1});

    add_volume(2, {1, 0.5f, 0.25f});
    // The inner volume displaces two metres of the outer one and restores
    // the outer medium for the final segment. Russian roulette multiplies
    // surviving RGB paths by a scalar, so the band ratios remain precise.
    constexpr unsigned nested_width = 32;
    constexpr unsigned nested_height = 24;
    viewer.resize(nested_width, nested_height);
    frame.reference_samples = 64;
    test::publish(viewer, document, true);
    for (unsigned pass = 0; pass < frame.reference_samples; ++pass) {
        viewer.draw(document.camera, frame);
    }
    const auto  image = viewer.capture_linear(frame.output);
    const auto* pixel = image.pixels.data() + ((nested_height / 2) * nested_width + nested_width / 2) * 4;
    require(pixel[0] > 0.0f && std::abs(pixel[1] / pixel[0] - 0.5f) < 0.005f && std::abs(pixel[2] / pixel[0] - 0.25f) < 0.005f,
            "A nested dielectric path must resume the outer absorption after exiting the inner volume.");
    viewer.resize(width, height);
}

void verify_diffuse_volume(renderer::Renderer& viewer, const std::filesystem::path& environment) {
    auto document = test::world();
    document.camera.position = {0, 0, -6};
    document.lights.front().properties.intensity = 0;
    document.environment.encoded = read_environment(environment);
    document.environment.strength = 0.5f;

    // Single-sided outward faces require the volume query rule for the exit.
    auto& slab = add_patch(document);
    slab.authored_outward_normals = false;
    slab.mesh = assets::primitive_mesh(assets::PrimitiveKind::Box);
    test::set_scale(slab, {200.0f, 200.0f, 2.0f});
    slab.material.double_sided = false;
    slab.material.index_of_refraction = 1.0f;
    slab.material.specular_factor = 0.0f;
    slab.material.diffuse_transmission = 1.0f;
    slab.material.thickness_m = 0.1f;
    auto frame = reference_options();
    frame.reference_samples = 1;
    frame.reference_bounces = 3;

    const auto capture = [&] {
        test::publish(viewer, document, true);
        viewer.draw(document.camera, frame);
        return viewer.capture_linear(frame.output);
    };
    constexpr Rgb sky{4.015625f, 2.015625f, 0.515625f};
    // Unit diffuse transmission with zero interface reflection preserves a
    // uniform environment through both boundaries of a nonabsorbing slab.
    check_pixel(capture(), width / 2, height / 2, sky);

    slab.material.attenuation_color = {0.25f, 0.5f, 1.0f};
    slab.material.attenuation_distance_m = 2.0f;
    const auto filtered = capture();
    check_shape(filtered);
    const auto* pixel = filtered.pixels.data() + ((height / 2) * width + width / 2) * 4;
    // Every scattered interior direction from the center travels at least
    // two metres, so the authored attenuation color is an upper bound.
    require(pixel[0] <= sky[0] * 0.25f + 0.001f && pixel[1] <= sky[1] * 0.5f + 0.001f && std::abs(pixel[2] - sky[2]) < 0.001f,
            "Diffuse transmission through single-sided volume boundaries must apply the interior Beer filter.");
}

void verify_indirect(renderer::Renderer& viewer, const std::filesystem::path& environment) {
    constexpr unsigned size = 32;
    constexpr unsigned sample_count = 128;
    viewer.resize(size, size);
    auto document = test::world();
    document.camera.position = {0, 0, -6};
    document.lights.front().properties.intensity = 0;
    document.environment.encoded = read_environment(environment);
    document.environment.strength = 0.5f;
    for (unsigned metal = 0; metal < 2; ++metal) {
        auto& patch = add_patch(document);
        patch.transform._41 = metal ? 4.0f : -4.0f;
        test::set_scale(patch, {8, 16, 0.1f});
        patch.material.base_color = {1, 1, 1};
        patch.material.roughness = 1;
        patch.material.metallic = static_cast<float>(metal);
    }
    auto frame = reference_options();
    frame.reference_bounces = 1;
    frame.reference_samples = sample_count;
    test::publish(viewer, document, true);
    viewer.draw(document.camera, frame);
    check_pixel(viewer.capture_linear(frame.output), size / 2, size / 2, {0, 0, 0});

    frame.reference_bounces = 2;
    for (unsigned pass = 0; pass < sample_count; ++pass) {
        viewer.draw(document.camera, frame);
        require(viewer.path_samples() == pass + 1, "The bounce count starts a new running mean.");
    }
    const auto                      image = viewer.capture_linear(frame.output);
    constexpr std::array<double, 3> radiance{4.015625, 2.015625, 0.515625};
    // With normal incidence and a unity-Fresnel alpha=1 GGX conductor, integrating
    // the correlated Smith term over the hemisphere gives int_0^1 u / (1 + u) du.
    const double metal_reflectance = 1 - std::log(2.0);
    // The same integral applies to dielectric specular with its Fresnel term.
    // The dielectric diffuse term integrates analytically to 0.96^2 * 20/21.
    double             dielectric_reflectance = 0.96 * 0.96 * 20 / 21;
    constexpr unsigned intervals = 4096;
    for (unsigned index = 0; index < intervals; ++index) {
        const double u = (index + 0.5) / intervals;
        const double fresnel = 0.04 + 0.96 * std::pow(1 - std::sqrt((1 + u) / 2), 5);
        dielectric_reflectance += fresnel * u / (1 + u) / intervals;
    }
    constexpr unsigned patch_width = 4;
    for (unsigned metal = 0; metal < 2; ++metal) {
        const unsigned x_start = metal != 0 ? size / 2 + 1 : size / 2 - patch_width - 1;
        const double   reflectance = metal ? metal_reflectance : dielectric_reflectance;
        for (unsigned channel = 0; channel < 3; ++channel) {
            double sum = 0;
            for (unsigned y = (size - patch_width) / 2; y < (size + patch_width) / 2; ++y) {
                for (unsigned x = x_start; x < x_start + patch_width; ++x) {
                    sum += image.pixels[(y * size + x) * 4 + channel];
                }
            }
            const double measured = sum / (patch_width * patch_width * radiance[channel]);
            // Nearby pixels view the plane slightly off normal. The tolerance includes
            // that angular variation and the stochastic error of 2048 samples.
            if (!std::isfinite(measured) || std::abs(measured - reflectance) > 0.015) {
                throw std::runtime_error(std::format("{} HDR hemispherical reflectance was {}, expected {}.",
                                                     metal ? "Conductor" : "Dielectric", measured, reflectance));
            }
        }
    }
    frame.exposure_ev = -4;
    viewer.draw(document.camera, frame);
    require(viewer.path_samples() == sample_count && viewer.capture_linear(frame.output).pixels == image.pixels,
            "Display exposure must leave the completed reference mean and samples unchanged.");

    viewer.resize(size + 1, size);
    viewer.resize(size, size);
    for (unsigned pass = 0; pass < sample_count; ++pass) {
        viewer.draw(document.camera, frame);
    }
    require(viewer.capture_linear(frame.output).pixels == image.pixels,
            "Replaying the same camera and scene must exactly reproduce the scene-linear mean on one backend.");
}

void verify_roulette_energy(renderer::Renderer& viewer) {
    // At near-normal incidence a smooth white metal returns nearly all
    // incident light. Two facing emitters therefore contribute one unit
    // per hit in the mirror limit. Dropping survival compensation biases
    // the seven-hit result low even when both schedules agree.
    auto document = test::world();
    document.camera.position = {0, 0, 0};
    document.camera.vertical_fov_degrees = 10.F;
    document.lights.clear();
    for (float z : {-1.F, 1.F}) {
        auto& patch = add_patch(document);
        test::set_scale(patch, {64.F, 64.F, .1F});
        test::set_translation(patch, {0, 0, z});
        patch.material.base_color = {1, 1, 1};
        patch.material.metallic = 1;
        patch.material.roughness = 0;
        patch.material.emission = {1, 1, 1};
    }
    viewer.resize(width, height);
    test::publish(viewer, document, true);
    auto frame = reference_options();
    frame.reference_bounces = 7;
    frame.reference_samples = 1;
    frame.mesh_light_sampling = false;
    for (bool wave : {true, false}) {
        frame.path_wavefront = wave;
        viewer.reset_surface_history();
        viewer.draw(document.camera, frame);
        auto const done = viewer.latest_completed_frame();
        require(done && !done->path_kernels.empty() == wave, "Unexpected roulette test schedule.");
        auto const image = viewer.capture_linear(frame.output);
        check_shape(image);
        double sum = 0, squares = 0, peak = 0;
        for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
            double const value = image.pixels[i];
            sum += value;
            squares += value * value;
            peak = std::max(peak, value);
        }
        double const mean = sum / (width * height);
        double const variance = squares / (width * height) - mean * mean;
        std::cout << std::format("Mirror roulette wave={} mean={} variance={} peak={}\n", wave, mean, variance, peak);
        // Allow for finite roughness, rare escaping rays and sampling error.
        EXPECT_NEAR(mean, 7., .10);
        EXPECT_GT(peak, 7.3);
        // A disabled policy must invalidate a completed one-sample history.
        frame.path_roulette_start = 0;
        viewer.draw(document.camera, frame);
        auto const disabled = viewer.capture_linear(frame.output);
        check_shape(disabled);
        for (std::size_t i = 0; i < disabled.pixels.size(); i += 4)
            ASSERT_LE(disabled.pixels[i], 7.01F);
        frame.path_uniform_tlas = true;
        viewer.draw(document.camera, frame);
        EXPECT_TRUE(viewer.capture_linear(frame.output).pixels == disabled.pixels);
        frame.path_roulette_start = 1;
        frame.path_roulette_min = 100;
        frame.path_roulette_max = 100;
        viewer.draw(document.camera, frame);
        auto const certain = viewer.capture_linear(frame.output);
        check_shape(certain);
        // Certain survival still consumes random numbers.
        for (std::size_t i = 0; i < certain.pixels.size(); i += 4)
            ASSERT_LE(certain.pixels[i], 7.01F);
        frame.path_roulette_min = 1;
        frame.path_roulette_max = 1;
        viewer.draw(document.camera, frame);
        auto const early = viewer.capture_linear(frame.output);
        check_shape(early);
        unsigned first_only = 0;
        for (std::size_t i = 0; i < early.pixels.size(); i += 4)
            first_only += early.pixels[i] == 1.F;
        EXPECT_GT(first_only, width * height * 9U / 10U);
        frame.path_roulette_start = 3;
        frame.path_roulette_min = 5;
        frame.path_roulette_max = 95;
        frame.path_uniform_tlas = false;
    }
}

void verify_lab_material_check(renderer::Renderer& viewer) {
    const auto fixture = scene::open_scene(test::lab_level("MaterialChecks.tscene"));
    const auto document = scene::extract_render_world(fixture.document, fixture.assets);
    auto       frame = renderer::frame_options(fixture.render_settings);
    renderer::select_frame_output(frame, renderer::Output::PathReference);
    frame.reference_samples = 8;
    frame.reference_bounces = 4;
    viewer.resize(width, height);
    test::publish(viewer, document, true);
    for (unsigned sample = 0; sample < frame.reference_samples; ++sample) {
        viewer.draw(document.camera, frame);
    }
    const auto capture = viewer.capture_linear(frame.output);
    check_shape(capture);
    check_pixel(capture, 30, height / 2, {1.0f, 1.0f, 1.0f});
    check_pixel(capture, width / 2, height / 2, {0.25f, 0.5f, 1.0f}, 0.001f);
    check_pixel(capture, 66, height / 2, {1.0f, 1.0f, 1.0f});
}

void run(const std::filesystem::path& assets, graphics::ValidationMode validate) {
    graphics::Device   device(validate);
    renderer::Renderer viewer(device, assets);
    viewer.resize(width, height);

    auto document = test::world();
    document.lights.front().properties.intensity = 0;
    document.camera.position = {0, 0, -6};
    auto& patch = add_patch(document);
    patch.material.emission = {2.5f, 0.5f, 0.125f};
    auto frame = reference_options();
    frame.reference_bounces = 1;
    frame.reference_samples = 4;
    // Exposure applies only to the display preview.
    frame.exposure_ev = 1.5f;
    const auto capture = [&] { return viewer.capture_linear(renderer::Output::PathReference); };
    const auto draw = [&] { viewer.draw(document.camera, frame); };

    test::publish(viewer, document, true);
    require(viewer.path_samples() == 0, "Initial reference history must be empty.");
    draw();
    require(viewer.path_samples() == 1, "The first draw should add one path sample.");
    auto first = capture();
    check_shape(first);
    check_pixel(first, width / 2, height / 2, {2.5f, 0.5f, 0.125f});

    for (unsigned frame_index = 0; frame_index < 5; ++frame_index) {
        draw();
    }
    require(viewer.path_samples() == 4, "Path history should stop at the requested sample count.");
    auto accumulated = capture();
    check_shape(accumulated);
    check_pixel(accumulated, width / 2, height / 2, {2.5f, 0.5f, 0.125f});

    frame.continuous_reference = true;
    draw();
    draw();
    require(viewer.path_samples() == 6, "Live Path Reference must keep accumulating past the capture limit.");
    frame.continuous_reference = false;
    draw();
    ASSERT_EQ(viewer.path_samples(), 1U);
    EXPECT_TRUE(capture().pixels == first.pixels);
    for (unsigned sample = 1; sample < frame.reference_samples; ++sample)
        draw();
    ASSERT_EQ(viewer.path_samples(), frame.reference_samples);
    EXPECT_TRUE(capture().pixels == accumulated.pixels);

    auto& emission = document.sections.front().material.emission;
    emission = {0.25f, 1.25f, 3.0f};
    test::publish(viewer, document, true);
    require(viewer.path_samples() == 0, "An authored material edit should invalidate path history.");
    draw();
    require(viewer.path_samples() == 1, "A material edit should start a new running mean.");
    check_pixel(capture(), width / 2, height / 2, {0.25f, 1.25f, 3.0f});

    draw();
    require(viewer.path_samples() == 2, "The unchanged scene should keep accumulating.");
    document.camera.position.x = 0.25f;
    draw();
    require(viewer.path_samples() == 1, "Moving the camera should restart accumulation.");
    check_pixel(capture(), width / 2, height / 2, {0.25f, 1.25f, 3.0f});

    const EnvironmentFixture environment;
    document.sections.clear();
    document.environment.encoded = read_environment(environment.path());
    document.environment.strength = 0.5f;
    document.environment.yaw_degrees = 37.0f;
    test::publish(viewer, document, true);
    require(viewer.path_samples() == 0, "Replacing geometry and environment should reset the path mean.");
    draw();
    draw();
    require(viewer.path_samples() == 2, "An empty geometry scene should still accumulate its HDR background.");
    auto sky = capture();
    check_shape(sky);
    for (const auto [x, y] : {std::pair{0u, 0u}, std::pair{width / 2, height / 2}, std::pair{width - 1, height - 1}}) {
        check_pixel(sky, x, y, {4.015625f, 2.015625f, 0.515625f});
    }
    verify_direct(viewer);
    verify_primary_projection(viewer, environment.path());
    verify_shading_normal(viewer);
    verify_volume_attenuation(viewer);
    verify_diffuse_volume(viewer, environment.path());
    verify_indirect(viewer, environment.path());
    verify_lab_material_check(viewer);
    verify_roulette_energy(viewer);
}

} // namespace

TEST(RendererReferencePathGpu, Contracts) {
    auto const validate = tajs::test::validation();
    run(tajs::test::shader_assets(), validate);
}
