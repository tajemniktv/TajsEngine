#include "tests/support/primary_cases.h"
#include "tests/support/graphics.h"
#include "tests/support/path_inspection.h"
#include "engine/assets/density_grid.h"
#include "engine/assets/absorption_spectrum.h"
#include "tests/support/render_fixture.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/graphics/resources/resource.h"

#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <iostream>
#include <numbers>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace tajs;
using Microsoft::WRL::ComPtr;
using Rgb = std::array<double, 3>;
constexpr unsigned extent = 9;
constexpr double   pi = std::numbers::pi;
constexpr double   fiber_eta = 1.55;
constexpr Rgb      fiber_absorption{.1, .5, 1.3};

using tajs::test::require;
void expect(Rgb actual, Rgb expected, double tolerance, char const* message) {
    for (unsigned c = 0; c < 3; ++c)
        if (!std::isfinite(actual[c]) || std::abs(actual[c] - expected[c]) > tolerance)
            throw std::runtime_error(std::format("{} channel {}: got {}, expected {}.", message, c, actual[c], expected[c]));
}
Rgb mean(platform::LinearImage const& image) {
    Rgb value{};
    for (std::size_t i = 0; i < image.pixels.size(); i += 4)
        for (unsigned c = 0; c < 3; ++c) {
            require(std::isfinite(image.pixels[i + c]) && image.pixels[i + c] >= 0, "PBRT transport must remain finite and nonnegative.");
            value[c] += image.pixels[i + c];
        }
    for (auto& c : value)
        c /= image.width * image.height;
    return value;
}

double fiber_fresnel(double cosine) {
    double const transmitted = std::sqrt(1 - (1 - cosine * cosine) / (fiber_eta * fiber_eta));
    double const s = (cosine - fiber_eta * transmitted) / (cosine + fiber_eta * transmitted);
    double const p = (fiber_eta * cosine - transmitted) / (fiber_eta * cosine + transmitted);
    return (s * s + p * p) / 2;
}

Rgb fiber_center_albedo() {
    Rgb          albedo;
    double const f = fiber_fresnel(1);
    for (unsigned c = 0; c < albedo.size(); ++c) {
        double const t = std::exp(-2 * fiber_absorption[c]);
        albedo[c] = f + (1 - f) * (1 - f) * t / (1 - f * t);
    }
    return albedo;
}

double fiber_center_longitudinal(double variance) {
    double const a = 1 / variance;
    double       bessel = 1;
    double       term = 1;
    // At zero longitudinal angle the integral uses I0(1/v). Double
    // precision permits its unscaled series for these fixed variances.
    for (unsigned k = 1; k < 100; ++k) {
        term *= a * a / (4 * k * k);
        bessel += term;
    }
    return bessel / (2 * variance * std::sinh(a));
}

double fiber_center_azimuth(double angle) {
    double const beta = .3;
    double const scale = std::sqrt(pi / 8) * (.265 * beta + 1.194 * beta * beta + 5.372 * std::pow(beta, 22));
    double const e = std::exp(-angle / scale);
    return e / (scale * (1 + e) * (1 + e) * std::tanh(pi / (2 * scale)));
}

double fiber_center_variance() {
    double const beta = .3;
    double const width = .726 * beta + .812 * beta * beta + 3.7 * std::pow(beta, 20);
    return width * width;
}

Rgb fiber_center_direct(bool backlit) {
    double const f = fiber_fresnel(1);
    double const variance = fiber_center_variance();
    double const reflection = fiber_center_longitudinal(variance) * fiber_center_azimuth(backlit ? pi : 0);
    double const transmission = fiber_center_longitudinal(.25 * variance) * fiber_center_azimuth(backlit ? 0 : pi);
    double const internal = fiber_center_longitudinal(4 * variance) * fiber_center_azimuth(backlit ? pi : 0);
    double const tail = fiber_center_longitudinal(4 * variance) / (2 * pi);
    Rgb          response;
    for (unsigned c = 0; c < response.size(); ++c) {
        double const t = std::exp(-2 * fiber_absorption[c]);
        double const tt = (1 - f) * (1 - f) * t;
        double const ft = f * t;
        response[c] = f * reflection + tt * (transmission + ft * (internal + ft * tail / (1 - ft)));
    }
    return response;
}

