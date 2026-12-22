#include "tests/support/graphics.h"
#include "engine/graphics/diagnostics/options.h"
#include "tests/support/render_fixture.h"

#include <array>
#include <chrono>
#include <thread>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
constexpr unsigned    width = 65;
constexpr unsigned    height = 49;
constexpr std::size_t center = (height / 2U) * width + width / 2U;

using tajs::test::require;

std::shared_ptr<assets::MeshAsset const> quad() {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices = {
        {.position = {-2, -2, 0}, .normal = {0, 0, -1}, .uv = {0, 1}, .tangent = {1, 0, 0, 1}},
        {.position = {2, -2, 0}, .normal = {0, 0, -1}, .uv = {1, 1}, .tangent = {1, 0, 0, 1}},
        {.position = {2, 2, 0}, .normal = {0, 0, -1}, .uv = {1, 0}, .tangent = {1, 0, 0, 1}},
        {.position = {-2, 2, 0}, .normal = {0, 0, -1}, .uv = {0, 0}, .tangent = {1, 0, 0, 1}},
    };
    mesh->indices = {0, 2, 1, 0, 3, 2};
    mesh->min = {-2, -2, 0};
    mesh->max = {2, 2, 0};
    return mesh;
}

scene::EvaluatedStaticMeshSection layer(scene::EntityId const id, std::shared_ptr<assets::MeshAsset const> mesh, float const z,
                                        DirectX::XMFLOAT3 const color, float const opacity, bool const blend) {
    auto section = test::section(id);
    section.mesh = std::move(mesh);
    section.material.base_color = color;
    section.material.unlit = true;
    section.material.opacity = opacity;
    section.material.alpha_blend = blend;
    section.casts_shadows = false;
    test::set_translation(section, {0, 0, z});
    return section;
}

void require_color(renderer::Renderer& renderer, std::array<float, 3> const expected, char const* message) {
    auto const image = renderer.capture_linear();
    for (unsigned channel = 0; channel < 3; ++channel) {
        auto const value = image.pixels[center * 4U + channel];
        if (!std::isfinite(value) || std::abs(value - expected[channel]) > 0.0002F) {
            std::cerr << "Channel " << channel << ": expected " << expected[channel] << ", actual " << value << '\n';
            throw std::runtime_error(message);
        }
    }
}

