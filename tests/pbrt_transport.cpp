#include "render_fixture.h"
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

void require(bool condition, char const* message) {
    if (!condition)
        throw std::runtime_error(message);
}
void expect(Rgb actual, Rgb expected, double tolerance, char const* message) {
    for (unsigned c = 0; c < 3; ++c)
        if (!std::isfinite(actual[c]) || std::abs(actual[c] - expected[c]) > tolerance)
            throw std::runtime_error(std::format("{} channel {}: got {}, expected {}.", message, c, actual[c], expected[c]));
}
Rgb mean(platform::LinearImage const& image) {
    Rgb value{};
    for (std::size_t i = 0; i < image.pixels.size(); i += 4)
        for (unsigned c = 0; c < 3; ++c) {
            require(std::isfinite(image.pixels[i + c]) && image.pixels[i + c] >= 0, "Medium transport must remain finite and nonnegative.");
            value[c] += image.pixels[i + c];
        }
    for (auto& c : value)
        c /= image.width * image.height;
    return value;
}

void interface_math(graphics::Device& device, std::filesystem::path const& assets) {
    graphics::DescriptorHeap heap(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                                  L"PBRT transport math");
    auto                     output =
        graphics::create_texture_2d(device.native(), 16, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, L"PBRT transport oracle");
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
    auto const                        code = graphics::load_shader(assets / "PbrtTransportMath.dxil");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_description{.pRootSignature = root.Get(), .CS = {code.data(), code.size()}};
    ComPtr<ID3D12PipelineState>       pipeline;
    graphics::check(device.native().CreateComputePipelineState(&pipeline_description, IID_PPV_ARGS(&pipeline)),
                    "Create PBRT transport test pipeline");
    auto& list = device.begin();
    auto* native_heap = heap.native();
    list.SetDescriptorHeaps(1, &native_heap);
    list.SetComputeRootSignature(root.Get());
    list.SetComputeRootDescriptorTable(0, heap.gpu(0));
    list.SetPipelineState(pipeline.Get());
    list.Dispatch(1, 1, 1);
    device.submit(true);
    auto const                           bytes = device.read_texture_2d(*output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    std::array<std::array<float, 4>, 16> values;
    require(bytes.size() == sizeof(values), "PBRT math shader readback layout differs.");
    std::memcpy(values.data(), bytes.data(), sizeof(values));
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
    world.sun.illuminance = 0;
    world.sun.color = {1, 1, 1};
    world.sun.direction_to_light = {0, 0, -1};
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
    world.sun.illuminance = 10;
    assets::SurfaceMaterial diffuse;
    diffuse.base_color = {1, 1, 1};
    diffuse.specular_factor = 0;
    world.sections.push_back(slab_face(3, 2, false, diffuse));
    for (unsigned c = 0; c < 3; ++c)
        wanted[c] = 10 / pi * std::exp(-4 * std::array{.2, .4, .7}[c]);
    expect(reference(viewer, world), wanted, .0001,
           "Surface next-event shadows must traverse null boundaries and apply both camera and light Beer paths");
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
    world.sun.illuminance = 1;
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
        world.sun.illuminance = 10;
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
        world.sun.shadows = false;
        expect(reference(viewer, world), lit, .00002,
               "Disabling light shadows must skip ordinary surfaces without exhausting medium boundary crossings");
        world.sun.shadows = true;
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
    scene::EvaluatedLocalLight light;
    light.entity = 1;
    light.kind = scene::LightKind::Point;
    light.position = {1, 0, -4};
    light.properties.color = {1, 1, 1};
    light.properties.intensity = 10;
    light.properties.range = 0;
    light.properties.shadows = true;
    world.local_lights.push_back(light);
    auto const lit_gas = reference(viewer, world, 32, 1);
    require(lit_gas[0] > 0 && lit_gas[1] > 0 && lit_gas[2] > 0,
            "An unbounded camera medium must scatter a finite local light with no ray geometry published.");
}
} // namespace

int wmain(int count, wchar_t** arguments) try {
    if (count < 2)
        throw std::invalid_argument("Expected the staged shader directory.");
    bool hardware = false, validate = false, debug = false;
    for (int i = 2; i < count; ++i) {
        std::wstring_view const option(arguments[i]);
        if (option == L"--hardware")
            hardware = true;
        else if (option == L"--validate")
            validate = true;
        else if (option == L"--debug-layer")
            debug = true;
        else
            throw std::invalid_argument("Unknown PBRT transport test option.");
    }
    graphics::Device device(!hardware, validate ? graphics::ValidationMode::Gpu
                                       : debug  ? graphics::ValidationMode::Api
                                                : graphics::ValidationMode::Default);
    interface_math(device, arguments[1]);
    renderer::Renderer viewer(device, arguments[1]);
    viewer.resize(extent, extent);
    boundaries(viewer);
    scattering(viewer);
    light_connections(viewer);
    camera_medium(viewer);
    std::cout << "PBRT optical/media transport, clipped boundaries, opaque light connections, alpha shadows and camera history passed.\n";
    return 0;
} catch (std::exception const& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