void interface_math(graphics::Device& device, std::filesystem::path const& assets) {
    constexpr unsigned       contract_width = 32;
    graphics::DescriptorHeap heap(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                                  L"PBRT transport math");
    auto output = graphics::create_texture_2d(device.native(), contract_width, 1, DXGI_FORMAT_R32G32B32A32_FLOAT,
                                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                              L"PBRT transport oracle");
    D3D12_UNORDERED_ACCESS_VIEW_DESC view{.Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
    device.native().CreateUnorderedAccessView(output.Get(), nullptr, &view, heap.cpu(0));
    D3D12_DESCRIPTOR_RANGE    range{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 1};
    D3D12_ROOT_PARAMETER      parameter{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1, &range}};
    D3D12_ROOT_SIGNATURE_DESC description{.NumParameters = 1, .pParameters = &parameter};
    ComPtr<ID3DBlob>          serialized, error;
    graphics::check(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error),
                    "Serialize PBRT transport test root");
    ComPtr<ID3D12RootSignature> root;
    graphics::check(
        device.native().CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
        "Create PBRT transport test root");
    auto const pipeline = test::compute_pipeline(device, *root.Get(), assets / "PbrtTransportMath.dxil");
    auto&      list = device.begin();
    auto*      native_heap = heap.native();
    list.SetDescriptorHeaps(1, &native_heap);
    list.SetComputeRootSignature(root.Get());
    list.SetComputeRootDescriptorTable(0, heap.gpu(0));
    list.SetPipelineState(pipeline.Get());
    list.Dispatch(2, 1, 1);
    device.submit(true);
    auto const                                       bytes = device.read_texture_2d(*output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    std::array<std::array<float, 4>, contract_width> values;
    require(bytes.size() == sizeof(values), "PBRT math shader readback layout differs.");
    std::memcpy(values.data(), bytes.data(), sizeof(values));
    // Cosine measure projects to uniform area on the unit disk. The disks
    // containing 36% and 64% of the mass have radii 3/5 and 4/5.
    constexpr std::array axes{Rgb{1, 0, 0}, Rgb{0, 1, 0}, Rgb{-1, 0, 0}, Rgb{0, -1, 0}};
    for (unsigned i = 24; i < contract_width; ++i) {
        const auto&  sample = values[i];
        const auto&  axis = axes[i % 4];
        const double radius = i < 28 ? .6 : .8;
        const double cosine = i < 28 ? .8 : .6;
        EXPECT_NEAR(sample[0], radius * axis[0], 2e-6) << i;
        EXPECT_NEAR(sample[1], radius * axis[1], 2e-6) << i;
        EXPECT_NEAR(sample[2], cosine, 2e-6) << i;
        EXPECT_NEAR(sample[3], cosine / pi, 2e-6) << i;
    }
    auto const check = [&](unsigned row, Rgb rgb, float state) {
        expect({values[row][0], values[row][1], values[row][2]}, rgb, .000004, "PBRT interface mathematical oracle");
        require(std::abs(values[row][3] - state) < .000001F, "PBRT interface branch/state differs from the oracle.");
    };
    check(0, {-1.0 / 3.0, 0, -std::sqrt(8.0 / 9.0)}, 1);
    double const eta = .763F;
    check(1, {-.5 / eta, 0, -std::sqrt(1 - .25 / (eta * eta))}, 1);
    check(2, {-std::sqrt(.75), 0, .5}, 0);
    check(3, {-.5 * eta, 0, -std::sqrt(1 - .25 * eta * eta)}, 1);
    check(4, {.04, .04, .04}, 1);
    check(5, {1.0 / 13, 1.0 / 13, 1.0 / 13}, 1);
    check(6, {4.0 / 9, 4.0 / 9, 4.0 / 9}, 1);
    check(7, {1, 1, 1}, 1);
    check(8, {1, 1, 1}, 0);
    check(9, {1, 1, 1}, 1);
    check(10, {std::exp(-.4), 1, std::exp(-.8)}, 1);
    check(11, {0, 1, 0}, 1);
    check(12, {.3, .5, .7}, .4F);
    check(13, {1.0 / 3, .4, 3.0 / 7}, .4F);
    check(14, {.4, .6, .8}, 1);
    check(15, {0, .25, 1}, 0);
    check(16, fiber_center_albedo(), 1);
    check(17, fiber_center_direct(false), 1);
    check(18, fiber_center_direct(true), 1);
    double const off_center = fiber_fresnel(.8) * fiber_center_longitudinal(fiber_center_variance()) * fiber_center_azimuth(0);
    check(19, {off_center, off_center, off_center}, 1);
    // Midpoint solid-angle quadrature and stratified samples have different
    // integration error. The latter also resolves the coarse hemisphere bin.
    expect({values[20][0], values[20][1], values[20][3]}, {1, 1, 1}, .002, "Lossless fiber response and PDF integrate to one");
    expect({values[21][0], values[21][1], values[21][2]}, fiber_center_albedo(), .003,
           "Chromatic fiber importance sampling matches integrated attenuation");
    require(values[21][3] == 1, "Colored hair samples must all produce finite non-boundary events.");
    expect({values[22][0], values[22][1], values[22][2]}, {1, 1, 1}, .000004, "Lossless sample weights must be one");
    require(std::isfinite(values[22][3]) && std::abs(values[22][3] - values[20][2]) < .02F,
            "The sampler must reproduce the PDF's back hemisphere mass.");
    check(23, {1, 1, 1}, 1);
}