void verify_ordered_layers(renderer::Renderer& renderer) {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.lights.front().properties.intensity = 0;
    auto const mesh = quad();
    // Deliberately publish nearest first. Draw order follows camera depth, not document order.
    world.sections = {layer(3, mesh, -2, {0, 1, 0}, 0.25F, true), layer(1, mesh, 0, {1, 0, 0}, 1, false),
                      layer(2, quad(), -1, {0, 0, 1}, 0.5F, true)};
    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    auto const draw = [&] {
        static_cast<void>(test::publish(renderer, world, false));
        renderer.draw(world.camera, frame);
    };
    draw();
    EXPECT_EQ(renderer.mesh_lods().paging.visibility.header_bytes, 24U);
    require_color(renderer, {0.375F, 0.25F, 0.375F}, "Two ordered alpha layers must compose over the opaque receiver in linear light.");
    require(renderer.frame_plan().executes(renderer::Stage::ViewLayers), "A blended scene must execute its view-layer pass.");
    require(renderer.capture_surface_ids().pixels[center] == 3, "Picking must select the nearest covered transparent layer.");

    auto offscreen = layer(50, mesh, -1, {1, 1, 1}, .5F, true);
    test::set_translation(offscreen, {100, 0, -1});
    offscreen.bounds = test::bounds(offscreen);
    world.sections.push_back(offscreen);
    auto draws = [&] {
        return renderer.latest_completed_frame()->workload.submissions[static_cast<unsigned>(renderer::Stage::ViewLayers)].direct;
    };
    frame.gpu_frustum_culling = false;
    draw();
    EXPECT_EQ(draws(), 3U);
    EXPECT_EQ(renderer.mesh_lods().paging.visibility.header_bytes, 0U);
    auto const original = renderer.capture_linear();
    auto const ids = renderer.capture_surface_ids();
    frame.gpu_frustum_culling = true;
    draw();
    EXPECT_EQ(draws(), 2U);
    EXPECT_EQ(renderer.capture_linear().pixels, original.pixels);
    EXPECT_EQ(renderer.capture_surface_ids().pixels, ids.pixels);
    world.sections.pop_back();

    std::ranges::reverse(world.sections);
    draw();
    require_color(renderer, {0.375F, 0.25F, 0.375F}, "Reordering authored rows must not reverse depth-ordered transparency.");
    auto& near_layer = world.sections.back();
    near_layer.material.opacity = 0;
    draw();
    require_color(renderer, {0.5F, 0, 0.5F}, "Zero coverage must contribute no radiance.");
    require(renderer.capture_surface_ids().pixels[center] == 2, "Zero-opacity fragments must not capture picking IDs.");

    world.sections.front().material.alpha_blend = false;
    draw();
    EXPECT_EQ(renderer.mesh_lods().paging.visibility.header_bytes, 48U);
    require_color(renderer, {0, 0, 1}, "Disabling blend mode must move the row back to opaque camera batches without a mesh edit.");
    world.sections.front().material.alpha_blend = true;
    near_layer.material.opacity = 0.25F;
    world.sections.push_back(layer(4, mesh, -3, {0.2F, 0.4F, 0.6F}, 1, false));
    draw();
    require_color(renderer, {0.2F, 0.4F, 0.6F}, "Opaque foreground depth must occlude every view-only layer behind it.");
    require(renderer.capture_surface_ids().pixels[center] == 4, "An occluded layer must not overwrite foreground picking IDs.");

    world.sections.pop_back();
    frame.temporal_antialiasing = true;
    draw();
    for (unsigned index = 0; index < 8; ++index) {
        renderer.draw(world.camera, frame);
    }
    require_color(renderer, {0.375F, 0.25F, 0.375F}, "Reactive layer coverage must remain stable through temporal reconstruction.");
    // Transform-only publication deliberately retains temporal history. Prior reactive taps
    // must be rejected when the opaque surface is exposed by the moving layers.
    test::set_translation(world.sections.front(), {20, 0, -1});
    test::set_translation(world.sections.back(), {20, 0, -2});
    draw();
    require_color(renderer, {1, 0, 0}, "Moving a transparent layer away must not leave temporal color on the exposed surface.");
}

void verify_screen_transmission(renderer::Renderer& renderer) {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.lights.front().properties.intensity = 0;
    auto const mesh = quad();
    auto       glass = layer(2, mesh, -1, {1, 1, 1}, 1, false);
    glass.material.unlit = false;
    glass.material.transmission = 1;
    glass.material.index_of_refraction = 1;
    glass.material.roughness = 0;
    glass.material.thickness_m = 0.2F;
    world.sections = {layer(1, mesh, 0, {0.2F, 0.6F, 0.9F}, 1, false), glass};
    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    static_cast<void>(test::publish(renderer, world, false));
    renderer.draw(world.camera, frame);
    require_color(renderer, {0.2F, 0.6F, 0.9F},
                  "A matched-index lossless slab must transmit opaque scene radiance without double-counting the environment.");
    require(renderer.capture_surface_ids().pixels[center] == 2, "A refractive surface remains selectable independently of its background.");

    world.sections = {glass};
    world.environment.strength = 1;
    world.lights.front().properties.intensity = 0;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.visible_background = false;
    static_cast<void>(test::publish(renderer, world, false));
    renderer.draw(world.camera, frame);
    require_color(renderer, {.185F, .205F, .24F}, "A hidden sky can still illuminate a transmitted direction.");
    EXPECT_EQ(renderer.capture_surface_ids().pixels[center], 2U);
    renderer.draw(world.camera, renderer::geometry_fixture_options(renderer::Output::Normals));
    EXPECT_FALSE(renderer.frame_plan().executes(renderer::Stage::ViewLayers));
    auto const normals = renderer.capture_linear(renderer::Output::Normals);
    for (unsigned channel = 0; channel < 3; ++channel)
        EXPECT_EQ(normals.pixels[center * 4U + channel], 0.F);
    frame.visible_background = true;
    frame.environment_lighting = false;
    renderer.draw(world.camera, frame);
    require_color(renderer, {0, 0, 0}, "Visible sky cannot supply disabled environment illumination through glass.");
}

void verify_closed_transmission(renderer::Renderer& renderer) {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.lights.front().properties.intensity = 0;
    auto const      backdrop = quad();
    auto            closed = std::make_shared<assets::MeshAsset>(*assets::primitive_mesh(assets::PrimitiveKind::Box));
    constexpr float thickness = 0.71F;
    for (auto& vertex : closed->vertices) {
        vertex.position.z *= thickness;
    }
    closed->min.z *= thickness;
    closed->max.z *= thickness;
    auto glass = layer(2, closed, -1, {1, 1, 1}, 1, false);
    glass.material.unlit = false;
    glass.material.transmission = 1;
    glass.material.index_of_refraction = 1.52F;
    glass.material.roughness = 0;
    glass.material.thickness_m = thickness;
    world.sections = {layer(1, backdrop, 0, {0, 0, 0}, 1, false), glass};
    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    auto const draw = [&] {
        static_cast<void>(test::publish(renderer, world, false));
        renderer.draw(world.camera, frame);
    };
    constexpr std::array background{0.2F, 0.6F, 0.9F};
    auto const           response = [&](std::array<float, 3> transmission, char const* message) {
        // The change in an unlit background isolates transmitted radiance from
        // the glass's unchanged interface reflection and procedural environment.
        world.sections.front().material.base_color = {0, 0, 0};
        draw();
        auto const reflection = renderer.capture_linear();
        world.sections.front().material.base_color = {background[0], background[1], background[2]};
        draw();
        std::array<float, 3> expected{};
        for (unsigned channel = 0; channel < 3; ++channel) {
            expected[channel] = reflection.pixels[center * 4U + channel] + background[channel] * transmission[channel];
        }
        require_color(renderer, expected, message);
    };
    // Normal-incidence Fresnel transmission through the raster slab's entrance
    // interface. Equal IOR would hide the old zero-NdotV back-face overwrite.
    float const      eta = (glass.material.index_of_refraction - 1) / (glass.material.index_of_refraction + 1);
    float const      transmission = 1 - eta * eta;
    std::array const clear{transmission, transmission, transmission};
    response(clear, "A closed IOR-1.52 slab must retain its nearest surface and transmit the opaque background.");
    world.sections[1].material.specular_color = {32, 0, 1};
    response({0, 1, transmission}, "Saturated red reflection must leave green and blue transmission available.");
    world.sections[1].material.specular_color = {1, 1, 1};
    require(renderer.capture_surface_ids().pixels[center] == 2, "A refractive closed section must retain its picking identity.");

    auto       reversed = std::make_shared<assets::MeshAsset>(*closed);
    auto const triangle_count = reversed->indices.size() / 3U;
    for (std::size_t triangle = 0; triangle < triangle_count / 2U; ++triangle) {
        for (std::size_t corner = 0; corner < 3U; ++corner) {
            std::swap(reversed->indices[triangle * 3U + corner], reversed->indices[(triangle_count - triangle - 1U) * 3U + corner]);
        }
    }
    world.sections[1].mesh = reversed;
    response(clear, "Reversing a closed slab's triangle order must not replace its entrance surface with its exit surface.");
    world.sections[1].mesh = closed;

    world.sections[1].material.attenuation_color = {0.08F, 0.75F, 0.53F};
    world.sections[1].material.attenuation_distance_m = 0.62F;
    std::array const absorption{
        transmission * std::pow(0.08F, thickness / 0.62F),
        transmission * std::pow(0.75F, thickness / 0.62F),
        transmission * std::pow(0.53F, thickness / 0.62F),
    };
    response(absorption, "A closed colored slab must retain its finite thickness and channel-dependent absorption.");

    // Two equal Beer segments, with the entrance reflection paid only once.
    auto doubled = absorption;
    for (auto& channel : doubled)
        channel *= channel / transmission;
    test::set_scale(world.sections[1], {2, 2, 2});
    response(doubled, "Doubling the placement scale must double the optical distance through the slab.");
    test::set_scale(world.sections[1], {1, 1, 1});

    world.sections[1].material.alpha_blend = true;
    world.sections[1].material.opacity = 0.5F;
    world.sections[1].material.attenuation_distance_m = 0;
    float const      partial_transmission = 0.5F + 0.5F * transmission;
    std::array const partial_clear{partial_transmission, partial_transmission, partial_transmission};
    response(partial_clear, "A half-covered refractive slab must blend its nearest surface once over the background.");
    world.sections[1].mesh = reversed;
    response(partial_clear, "Partial refractive coverage must be independent of near/far triangle submission order.");
    world.sections[1].mesh = closed;
    world.sections[1].material.attenuation_distance_m = 0.62F;
    std::array const partial_absorption{
        0.5F + 0.5F * absorption[0],
        0.5F + 0.5F * absorption[1],
        0.5F + 0.5F * absorption[2],
    };
    response(partial_absorption, "Partial coverage must preserve the transmitted slab's colored absorption and uncovered background.");

    auto rear_glass = glass;
    rear_glass.id = 3;
    test::set_translation(rear_glass, {0, 0, -0.1F});
    world.sections.push_back(rear_glass);
    response({0.5F * (transmission + absorption[0]), 0.5F * (transmission + absorption[1]), 0.5F * (transmission + absorption[2])},
             "Partial refraction must use its own nearest depth while retaining full-coverage refraction behind it.");
    world.sections.pop_back();

    world.sections[1].material.opacity = 0;
    response({1, 1, 1}, "Zero-coverage refractive fragments must not enter the section-depth prepass.");
    require(renderer.capture_surface_ids().pixels[center] == 1, "Zero-coverage refraction must preserve background picking.");
    world.sections[1].material.opacity = 0.5F;
    world.sections[1].material.alpha_cutoff = 0.75F;
    response({1, 1, 1}, "The refractive depth prepass must honor the same alpha cutoff as shading.");
    require(renderer.capture_surface_ids().pixels[center] == 1, "Cutoff-rejected refraction must preserve background picking.");

    // An ordinary alpha-blended closed object intentionally accumulates both
    // faces. Nearest-surface selection applies only when refraction is enabled.
    world.sections[1].material.alpha_cutoff = 0;
    world.sections[1].material.transmission = 0;
    world.sections[1].material.unlit = true;
    world.sections[1].material.base_color = {1, 0, 0};
    world.sections.front().material.base_color = {0, 0, 0};
    draw();
    require_color(renderer, {0.75F, 0, 0}, "Both faces of a non-refractive half-covered section must still accumulate.");
    response({0.25F, 0.25F, 0.25F}, "Ordinary closed alpha geometry must not be collapsed to a nearest refractive surface.");

    // Unlit bypasses physical transmission even when an earlier lit material
    // left its transmission, IOR, thickness, and attenuation values in place.
    world.sections[1].material.transmission = 1;
    world.sections.front().material.base_color = {0, 0, 0};
    draw();
    require_color(renderer, {0.75F, 0, 0}, "Unlit alpha must accumulate both faces despite stale physical transmission settings.");
    response({0.25F, 0.25F, 0.25F}, "Unlit alpha must retain ordinary coverage with stale transmission and IOR.");
    world.sections[1].material.alpha_blend = false;
    draw();
    require_color(renderer, {1, 0, 0}, "Opaque unlit shading must ignore stale physical transmission and fractional opacity.");
    require(!renderer.frame_plan().executes(renderer::Stage::ViewLayers), "Opaque unlit materials must remain in opaque camera batches.");
    require(renderer.capture_surface_ids().pixels[center] == 2, "Opaque unlit geometry must retain its camera-surface picking identity.");

    // A constant full metal has no dielectric transmission. Its reflection can
    // vary, but the uncovered background must still pass through both alpha faces.
    world.sections[1].material.unlit = false;
    world.sections[1].material.metallic = 1;
    world.sections[1].material.alpha_blend = true;
    response({0.25F, 0.25F, 0.25F}, "A constant full-metal alpha section must accumulate both faces despite stale transmission.");
    world.sections[1].material.alpha_blend = false;
    draw();
    require(!renderer.frame_plan().executes(renderer::Stage::ViewLayers), "A constant opaque full metal must remain in opaque batches.");

    world.sections[1] = glass;
    world.sections[1].material.thickness_m = 0;
    response(clear, "A thin-sheet material on closed geometry must not be blackened by a later far face.");

    // A sheet samples the original pixel. At 60 degrees both coat crossings
    // see cosine 1/2, even though a solid slab would bend the interior ray.
    auto const thin = world.sections[1];
    auto       tilted = std::make_shared<assets::MeshAsset>(*backdrop);
    for (auto& vertex : tilted->vertices) {
        vertex.normal = {std::sqrt(.75F), 0, -.5F};
        vertex.tangent = {.5F, 0, std::sqrt(.75F), 1};
    }
    world.sections[1].mesh = tilted;
    world.sections[1].material.coat = 1;
    float const coated = transmission * (31.F / 32.F) * .93F * .93F;
    response({coated, coated, coated}, "A thin sheet uses the straight-through direction for both coat crossings.");
    world.sections[1].material.thickness_m = thickness;
    world.sections[1].material.interface_ior = .75F;
    response({0, 0, 0}, "A slab above the critical angle must not fetch the background along a zero direction.");
    world.sections[1] = thin;
    world.sections[1].material.index_of_refraction = 0;
    world.sections[1].material.specular_factor = .5F;
    response({0, 0, 0}, "The unit-F0 compatibility value cannot supply an optical ratio.");
    world.sections[1] = thin;

    // Both translucent layers are in front of the refractive section. The depth
    // copy is active, but fractional-alpha draws must still accumulate normally.
    world.sections.push_back(layer(3, backdrop, -2, {0, 0, 1}, 0.5F, true));
    world.sections.push_back(layer(4, backdrop, -3, {0, 1, 0}, 0.25F, true));
    response({transmission * 0.375F, transmission * 0.375F, transmission * 0.375F},
             "Fractional-alpha layers must retain both contributions in front of a nearest-surface refractive section.");
    require(renderer.capture_surface_ids().pixels[center] == 4, "The nearest blended layer must retain picking over refraction.");
    world.sections.resize(2);

    auto back_sheet = std::make_shared<assets::MeshAsset>(*backdrop);
    for (auto& vertex : back_sheet->vertices) {
        vertex.normal.z = 1;
    }
    for (std::size_t triangle = 0; triangle < back_sheet->indices.size(); triangle += 3U) {
        std::swap(back_sheet->indices[triangle + 1U], back_sheet->indices[triangle + 2U]);
    }
    world.sections[1].mesh = back_sheet;
    world.sections[1].authored_outward_normals = false;
    world.sections[1].material.double_sided = true;
    response(clear, "Nearest-surface refraction must preserve a two-sided sheet seen from its back face.");
    world.sections[1].material.alpha_blend = true;
    world.sections[1].material.opacity = 0.5F;
    response(partial_clear, "The partial-refraction prepass must preserve a two-sided sheet seen from its back face.");
}