std::shared_ptr<std::vector<std::uint8_t> const> white_environment() {
    constexpr std::string_view            header = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 2\n";
    auto                                  bytes = std::make_shared<std::vector<std::uint8_t>>(header.begin(), header.end());
    constexpr std::array<std::uint8_t, 8> pixels{128, 128, 128, 129, 128, 128, 128, 129};
    bytes->insert(bytes->end(), pixels.begin(), pixels.end());
    return bytes;
}
std::shared_ptr<assets::MeshAsset const> plane(bool positive) {
    auto        mesh = std::make_shared<assets::MeshAsset>();
    float const z = positive ? 1.F : -1.F;
    mesh->vertices = {{.position = {-3, -3, 0}, .normal = {0, 0, z}, .tangent = {1, 0, 0, 1}},
                      {.position = {3, -3, 0}, .normal = {0, 0, z}, .tangent = {1, 0, 0, 1}},
                      {.position = {3, 3, 0}, .normal = {0, 0, z}, .tangent = {1, 0, 0, 1}},
                      {.position = {-3, 3, 0}, .normal = {0, 0, z}, .tangent = {1, 0, 0, 1}}};
    mesh->indices = positive ? std::vector<std::uint32_t>{0, 1, 2, 0, 2, 3} : std::vector<std::uint32_t>{0, 2, 1, 0, 3, 2};
    mesh->min = {-3, -3, 0};
    mesh->max = {3, 3, 0};
    return mesh;
}
scene::EvaluatedStaticMeshSection slab_face(unsigned id, float z, bool positive, assets::SurfaceMaterial material) {
    auto face = test::section(id);
    face.mesh = plane(positive);
    face.material = material;
    test::set_translation(face, {0, 0, z});
    return face;
}
scene::RenderWorldSnapshot base_world() {
    auto world = test::world();
    world.camera.position = {0, 0, -4};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = .1F;
    world.lights.front().properties.intensity = 0;
    world.lights.front().properties.color = {1, 1, 1};
    world.lights.front().properties.direction = {0, 0, -1};
    return world;
}
Rgb reference(renderer::Renderer& viewer, scene::RenderWorldSnapshot const& world, unsigned samples = 1, unsigned bounces = 1) {
    static_cast<void>(test::publish(viewer, world, true));
    renderer::FrameOptions frame;
    frame.output = renderer::Output::PathReference;
    frame.reference_samples = samples;
    frame.reference_samples_per_frame = 16;
    frame.reference_bounces = bounces;
    viewer.draw(world.camera, frame);
    while (viewer.path_samples() < samples)
        viewer.draw(world.camera, frame);
    return mean(viewer.capture_linear(frame.output));
}

void fiber_lighting(renderer::Renderer& viewer) {
    auto world = base_world();
    world.environment.strength = 0;
    world.lights.front().properties.intensity = 1;
    world.lights.front().properties.shadows = false;
    assets::SurfaceMaterial material;
    material.hair = true;
    material.hair_absorption = {.1F, .5F, 1.3F};
    material.hair_alpha_degrees = 0;
    material.index_of_refraction = static_cast<float>(fiber_eta);
    // A workflow switch can retain previous slider values for authoring.
    // These inactive settings must not create emission or a medium boundary.
    material.unlit = true;
    material.null_interface = material.medium_interface = true;
    material.transmission = 1;
    material.thickness_m = 2;
    world.sections = {slab_face(1, 0, false, material)};
    world.sections.front().authored_outward_normals = false;
    for (bool const backlit : {false, true}) {
        world.lights.front().properties.direction = {0, 0, backlit ? 1.F : -1.F};
        auto const expected = fiber_center_direct(backlit);
        expect(reference(viewer, world), expected, .005, "Ray material upload and directional lighting must use the fiber response");
        renderer::FrameOptions frame;
        frame.output = renderer::Output::Lighting;
        viewer.draw(world.camera, frame);
        expect(mean(viewer.capture_linear(frame.output)), expected, .005, "Raster directional lighting must agree with the fiber response");
    }
    world.lights.front().properties.intensity = 0;
    world.environment.encoded = white_environment();
    world.environment.strength = 1;
    auto const sampled = reference(viewer, world, 128, 2);
    world.sections.clear();
    auto const white = reference(viewer, world);
    Rgb        expected = fiber_center_albedo();
    for (unsigned c = 0; c < expected.size(); ++c) {
        expected[c] *= white[c];
    }
    expect(sampled, expected, .02, "Fiber continuation in a white environment must match its directional albedo");
}