void verify_fogged_transmission(renderer::Renderer& renderer) {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.lights.front().properties.intensity = 0;
    world.environment.strength = 0;
    constexpr float density = 0.12F;
    world.environment.atmosphere.fog_density_per_m = density;
    auto const           mesh = quad();
    constexpr std::array background{0.25F, 0.5F, 0.75F};
    constexpr std::array emission{0.4F, 0.3F, 0.2F};
    auto                 glass = layer(2, mesh, -1, {1, 1, 1}, 1, false);
    glass.material.unlit = false;
    glass.material.transmission = 1;
    glass.material.index_of_refraction = 1.5F;
    glass.material.roughness = 0;
    glass.material.emission = {emission[0], emission[1], emission[2]};
    world.sections = {layer(1, mesh, 0, {background[0], background[1], background[2]}, 1, false), glass};
    static_cast<void>(test::publish(renderer, world, false));
    renderer.draw(world.camera, {});

    std::array<float, 3> expected{};
    for (unsigned channel = 0; channel < expected.size(); ++channel) {
        expected[channel] = std::exp(-density * 5) * emission[channel] + 0.96F * std::exp(-density * 6) * background[channel];
    }
    require_color(renderer, expected, "Fog must attenuate refractive surface emission and the sampled backdrop exactly once each.");

    renderer::FrameOptions frame;
    frame.participating_media = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    renderer.draw(world.camera, frame);
    for (unsigned channel = 0; channel < expected.size(); ++channel)
        expected[channel] = emission[channel] + 0.96F * background[channel];
    require_color(renderer, expected, "Transmission keeps its Fresnel weight with fog and indirect reflection disabled.");
    frame.transmission = false;
    renderer.draw(world.camera, frame);
    require_color(renderer, emission, "Closing the transmission channel must leave only surface emission.");
    require(renderer.capture_surface_ids().pixels[center] == 2, "Transmission cannot change surface ownership.");
    frame.surface_emission = false;
    renderer.draw(world.camera, frame);
    require_color(renderer, {0, 0, 0}, "A covered layer cannot leak the opaque scene when transmission and emission are disabled.");
}
} // namespace