void first_receiver(renderer::Renderer& viewer) {
    auto world = base_world();
    world.environment.strength = 0;
    world.lights.front().properties.intensity = 1;
    assets::SurfaceMaterial patch;
    patch.base_color = {.5F, .25F, .125F};
    patch.emission = {.125F, .25F, .5F};
    world.sections = {slab_face(1, 0, false, patch)};
    static_cast<void>(test::publish(viewer, world, true));

    renderer::FrameOptions frame;
    frame.path_transport = true;
    frame.reference_bounces = 1;
    frame.reference_samples = 1;
    auto const sample = [&] {
        viewer.draw(world.camera, frame);
        auto const& plan = viewer.frame_plan();
        require(plan.integrates_paths() && plan.executes(renderer::Stage::Reference),
                "Changing the first receiver response must restart a saturated path history.");
        return mean(viewer.capture_linear(frame.output));
    };
    for (bool software : {true, false}) {
        (software ? tajs::test::software_primary : tajs::test::visibility_buffer).apply(frame);
        auto const full = sample();
        require(viewer.frame_plan().path_uses_surface() == !software, "Both path primary estimators must be exercised.");
        frame.direct_specular = false;
        frame.surface_emission = false;
        auto const diffuse = sample();
        frame.direct_diffuse = false;
        frame.direct_specular = true;
        auto const glossy = sample();
        frame.direct_specular = false;
        frame.surface_emission = true;
        auto const emitted = sample();
        expect(emitted, {.125, .25, .5}, .00001, "Emission is independent of analytic lobes");
        for (unsigned c = 0; c < 3; ++c) {
            require(diffuse[c] > 0 && glossy[c] > 0, "Both direct lobes must contribute.");
            EXPECT_NEAR(full[c], diffuse[c] + glossy[c] + emitted[c], .00001);
        }
        frame.surface_emission = false;
        expect(sample(), {}, .000001, "All first-hit sources disabled");
        frame.output = renderer::Output::PathReference;
        expect(sample(), full, .0001, "Reference transport must ignore the interactive contribution mask");
        frame.output = renderer::Output::Lighting;
        frame.direct_diffuse = frame.direct_specular = frame.surface_emission = true;
    }
}

void boundaries(renderer::Renderer& viewer) {
    auto world = base_world();
    world.environment.encoded = white_environment();
    auto const              white = reference(viewer, world);
    assets::SurfaceMaterial medium;
    medium.null_interface = medium.medium_interface = true;
    medium.medium_inside_absorption = {.2F, .4F, .7F};
    world.sections = {slab_face(1, -1, false, medium), slab_face(2, 1, true, medium)};
    Rgb wanted;
    for (unsigned c = 0; c < 3; ++c)
        wanted[c] = white[c] * std::exp(-2 * std::array{.2, .4, .7}[c]);
    expect(reference(viewer, world), wanted, .00001,
           "Depth-one path must cross two independent null meshes and integrate the actual two-metre Beer distance");
    // The first intersection is a null boundary, not the owner of the
    // radiance. Check an endpoint, then a free flight before a sky miss.
    auto sample = [&](renderer::FrameOptions f, renderer::TransportTerm term) {
        viewer.reset_surface_history();
        viewer.draw(world.camera, f);
        auto const done = viewer.latest_completed_frame();
        test::check_path_sample(*done, viewer.capture_linear(), term);
        require(done->path_inspection.has_value(), "Missing null-interface path sample");
        auto const& hit = *done->path_inspection;
        EXPECT_EQ(hit.state, renderer::PathSampleInspection::State::Hit);
        EXPECT_NEAR(hit.position[2], -1., .00001);
        return hit;
    };
    renderer::FrameOptions pick;
    pick.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    pick.path_transport = true;
    pick.reference_samples = pick.reference_bounces = 1;
    pick.path_pixel = std::array{extent / 2, extent / 2};
    auto const sky = sample(pick, renderer::TransportTerm::Background);
    for (unsigned c = 0; c < 3; ++c)
        EXPECT_NEAR(sky.radiance[c], wanted[c], .00001);
    assets::SurfaceMaterial endpoint;
    endpoint.emission = {1, 2, 3};
    auto glow = world;
    glow.sections.push_back(slab_face(3, 2, false, endpoint));
    test::publish(viewer, glow, true);
    auto const lamp = sample(pick, renderer::TransportTerm::Emission);
    for (unsigned c = 0; c < 3; ++c)
        EXPECT_NEAR(lamp.radiance[c], (c + 1) * std::exp(-2 * std::array{.2, .4, .7}[c]), .00001);
    auto scattering = world;
    for (auto& face : scattering.sections) {
        face.material.medium_inside_absorption = {};
        face.material.medium_inside_scattering = {.5F, .5F, .5F};
    }
    test::publish(viewer, scattering, true);
    pick.reference_bounces = 2;
    pick.visible_background = false;
    // With a black camera miss, only paths that scatter exactly once
    // then escape to the uniform sky can be bright. Find one within a fixed budget.
    bool escaped = false;
    for (unsigned seed = 0; seed < 32 && !escaped; ++seed) {
        pick.path_seed = seed;
        auto const fog = sample(pick, renderer::TransportTerm::Media);
        if (fog.radiance[0] <= 0)
            continue;
        escaped = true;
        pick.visible_background = true;
        auto const visible = sample(pick, renderer::TransportTerm::Media);
        EXPECT_EQ(fog.radiance, visible.radiance);
        pick.environment_lighting = false;
        EXPECT_EQ(sample(pick, renderer::TransportTerm::Media).radiance, renderer::PathSampleInspection::RGB{});
    }
    EXPECT_TRUE(escaped);

    // The exit can be authored with the same normal as the entry and reversed
    // inside/outside names; it must not depend on mesh-instance stack matching.
    auto outside = medium;
    outside.medium_inside_absorption = {};
    outside.medium_outside_absorption = medium.medium_inside_absorption;
    world.sections[1] = slab_face(2, 1, false, outside);
    expect(reference(viewer, world), wanted, .00001, "Explicit exterior medium must clear on the geometrically correct side");
    world.sections[1] = slab_face(2, 1, true, medium);
    world.environment.encoded.reset();
    world.environment.strength = 0;
    world.lights.front().properties.intensity = 10;
    assets::SurfaceMaterial diffuse;
    diffuse.base_color = {1, 1, 1};
    diffuse.specular_factor = 0;
    world.sections.push_back(slab_face(3, 2, false, diffuse));
    for (unsigned c = 0; c < 3; ++c)
        wanted[c] = 10 / pi * std::exp(-4 * std::array{.2, .4, .7}[c]);
    expect(reference(viewer, world), wanted, .0001,
           "Surface next-event shadows must traverse null boundaries and apply both camera and light Beer paths");
    renderer::FrameOptions frame;
    frame.path_transport = true;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    frame.reference_samples = frame.reference_bounces = 1;
    frame.transmission = false;
    frame.technique = renderer::Technique::Off;
    viewer.draw(world.camera, frame);
    expect(mean(viewer.capture_linear()), wanted, .0001, "Disabling transmission and shadows must preserve both Beer segments");
    frame.participating_media = false;
    viewer.draw(world.camera, frame);
    expect(mean(viewer.capture_linear()), {10 / pi, 10 / pi, 10 / pi}, .0001,
           "Vacuum must ignore null boundaries on the camera and direct connection");
    frame.output = renderer::Output::PathReference;
    viewer.draw(world.camera, frame);
    expect(mean(viewer.capture_linear(frame.output)), wanted, .0001, "Reference must restore the two absorbing segments");

    // Visibility clipping removes surfaces, not the underlying medium field.
    world = base_world();
    world.camera.projection_kind = scene::CameraProjection::Perspective;
    world.camera.vertical_fov_degrees = .01F;
    world.camera.near_distance_m = 2;
    world.camera.far_distance_m = 3;
    world.environment.encoded = white_environment();
    assets::SurfaceMaterial red;
    red.unlit = true;
    red.base_color = {1, 0, 0};
    world.sections = {slab_face(1, -3, false, medium), slab_face(2, 0, true, medium), slab_face(3, 1, false, red)};
    for (unsigned c = 0; c < 3; ++c)
        wanted[c] = white[c] * std::exp(-3 * std::array{.2, .4, .7}[c]);
    expect(reference(viewer, world), wanted, .00002,
           "Null transitions before near and after far must preserve finite primary clipping and physical fog extent");
}