TEST(RendererViewLayersGpu, LayerQueriesRequireInstrumentation) {
    struct RestoreOptions {
        graphics::GraphicsDiagnosticsOptions saved = graphics::graphics_diagnostics_options();
        ~RestoreOptions() { graphics::configure_graphics_diagnostics(saved); }
    } restore;
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto const mesh = quad();
    world.sections = {layer(1, mesh, 0, {1, 0, 0}, 1, false), layer(2, mesh, -1, {0, 0, 1}, .5F, true)};
    test::publish(viewer, world, false);
    for (bool enabled : {false, true, false}) {
        auto options = restore.saved;
        options.submission_counters = enabled;
        graphics::configure_graphics_diagnostics(options);
        viewer.draw(world.camera, renderer::FrameOptions{});
        auto const frame = viewer.latest_completed_frame();
        ASSERT_TRUE(frame);
        auto const& intervals = frame->geometry_intervals;
        auto const  it = std::ranges::find(intervals, renderer::Stage::ViewLayers, &renderer::GeometryInterval::stage);
        ASSERT_EQ(it != intervals.end(), enabled);
        if (enabled) {
            EXPECT_EQ(it->primitives, 2U);
            EXPECT_GT(it->pixel_invocations, 0U);
        }
        require_color(viewer, {.5F, 0, .5F}, "Counter collection changed layer composition.");
    }
    device.wait_idle();
}