void scattering(renderer::Renderer& viewer) {
    auto world = base_world();
    world.environment.strength = 0;
    world.lights.front().properties.intensity = 1;
    assets::SurfaceMaterial medium;
    medium.null_interface = medium.medium_interface = true;
    medium.medium_inside_absorption = {.2F, .2F, .2F};
    medium.medium_inside_scattering = {.3F, .3F, .3F};
    for (float g : {0.F, .6F}) {
        medium.medium_inside_anisotropy = g;
        world.sections = {slab_face(1, -1, false, medium), slab_face(2, 1, true, medium)};
        double const phase = (1 - g) / ((1 + g) * (1 + g) * 4 * pi);
        double const integral = .3 * (1 - std::exp(-2.0)) * phase;
        // Integral_0^2 sigma_s * HG(-1) * exp(-2*sigma_t*t) dt.
        expect(reference(viewer, world, 1024, 1), {integral, integral, integral}, .0007,
               "Single-scatter radiance must match the analytic homogeneous slab integral and authored HG phase");
    }
}

void light_connections(renderer::Renderer& viewer) {
    assets::SurfaceMaterial diffuse;
    diffuse.base_color = {1, 1, 1};
    diffuse.specular_factor = 0;
    Rgb const lit{10 / pi, 10 / pi, 10 / pi};
    for (bool const complex : {false, true}) {
        auto world = base_world();
        world.environment.strength = 0;
        world.camera.projection_kind = scene::CameraProjection::Perspective;
        world.camera.vertical_fov_degrees = .01F;
        world.camera.near_distance_m = 3.75F;
        world.camera.far_distance_m = 6.F;
        world.lights.front().properties.intensity = 10;
        world.sections = {slab_face(1, 0, false, diffuse)};
        if (complex) {
            // An off-axis interface selects the full medium-aware implementation
            // without changing the independent vacuum lighting oracle.
            assets::SurfaceMaterial medium;
            medium.null_interface = medium.medium_interface = true;
            auto boundary = slab_face(2, 0, false, medium);
            test::set_translation(boundary, {20, 0, 0});
            world.sections.push_back(std::move(boundary));
        }
        auto const first_occluder = world.sections.size();
        for (unsigned i = 0; i < 40; ++i)
            world.sections.push_back(slab_face(100 + i, -3.5F + .075F * static_cast<float>(i), false, diffuse));
        // These faces precede the camera near plane, but lie along the surface's
        // connection to the sun. They exceed the medium crossing budget.
        world.lights.front().properties.shadows = false;
        expect(reference(viewer, world), lit, .00002,
               "Disabling light shadows must skip ordinary surfaces without exhausting medium boundary crossings");
        world.lights.front().properties.shadows = true;
        for (auto& face : std::span(world.sections).subspan(first_occluder))
            face.casts_shadows = false;
        expect(reference(viewer, world), lit, .00002,
               "Non-shadow-casting ordinary surfaces must not exhaust the medium boundary crossing budget");
        auto& blocker = world.sections[first_occluder];
        blocker.casts_shadows = true;
        expect(reference(viewer, world), {}, .000001, "An ordinary shadow caster must still block the direct connection");
        blocker.material.opacity = 0;
        blocker.material.alpha_cutoff = .5F;
        expect(reference(viewer, world), lit, .00002, "Both binary and medium-aware light queries must retain alpha-mask coverage");
        blocker.material.alpha_cutoff = 0;
        blocker.material.alpha_blend = true;
        expect(reference(viewer, world), lit, .00002, "Both binary and medium-aware light queries must retain zero-alpha blend coverage");
        blocker.material.opacity = 1;
        expect(reference(viewer, world), {}, .000001, "Unit-alpha blended geometry must still shadow a light connection");
    }
}

void camera_medium(renderer::Renderer& viewer) {
    auto world = base_world();
    world.environment.encoded = white_environment();
    auto const white = reference(viewer, world);
    world.camera.medium_absorption = {.2F, 0, .4F};
    expect(reference(viewer, world), {0, white[1], 0}, .000001,
           "An infinite absorbing medium must preserve exactly the zero-extinction environment channel");
    world.camera.medium_absorption = {.2F, .4F, .6F};
    assets::SurfaceMaterial unlit;
    unlit.unlit = true;
    unlit.base_color = {1, 1, 1};
    world.sections = {slab_face(1, 0, false, unlit)};
    double const travel = 4 - world.camera.near_distance_m;
    expect(reference(viewer, world), {std::exp(-.2 * travel), std::exp(-.4 * travel), std::exp(-.6 * travel)}, .00001,
           "Authored camera medium must attenuate the first segment even when its visible endpoint is unlit");
    renderer::FrameOptions frame;
    frame.output = renderer::Output::PathReference;
    auto inspect = [&](renderer::TransportTerm term) {
        renderer::FrameOptions single;
        single.output = renderer::Output::PathReference;
        single.reference_samples = single.reference_bounces = 1;
        single.path_pixel = std::array{extent / 2, extent / 2};
        viewer.reset_surface_history();
        viewer.draw(world.camera, single);
        auto const completed = viewer.latest_completed_frame();
        ASSERT_NO_FATAL_FAILURE(test::check_path_sample(*completed, viewer.capture_linear(single.output), term));
        for (float value : completed->path_inspection->term(term))
            EXPECT_GT(value, 0.F);
    };
    inspect(renderer::TransportTerm::Unlit);
    frame.reference_samples = 32;
    frame.reference_samples_per_frame = 1;
    frame.reference_bounces = 4;
    viewer.draw(world.camera, frame);
    viewer.draw(world.camera, frame);
    require(viewer.path_samples() >= 2, "Camera reset fixture needs accumulated samples.");
    auto const changed = [&] {
        viewer.draw(world.camera, frame);
        require(viewer.path_samples() == 1, "A camera medium edit must invalidate path history without scene republication.");
        viewer.draw(world.camera, frame);
        require(viewer.path_samples() == 2, "Stable camera medium settings must resume accumulation.");
    };
    world.camera.medium_absorption.x += .01F;
    changed();
    world.camera.medium_scattering.y = .1F;
    changed();
    world.camera.medium_anisotropy = .4F;
    changed();

    world = base_world();
    world.environment.strength = 0;
    world.camera.medium_absorption = {.1F, .1F, .1F};
    world.camera.medium_scattering = {.2F, .2F, .2F};
    scene::EvaluatedLight light;
    light.entity = 1;
    light.kind = scene::LightKind::Point;
    light.position = {1, 0, -4};
    light.properties.color = {1, 1, 1};
    light.properties.intensity = 10;
    light.properties.range = 0;
    light.properties.shadows = true;
    world.lights.push_back(light);
    auto const lit_gas = reference(viewer, world, 32, 1);
    inspect(renderer::TransportTerm::Media);
    require(lit_gas[0] > 0 && lit_gas[1] > 0 && lit_gas[2] > 0,
            "An unbounded camera medium must scatter a finite local light with no ray geometry published.");
}
} // namespace

TEST(RendererPbrtTransportGpu, MeasuredAbsorption) {
    graphics::Device   device(tajs::test::validation());
    renderer::Renderer viewer(device, tajs::test::shader_assets());
    viewer.resize(extent, extent);
    auto world = base_world();
    world.environment.encoded = white_environment();
    auto const                          white = reference(viewer, world);
    assets::AbsorptionSpectrum::Samples samples;
    // Narrow alternating transmission bands with a closed-form integral
    // per wavelength. Averaging coefficients before Beer gives a darker slab.
    for (unsigned i = 0; i < samples.size(); ++i) {
        samples[i] = (i / 10) % 2 ? .05F : 1.4F;
    }
    auto const              curve = std::make_shared<assets::AbsorptionSpectrum const>(samples);
    auto const              rgb = curve->rgb();
    assets::SurfaceMaterial medium;
    medium.null_interface = medium.medium_interface = true;
    medium.medium_inside_absorption = rgb;
    medium.medium_inside_spectrum = curve;
    world.sections = {slab_face(1, -1, false, medium), slab_face(2, 1, true, medium)};
    auto const control = reference(viewer, world);
    expect(control, {white[0] * std::exp(-2 * rgb.x), white[1] * std::exp(-2 * rgb.y), white[2] * std::exp(-2 * rgb.z)}, .00002,
           "Opting out preserves the original RGB absorption approximation");
    renderer::FrameOptions frame;
    frame.output = renderer::Output::PathReference;
    frame.reference_bounces = 1;
    frame.reference_samples = 1;
    frame.spectral_absorption = true;
    viewer.draw(world.camera, frame);
    auto const filtered = mean(viewer.capture_linear(frame.output));
    auto const exact = curve->transmittance(2);
    expect(filtered, {white[0] * exact.x, white[1] * exact.y, white[2] * exact.z}, .00002,
           "The optical path must apply Beer at each wavelength before D65 integration");
    EXPECT_GT(filtered[1], control[1] + .1 * white[1]);
    world.sections[0].material.medium_inside_absorption = {};
    static_cast<void>(test::publish(viewer, world, true));
    viewer.draw(world.camera, frame);
    expect(mean(viewer.capture_linear(frame.output)), white, .00002, "An edited RGB coefficient must supersede the imported curve");
}