TEST(RendererViewLayersGpu, OrderedRangesPreservePartialTailAndPicking) {
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto const visible = quad();
    auto       mesh = std::make_shared<assets::MeshAsset>(*visible);
    for (auto vertex : visible->vertices) {
        vertex.position.x += 100.F;
        mesh->vertices.push_back(vertex);
    }
    mesh->max.x += 100.F;
    // Two visible quads straddle a long offscreen run. The second quad is
    // the entire final partial range and must composite over the first.
    for (unsigned i = 1; i < 4096; ++i)
        for (auto index : visible->indices)
            mesh->indices.push_back(index + 4);
    mesh->indices.insert(mesh->indices.end(), visible->indices.begin(), visible->indices.end());
    auto& row = world.sections.emplace_back(layer(77, mesh, 0, {1, 0, 0}, .5F, true));
    test::set_translation(row, {-.25F, 0, 0});
    row.bounds = test::bounds(row);
    test::publish(viewer, world, false);
    renderer::FrameOptions frame;
    frame.gpu_frustum_culling = false;
    viewer.draw(world.camera, frame);
    auto const reference = viewer.capture_linear();
    auto const ids = viewer.capture_surface_ids();
    ASSERT_EQ(ids.pixels[center], 77U);
    frame.gpu_frustum_culling = true;
    auto draws = [&] {
        return viewer.latest_completed_frame()->workload.submissions[static_cast<unsigned>(renderer::Stage::ViewLayers)].direct;
    };
    viewer.draw(world.camera, frame);
    EXPECT_EQ(draws(), 1U);
    EXPECT_TRUE(viewer.capture_linear().pixels == reference.pixels);
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (draws() == 1U && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
        viewer.draw(world.camera, frame);
    }
    EXPECT_EQ(draws(), 2U);
    EXPECT_TRUE(viewer.capture_linear().pixels == reference.pixels);
    EXPECT_TRUE(viewer.capture_surface_ids().pixels == ids.pixels);
    device.wait_idle();
}

TEST(RendererViewLayersGpu, Contracts) {
    auto               validation = tajs::test::validation();
    graphics::Device   device(validation);
    renderer::Renderer renderer(device, tajs::test::shader_assets());
    renderer.resize(width, height);
    verify_ordered_layers(renderer);
    verify_screen_transmission(renderer);
    verify_closed_transmission(renderer);
    verify_fogged_transmission(renderer);
    device.wait_idle();
}