TEST(RendererPbrtTransportGpu, BoundedDensityField) {
    graphics::Device   device(tajs::test::validation());
    renderer::Renderer viewer(device, tajs::test::shader_assets());
    viewer.resize(extent, extent);
    auto world = base_world();
    world.environment.encoded = white_environment();
    auto const              white = reference(viewer, world);
    assets::SurfaceMaterial medium;
    medium.null_interface = medium.medium_interface = true;
    medium.medium_inside_absorption = {.2F, .4F, .7F};
    // Both instances map world [-1,+1] in Z onto the unit grid, using
    // different local transforms. Four half-metre cells, optical length 3.
    auto const grid = std::make_shared<assets::DensityGrid const>(assets::DensityGrid::Extent{1, 1, 4}, std::vector<float>{0, 2, 1, 3});
    auto const field = [&](float offset) {
        return std::make_shared<assets::DensityField const>(
            assets::DensityField{grid, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, .5F, 0, .5F, .5F, offset, 1}});
    };
    auto const set_faces = [&] {
        medium.medium_inside_density = field(0);
        auto entry = slab_face(1, -1, false, medium);
        medium.medium_inside_density = field(1);
        world.sections = {entry, slab_face(2, 1, true, medium)};
    };
    set_faces();
    Rgb expected;
    for (unsigned c = 0; c < 3; ++c) {
        expected[c] = white[c] * std::exp(-3 * std::array{.2, .4, .7}[c]);
    }
    expect(reference(viewer, world), expected, .00002, "Grid absorption must integrate all cells along the camera segment");
    // Only the density frame changes. A stale upload or stale history would
    // keep the previous result. The grid now lies entirely beyond the slab.
    world.sections[0].material.medium_inside_density = field(-2);
    expect(reference(viewer, world), white, .00002, "Space outside a bounded density field must remain vacuum");
    set_faces();
    world.environment.encoded.reset();
    world.environment.strength = 0;
    world.lights.front().properties.intensity = 10;
    assets::SurfaceMaterial diffuse;
    diffuse.base_color = {1, 1, 1};
    diffuse.specular_factor = 0;
    world.sections.push_back(slab_face(3, 2, false, diffuse));
    for (unsigned c = 0; c < 3; ++c) {
        expected[c] = 10 / pi * std::exp(-6 * std::array{.2, .4, .7}[c]);
    }
    expect(reference(viewer, world), expected, .0001, "The return connection must integrate the same grid in the opposite direction");
    world.lights.front().properties.intensity = 1;
    medium.medium_inside_absorption = {.2F, .2F, .2F};
    medium.medium_inside_scattering = {.3F, .3F, .3F};
    medium.medium_inside_anisotropy = .4F;
    set_faces();
    double const phase = .6 / (1.4 * 1.4 * 4 * pi);
    double const integral = .3 * (1 - std::exp(-3.0)) * phase;
    expect(reference(viewer, world, 512, 1), {integral, integral, integral}, .0005,
           "Grid free-flight inversion must match single scattering in optical coordinates, including HG phase");
}

TEST(RendererPbrtTransportGpu, L0ScatteringMath) {
    graphics::Device device(tajs::test::validation());
    interface_math(device, tajs::test::shader_assets());
}

TEST(RendererPbrtTransportGpu, Contracts) {
    graphics::Device   device(tajs::test::validation());
    renderer::Renderer viewer(device, tajs::test::shader_assets());
    viewer.resize(extent, extent);
    first_receiver(viewer);
    fiber_lighting(viewer);
    boundaries(viewer);
    scattering(viewer);
    light_connections(viewer);
    camera_medium(viewer);
    std::cout << "PBRT fiber transport, optical and medium boundaries, light connections, alpha shadows and camera history passed.\n";
}
