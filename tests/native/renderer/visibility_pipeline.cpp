#include "engine/renderer/geometry/particle_instances.h"
#include "engine/renderer/frame/frame_layout.h"
#include "tests/support/primary_cases.h"
#include "engine/renderer/visibility/frustum_culling.h"
#include "tests/support/frame_measurement.h"
#include "tests/support/graphics.h"
#include "tests/support/gpu_gate.h"
#include "tests/support/render_fixture.h"
#include "tests/support/lighting_route.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/visibility/visibility_geometry.h"
#include "engine/assets/terrain.h"
#include "engine/scene/geometry_fixture.h"
#include "engine/assets/mesh_detail.h"
#include "engine/assets/procedural_sky.h"
#include "engine/platform/png.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstring>
#include <iostream>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tajs;
constexpr unsigned        width = 129U;
constexpr unsigned        height = 97U;
constexpr scene::EntityId foreground_id = 0x1234'5678'9ABC'DEF0ULL;
constexpr scene::EntityId hidden_id = 0xFEDC'BA98'9ABC'DEF0ULL;
std::filesystem::path     diagnostic_directory;

using tajs::test::require;

std::shared_ptr<assets::ImageAsset const> texture(bool normal, bool cutout) {
    constexpr unsigned side = 16U;
    auto               image = std::make_shared<assets::ImageAsset>();
    image->encoded.resize(18U + side * side * 4U);
    image->encoded[2] = 2U;
    image->encoded[12] = side;
    image->encoded[14] = side;
    image->encoded[16] = 32U;
    image->encoded[17] = 0x28U;
    for (unsigned y = 0U; y < side; ++y) {
        for (unsigned x = 0U; x < side; ++x) {
            bool const alternate = ((x / 2U + y / 2U) & 1U) != 0U;
            auto*      pixel = image->encoded.data() + 18U + (y * side + x) * 4U;
            pixel[0] = normal ? 230U : (alternate ? 220U : 40U);
            pixel[1] = normal ? (alternate ? 165U : 90U) : (alternate ? 55U : 190U);
            pixel[2] = normal ? (alternate ? 75U : 185U) : (alternate ? 110U : 230U);
            pixel[3] = cutout && alternate ? 0U : 255U;
        }
    }
    return image;
}

std::shared_ptr<assets::MeshAsset const> sloped_sheet() {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices = {
        {.position = {-2.8F, -2.0F, 0.0F},
         .normal = {0.316F, 0, -0.949F},
         .uv = {2000, 1000},
         .tangent = {0, 0, 0, 0},
         .uv1 = {1, 0},
         .color = {1, 0.4F, 0.8F, 1}},
        {.position = {2.8F, -2.0F, 1.8F},
         .normal = {0.316F, 0, -0.949F},
         .uv = {2024, 1000},
         .tangent = {0, 0, 0, 0},
         .uv1 = {0, 0},
         .color = {0.4F, 1, 0.5F, 1}},
        {.position = {2.8F, 2.0F, 1.8F},
         .normal = {0.316F, 0, -0.949F},
         .uv = {2024, 1018},
         .tangent = {0, 0, 0, 0},
         .uv1 = {0, 1},
         .color = {0.8F, 0.5F, 1, 1}},
        {.position = {-2.8F, 2.0F, 0.0F},
         .normal = {0.316F, 0, -0.949F},
         .uv = {2000, 1018},
         .tangent = {0, 0, 0, 0},
         .uv1 = {1, 1},
         .color = {0.5F, 0.8F, 0.4F, 1}},
    };
    mesh->indices = {0, 2, 1, 0, 3, 2};
    mesh->min = {-2.8F, -2.0F, 0};
    mesh->max = {2.8F, 2.0F, 1.8F};
    mesh->texcoord_mask = 3U;
    return mesh;
}

void verify_packed_geometry() {
    auto                               mesh = sloped_sheet();
    std::array const                   sources{mesh, mesh};
    renderer::PackedVisibilityGeometry atlas(sources);
    auto const                         packed = atlas.bytes();
    require(packed.size() == 24U + mesh->vertices.size() * sizeof(assets::MeshVertex) + mesh->indices.size() * 4U,
            "Shared visibility geometry must retain one native vertex/index stream per source mesh.");
    std::array<std::uint32_t, 6U> header{};
    std::memcpy(header.data(), packed.data() + atlas.offset(*mesh), sizeof(header));
    require(header[2] == 2U && header[3] == sizeof(assets::MeshVertex),
            "Visibility geometry metadata must preserve primitive count/stride.");
    require(header[4] == header[0] && header[5] == sizeof(assets::MeshVertex),
            "Static visibility history must alias current positions with their native vertex stride.");
    require(std::memcmp(packed.data() + header[0], mesh->vertices.data(), mesh->vertices.size() * sizeof(assets::MeshVertex)) == 0 &&
                std::memcmp(packed.data() + header[1], mesh->indices.data(), mesh->indices.size() * 4U) == 0,
            "Packed geometry must preserve primitive order, UV seams, vertex colors, and tangent frames exactly.");
    auto                               second = sloped_sheet();
    std::array const                   repeated{mesh, second, mesh};
    renderer::PackedVisibilityGeometry pair(repeated);
    auto const                         bytes = pair.bytes();
    ASSERT_EQ(bytes.size(), pair.size());
    ASSERT_EQ(pair.headers().size(), 2U * sizeof(header));
    ASSERT_EQ(pair.offset(*second), sizeof(header));
    std::memcpy(header.data(), pair.headers().data() + pair.offset(*second), sizeof(header));
    ASSERT_EQ(header[0], pair.headers().size() + packed.size() - sizeof(header));
    ASSERT_EQ(header[1] + second->indices.size() * 4U, bytes.size());
}

void compare_ids(renderer::Renderer& direct, renderer::Renderer& tested) {
    require(direct.capture_surface_ids().pixels == tested.capture_surface_ids().pixels,
            "Visibility/depth culling must preserve every durable covered entity ID, including alpha holes and shared low words.");
}

void compare_preview(renderer::Renderer& direct, renderer::Renderer& tested, unsigned tolerance, std::string_view label) {
    std::cout << "Visibility comparison: " << label << '\n' << std::flush;
    auto const a = direct.capture();
    auto const b = tested.capture();
    require(a.size() == b.size(), "Visibility comparison must use equal viewport extents.");
    unsigned maximum = 0U;
    double   error = 0.0;
    for (std::size_t i = 0U; i < a.size(); ++i) {
        auto const difference = static_cast<unsigned>(std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])));
        maximum = std::max(maximum, difference);
        error += difference;
    }
    if (maximum > tolerance) {
        auto const ids = tested.capture_surface_ids();
        auto const direct_normals = direct.capture_linear(renderer::Output::Normals);
        auto const resolved_normals = tested.capture_linear(renderer::Output::Normals);
        unsigned   mismatched_pixels = 0;
        for (std::size_t pixel = 0; pixel < ids.pixels.size(); ++pixel) {
            unsigned pixel_error = 0;
            for (unsigned channel = 0; channel < 4; ++channel)
                pixel_error = std::max(pixel_error, static_cast<unsigned>(std::abs(static_cast<int>(a[pixel * 4 + channel]) -
                                                                                   static_cast<int>(b[pixel * 4 + channel]))));
            if (pixel_error <= tolerance)
                continue;
            ++mismatched_pixels;
            if (mismatched_pixels <= 12 || pixel_error == maximum) {
                std::cerr << "  pixel (" << pixel % ids.width << ", " << pixel / ids.width << "), entity " << ids.pixels[pixel]
                          << ", error " << pixel_error << "; direct/resolved RGBA:";
                for (unsigned channel = 0; channel < 4; ++channel)
                    std::cerr << ' ' << static_cast<unsigned>(a[pixel * 4 + channel]) << '/'
                              << static_cast<unsigned>(b[pixel * 4 + channel]);
                std::cerr << "; normal/roughness:";
                for (unsigned channel = 0; channel < 4; ++channel)
                    std::cerr << ' ' << direct_normals.pixels[pixel * 4 + channel] << '/' << resolved_normals.pixels[pixel * 4 + channel];
                std::cerr << '\n';
            }
        }
        std::cerr << "Visibility image error in " << label << ": maximum " << maximum << ", mean " << error / static_cast<double>(a.size())
                  << ", mismatched pixels " << mismatched_pixels << '\n';
        if (!diagnostic_directory.empty()) {
            auto const directory = diagnostic_directory / std::string(label);
            std::filesystem::create_directories(directory);
            platform::write_png(directory / "direct.png", ids.width, ids.height, a);
            platform::write_png(directory / "resolved.png", ids.width, ids.height, b);
            platform::write_pfm(directory / "direct-normals.pfm", direct_normals);
            platform::write_pfm(directory / "resolved-normals.pfm", resolved_normals);
            if (tested.frame_plan().executes(renderer::Stage::Lighting)) {
                platform::write_pfm(directory / "direct-radiance.pfm", direct.capture_linear());
                platform::write_pfm(directory / "resolved-radiance.pfm", tested.capture_linear());
            }
            std::cerr << "Visibility failure captures: " << directory.string() << '\n';
        }
    }
    require(maximum <= tolerance,
            "Same-triangle material gradients must match the unculled visibility control within output quantization.");
}

void compare_motion(renderer::Renderer& direct, renderer::Renderer& tested) {
    auto const a = direct.capture_linear(renderer::Output::MotionVectors);
    auto const b = tested.capture_linear(renderer::Output::MotionVectors);
    require(a.pixels.size() == b.pixels.size(), "Motion comparison must use equal viewport extents.");
    for (std::size_t i = 0U; i < a.pixels.size(); ++i) {
        require(std::isfinite(b.pixels[i]) && std::abs(a.pixels[i] - b.pixels[i]) < 0.00015F,
                "Visibility motion must reconstruct the same previous camera/object point as the unculled control.");
    }
}

void compare_lighting(renderer::Renderer& direct, renderer::Renderer& tested, std::string_view label) {
    compare_ids(direct, tested);
    auto const& control_draws = direct.lighting_draws();
    auto const& resolved_draws = tested.lighting_draws();
    require(!direct.frame_plan().executes(renderer::Stage::Culling) && tested.frame_plan().executes(renderer::Stage::Culling),
            "Compare unculled and GPU-culled visibility on every lighting draw.");
    require(control_draws.geometry.triangles == 0U && control_draws.fullscreen_resolves == 1U && resolved_draws.geometry.triangles == 0U &&
                resolved_draws.fullscreen_resolves == 1U,
            "Both visibility lighting paths must resolve once without replaying triangles.");
    require(tested.frame_plan().output_producer.effective == renderer::FrameProvider::SurfaceLighting &&
                tajs::test::visibility_buffer.matches(tested.frame_plan()) && !tested.frame_plan().shared_surfaces,
            "Visibility lighting must report its actual provider without allocating wide primary material guides.");
    auto const control = direct.capture_linear();
    auto const resolved = tested.capture_linear();
    require(control.pixels.size() == resolved.pixels.size(), "Lighting resolve must preserve the radiance extent.");
    float maximum = 0.0F;
    for (std::size_t index = 0U; index < control.pixels.size(); ++index) {
        require(std::isfinite(resolved.pixels[index]), "Visibility lighting must publish finite HDR values in every channel.");
        maximum = std::max(maximum, std::abs(control.pixels[index] - resolved.pixels[index]));
    }
    std::cout << "Visibility lighting: unculled triangle commands " << control_draws.geometry.triangles << ", culled triangle commands "
              << resolved_draws.geometry.triangles << ", fullscreen resolves " << resolved_draws.fullscreen_resolves
              << ", maximum HDR difference " << maximum << '\n';
    compare_preview(direct, tested, 3U, label);
}

void verify_modes(graphics::Device& device, std::filesystem::path const& assets) {
    auto               resources = std::make_shared<renderer::RenderResources>(device);
    renderer::Renderer direct(device, assets, resources);
    renderer::Renderer tested(device, assets, resources);
    direct.resize(width, height);
    tested.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto front = test::section(foreground_id);
    test::set_scale(front, {4, 4, 0.25F});
    auto hidden = test::section(hidden_id);
    test::set_scale(hidden, {0.6F, 0.6F, 0.6F});
    test::set_translation(hidden, {0, 0, 2});
    auto visible = test::section(0xFFFF'0000'1234'5678ULL);
    test::set_translation(visible, {2.4F, 0.3F, -0.1F});
    world.sections = {hidden, front, visible};
    auto publish = [&] {
        static_cast<void>(test::publish(direct, world, false));
        static_cast<void>(test::publish(tested, world, false));
    };
    publish();
    renderer::FrameOptions reference;
    reference.capture_guides = true;
    reference.output = renderer::Output::SurfaceId;
    reference.gpu_frustum_culling = false;
    reference.ambient_occlusion = false;
    for (bool const frustum : {false, true}) {
        auto options = reference;
        options.gpu_frustum_culling = frustum;
        options.gpu_occlusion_culling = true;
        options.capture_occlusion_counts = true;
        options.wave_culling = false;
        direct.draw(world.camera, reference);
        tested.draw(world.camera, options);
        EXPECT_FALSE(tested.frame_plan().effective.wave_culling);
        compare_ids(direct, tested);
        auto const counts = tested.capture_culling_counts();
        require(std::accumulate(counts.begin(), counts.end(), 0U) < world.sections.size(),
                "The Hi-Z fixture must actually remove a fully occluded instance from indexed indirect draws.");
        require(tested.frame_plan().executes(renderer::Stage::DepthPrepass) &&
                    tested.frame_plan().executes(renderer::Stage::DepthPyramid) &&
                    tested.frame_plan().executes(renderer::Stage::OcclusionCulling),
                "Current-depth culling must report its real coverage, pyramid, and compaction work.");
        options.wave_culling = true;
        tested.draw(world.camera, options);
        EXPECT_EQ(tested.frame_plan().effective.wave_culling, device.capabilities().wave_operations);
        EXPECT_EQ(tested.capture_culling_counts(), counts);
        compare_ids(direct, tested);
    }

    auto sheet = test::section(foreground_id);
    sheet.mesh = sloped_sheet();
    sheet.authored_outward_normals = false;
    sheet.material.base_color_texture.image = texture(false, true);
    sheet.material.alpha_cutoff = 0.5F;
    sheet.material.normal_texture.image = texture(true, false);
    sheet.material.normal_texture.texcoord = 1U;
    sheet.material.normal_texture.transform = {.offset = {0.2F, -0.3F}, .scale = {13, 11}, .rotation = 0.31F};
    sheet.material.metallic_roughness_texture.image = texture(false, false);
    sheet.material.coat = 0.4F;
    sheet.material.coat_roughness = 0.3F;
    sheet.material.coat_normal_texture = sheet.material.normal_texture;
    sheet.material.anisotropy = 0.35F;
    sheet.material.anisotropy_rotation = 0.29F;
    sheet.material.sheen_color = {0.2F, 0.1F, 0.15F};
    sheet.material.sheen_roughness = 0.6F;
    sheet.material.iridescence = 0.4F;
    world.sections = {hidden, sheet};
    publish();
    auto options = reference;
    options.gpu_frustum_culling = true;
    options.gpu_occlusion_culling = true;
    // Read back current-depth survivors independently of visibility ID reconstruction.
    options.capture_occlusion_counts = true;
    direct.draw(world.camera, reference);
    tested.draw(world.camera, options);
    compare_ids(direct, tested);
    auto const visible_counts = tested.capture_culling_counts();
    EXPECT_EQ(std::accumulate(visible_counts.begin(), visible_counts.end(), 0U), 2U);
    auto const cutout_ids = direct.capture_surface_ids().pixels;
    EXPECT_NE(std::ranges::find(cutout_ids, hidden_id), cutout_ids.end());
    for (auto output : {renderer::Output::SurfaceId, renderer::Output::Normals, renderer::Output::Depth}) {
        reference.output = output;
        options.output = output;
        direct.draw(world.camera, reference);
        tested.draw(world.camera, options);
        compare_ids(direct, tested);
        compare_preview(direct, tested, output == renderer::Output::Normals ? 3U : 0U,
                        "perspective-surface-" + std::to_string(static_cast<unsigned>(output)));
    }

    // The identity pass remains the coverage authority while the lighting
    // resolve samples the same full material without replaying indexed triangles.
    scene::EvaluatedLight local;
    local.entity = 17U;
    // Exercise the receiver near a shadow texel boundary. Both submissions
    // must use the same reconstructed triangle for shadow lookup.
    local.position = {1.0F, 1.30F, -2.0F};
    local.properties.intensity = 35.0F;
    local.properties.range = 15.0F;
    local.properties.shadows = true;
    world.lights.push_back(local);
    reference.output = options.output = renderer::Output::Lighting;
    // Separate smooth material/light evaluation from the discontinuous nearest
    // shadow texel decision. Keep both controls on the same authored geometry.
    world.lights.back().properties.shadows = false;
    static_cast<void>(test::publish(direct, world, true));
    static_cast<void>(test::publish(tested, world, true));
    direct.draw(world.camera, reference);
    tested.draw(world.camera, options);
    compare_lighting(direct, tested, "perspective-lighting-unshadowed");
    world.lights.back().properties.shadows = true;
    static_cast<void>(test::publish(direct, world, true));
    static_cast<void>(test::publish(tested, world, true));
    bool lighting_matches = true;
    for (auto technique : {renderer::Technique::Filtered, renderer::Technique::RayTraced, renderer::Technique::Hard,
                           renderer::Technique::ContactHardening}) {
        reference.technique = options.technique = technique;
        reference.ambient_occlusion = options.ambient_occlusion = technique != renderer::Technique::Hard;
        reference.ray_ambient_occlusion = options.ray_ambient_occlusion = technique == renderer::Technique::RayTraced;
        direct.draw(world.camera, reference);
        tested.draw(world.camera, options);
        try {
            compare_lighting(direct, tested, "perspective-lighting-" + std::to_string(static_cast<unsigned>(technique)));
        } catch (std::exception const& error) {
            lighting_matches = false;
            std::cerr << "Lighting control failed: " << error.what() << '\n';
        }
    }
    require(lighting_matches, "Every independent shadow-provider visibility lighting control must pass.");
    reference.technique = options.technique = renderer::Technique::Hard;
    reference.ambient_occlusion = options.ambient_occlusion = false;
    reference.ray_ambient_occlusion = options.ray_ambient_occlusion = false;
    world.lights.pop_back();
    publish();

    // Independent views carry the same previous publication. Motion must survive
    // an object change and a camera change without using adjacent surface records.
    test::set_translation(world.sections[1], {0.17F, -0.08F, 0.1F});
    world.camera.position.x += 0.09F;
    publish();
    reference.output = options.output = renderer::Output::MotionVectors;
    direct.draw(world.camera, reference);
    tested.draw(world.camera, options);
    compare_ids(direct, tested);
    compare_motion(direct, tested);

    // Orthographic projection and a viewport with different odd edges exercise
    // homogeneous reconstruction and conservative padded depth reductions.
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 8.0F;
    world.camera.orthographic_height_m = 6.0F;
    direct.resize(131U, 93U);
    tested.resize(131U, 93U);
    reference.output = options.output = renderer::Output::Normals;
    direct.draw(world.camera, reference);
    tested.draw(world.camera, options);
    compare_ids(direct, tested);
    compare_preview(direct, tested, 3U, "orthographic-normals");
    reference.output = options.output = renderer::Output::Lighting;
    direct.draw(world.camera, reference);
    tested.draw(world.camera, options);
    compare_lighting(direct, tested, "orthographic-lighting");
    world.sections[1].transform._11 = -1.0F;
    publish();
    direct.draw(world.camera, reference);
    tested.draw(world.camera, options);
    compare_lighting(direct, tested, "orthographic-mirrored-lighting");
    world.camera.position = {0.0F, 0.0F, 6.0F};
    world.camera.yaw = std::numbers::pi_v<float>;
    direct.draw(world.camera, reference);
    tested.draw(world.camera, options);
    compare_lighting(direct, tested, "orthographic-backface-lighting");

    // A new near-plane crossing triangle is eligible for visibility decoding but
    // must conservatively bypass projected-corner occlusion rejection.
    world.camera.projection_kind = scene::CameraProjection::Perspective;
    world.camera.position = {0, 0, -0.04F};
    world.camera.yaw = 0.0F;
    world.sections = {sheet};
    publish();
    reference.output = options.output = renderer::Output::SurfaceId;
    direct.draw(world.camera, reference);
    tested.draw(world.camera, options);
    compare_ids(direct, tested);
    reference.output = options.output = renderer::Output::Lighting;
    direct.draw(world.camera, reference);
    tested.draw(world.camera, options);
    compare_lighting(direct, tested, "near-plane-lighting");

    // Generated terrain is the ordinary indexed mesh contract, including UV
    // tangent frames, durable picking, ray visibility and both path primaries.
    assets::TerrainSource terrain{.columns = 17U, .rows = 17U, .width_m = 8.0F, .depth_m = 8.0F, .heights = {}};
    static_cast<void>(assets::sculpt_terrain(terrain, {.radius_m = 3.0F, .strength_m = .5F}));
    auto land = test::section(foreground_id);
    land.mesh = assets::build_terrain_mesh(terrain);
    land.authored_outward_normals = false;
    land.material.unlit = true;
    land.material.base_color = {.27F, .36F, .18F};
    world.sections = {land};
    world.camera.position = {0, 5, -9};
    world.camera.pitch = -.45F;
    world.environment.texture = {1U, 1U};
    world.environment.sky = assets::ProceduralSkyParameters{};
    scene::update_sky_clock(world, {});
    static_cast<void>(test::publish(direct, world, true));
    static_cast<void>(test::publish(tested, world, true));
    reference.output = options.output = renderer::Output::Normals;
    direct.draw(world.camera, reference);
    tested.draw(world.camera, options);
    compare_ids(direct, tested);
    compare_preview(direct, tested, 3U, "terrain-normals");
    auto const require_terrain_color = [&](bool surface_ids = true) {
        auto const radiance = tested.capture_linear();
        auto const pixel = static_cast<std::size_t>(radiance.height / 2U) * radiance.width + radiance.width / 2U;
        if (surface_ids) {
            require(tested.capture_surface_ids().pixels[pixel] == foreground_id,
                    "Generated terrain must remain pickable through every requested camera surface provider.");
        }
        constexpr std::array expected{.27F, .36F, .18F};
        for (unsigned channel = 0U; channel < 3U; ++channel) {
            require(std::isfinite(radiance.pixels[pixel * 4U + channel]) &&
                        std::abs(radiance.pixels[pixel * 4U + channel] - expected[channel]) < .0002F,
                    "Generated terrain must preserve its assigned material in raster and ray path transport.");
        }
    };
    options.output = renderer::Output::Lighting;
    tested.draw(world.camera, options);
    require_terrain_color();
    options.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    tested.draw(world.camera, options);
    require_terrain_color();
    tajs::test::visibility_buffer.apply(options);
    options.path_transport = true;
    options.reference_samples = 1U;
    options.reference_bounces = 1U;
    tested.draw(world.camera, options);
    require_terrain_color();
    options.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    tested.draw(world.camera, options);
    require_terrain_color(false);

    // More than four 64-thread chunks, with rejects interleaved across both
    // halves of every chunk. Coplanar overlaps make changed publication order
    // observable; this also covers wave sizes independent of group indices.
    world.camera = {.position = {0, 0, -6}};
    world.sections.clear();
    auto const repeated = test::section(1);
    for (unsigned index = 0; index < 257; ++index) {
        auto candidate = repeated;
        candidate.id = 1000U + index;
        test::set_translation(candidate, {index % 3U == 0U ? 100.F : 0.F, 0, 0});
        world.sections.push_back(candidate);
    }
    publish();
    reference = {};
    reference.output = renderer::Output::SurfaceId;
    reference.gpu_frustum_culling = false;
    reference.ambient_occlusion = false;
    options = reference;
    options.gpu_frustum_culling = true;
    direct.draw(world.camera, reference);
    for (bool const wave : {false, true}) {
        options.wave_culling = wave;
        tested.draw(world.camera, options);
        EXPECT_EQ(tested.frame_plan().effective.wave_culling, wave && device.capabilities().wave_operations);
        compare_ids(direct, tested);
        auto const compacted = tested.capture_culling_counts();
        require(compacted.size() == 1 && compacted.front() == 171U,
                "Stable compaction must preserve all 171 surviving instances in one indirect batch.");
    }

    options = reference;
    options.gpu_occlusion_culling = true;
    world.sections.clear();
    publish();
    direct.draw(world.camera, reference);
    tested.draw(world.camera, options);
    compare_ids(direct, tested);
    require(std::ranges::all_of(tested.capture_surface_ids().pixels, [](auto id) { return id == 0U; }),
            "Removing all geometry must clear visibility products without retaining stale identities.");
}
} // namespace

TEST(RendererVisibilityPipelineGpu, StreamingAtlasReplacesOnlyChangedPayload) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         publisher(device, test::shader_assets(), resources);
    auto             world = test::world();
    auto             a = sloped_sheet(), b = sloped_sheet();
    auto             edited = std::make_shared<assets::MeshAsset>(*b);
    edited->vertices[0].uv.x += .25F;
    std::shared_ptr<assets::MeshAsset const> c = edited;
    for (auto const& mesh : {a, b, c}) {
        auto& row = world.sections.emplace_back(test::section(1 + world.sections.size()));
        row.mesh = mesh;
    }
    test::publish(publisher, world, false);
    std::array first{a, b}, next{c, a};
    auto       initial = resources->visibility_geometry(device.begin(), first, {}, true);
    auto const address = initial->buffer->GetGPUVirtualAddress();
    auto const offset = initial->atlas->payload_offset(*a);
    auto const original = initial->atlas->bytes();
    auto       before = graphics::create_buffer(device.native(), original.size(), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto&      first_list = device.recording_list();
    auto&      source = *initial->buffer.Get();
    graphics::Device::transition(first_list, source, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    first_list.CopyBufferRegion(before.Get(), 0, &source, 0, original.size());
    graphics::Device::transition(first_list, source, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    // Keep the first reader pending through eviction and reuse of its address.
    struct Gate {
        Microsoft::WRL::ComPtr<ID3D12Fence> fence;
        ~Gate() {
            if (fence)
                fence->Signal(1);
        }
    } gate;
    graphics::check(device.native().CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate.fence)), "Create atlas reader gate");
    device.enqueue_wait(*gate.fence.Get(), 1);
    device.submit(false);
    auto const reader = device.last_submission();
    auto*      second = device.try_begin_frame();
    ASSERT_NE(second, nullptr);
    auto patched = resources->visibility_geometry(*second, next, std::move(initial), true);
    device.submit(false);
    EXPECT_FALSE(device.submission_complete(reader));
    graphics::check(gate.fence->Signal(1), "Release atlas reader");
    gate.fence.Reset();
    ASSERT_EQ(patched->buffer->GetGPUVirtualAddress(), address);
    EXPECT_EQ(patched->atlas->payload_offset(*a), offset);
    EXPECT_EQ(patched->copied_meshes, 1U);
    EXPECT_EQ(patched->copied_payload_bytes, assets::mesh_geometry_bytes(*c));
    auto const expected = patched->atlas->bytes();
    auto  readback = graphics::create_buffer(device.native(), expected.size(), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto& list = device.begin();
    auto& buffer = *patched->buffer.Get();
    graphics::Device::transition(list, buffer, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list.CopyBufferRegion(readback.Get(), 0, &buffer, 0, expected.size());
    graphics::Device::transition(list, buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    device.submit(true);
    void* data = nullptr;
    graphics::check(readback->Map(0, nullptr, &data), "Read back streamed visibility geometry");
    EXPECT_EQ(std::memcmp(data, expected.data(), expected.size()), 0);
    constexpr D3D12_RANGE no_write{};
    readback->Unmap(0, &no_write);
    graphics::check(before->Map(0, nullptr, &data), "Read back pending atlas generation");
    EXPECT_EQ(std::memcmp(data, original.data(), original.size()), 0);
    before->Unmap(0, &no_write);

    auto shared = resources->visibility_geometry(device.begin(), first, patched, true);
    device.submit(true);
    EXPECT_NE(shared->buffer.Get(), patched->buffer.Get());
    EXPECT_EQ(shared->copied_meshes, 2U);
    patched.reset();
    auto canceled = resources->visibility_geometry(device.begin(), next, std::move(shared), true);
    device.cancel_recording();
    ASSERT_FALSE(canceled->valid->load());
    auto recovered = resources->visibility_geometry(device.begin(), next, std::move(canceled), true);
    device.submit(true);
    EXPECT_TRUE(recovered->valid->load());
    EXPECT_EQ(recovered->copied_meshes, 2U);
}

TEST(RendererVisibilityPipelineGpu, PreviousDepthRecoversNewCoverage) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         direct(device, test::shader_assets(), resources);
    Renderer         predicted(device, test::shader_assets(), resources);
    direct.resize(width, height);
    predicted.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto hidden = test::section(hidden_id);
    test::set_scale(hidden, {.65F, .65F, .65F});
    test::set_translation(hidden, {0, 0, 2});
    auto door = test::section(foreground_id);
    test::set_scale(door, {4, 4, .1F});
    auto caster = test::section(7);
    test::set_translation(caster, {-3.3F, 0, -2.75F});
    test::set_scale(caster, {-.7F, 1.F, .35F});
    world.camera.vertical_fov_degrees = 32.F;
    scene::EvaluatedLight point;
    point.entity = 40;
    point.kind = scene::LightKind::Point;
    point.position = {-6, 0, -5};
    point.properties.intensity = 350;
    point.properties.shadows = true;
    world.lights = {point};
    world.sections = {hidden, door, caster};
    FrameOptions reference{.technique = Technique::Hard, .ambient_occlusion = false};
    reference.capture_guides = true;
    reference.gpu_frustum_culling = false;
    reference.gpu_shadow_culling = false;
    auto compare = [&](bool expect_prediction) {
        auto frame = reference;
        frame.gpu_frustum_culling = frame.gpu_occlusion_culling = frame.gpu_shadow_culling = true;
        frame.depth_prediction = DepthPrediction::Measure;
        test::publish(direct, world, false);
        test::publish(predicted, world, false);
        direct.draw(world.camera, reference);
        predicted.draw(world.camera, frame);
        auto const& plan = predicted.frame_plan();
        EXPECT_EQ(plan.effective.depth_prediction, expect_prediction ? DepthPrediction::Measure : DepthPrediction::Off);
        EXPECT_FALSE(direct.frame_plan().executes(Stage::ShadowCulling));
        EXPECT_EQ(plan.gpu_shadow_views, plan.dirty_shadow_views);
        EXPECT_EQ(predicted.capture_shadow_culling_counts().size(), plan.dirty_shadow_views);
        auto const truth = direct.capture_visibility();
        auto const actual = predicted.capture_visibility();
        EXPECT_EQ(actual.depth, truth.depth);
        EXPECT_EQ(actual.identities, truth.identities);
        compare_ids(direct, predicted);
        test::require_close_images(
            predicted.capture_linear(Output::MotionVectors), direct.capture_linear(Output::MotionVectors), 4,
            [](float, float) { return .00001F; }, "Predicted depth motion");
        test::require_close_images(
            predicted.capture_linear(), direct.capture_linear(), 3,
            [](float a, float b) { return .0001F * std::max({1.F, std::abs(a), std::abs(b)}); }, "Predicted depth lighting");
        if (plan.effective.depth_prediction == DepthPrediction::Measure) {
            auto const counts = predicted.capture_depth_prediction();
            EXPECT_EQ(counts.recovered + counts.repeated, counts.final_visible);
            EXPECT_LE(counts.final_visible, counts.candidates);
            std::cout << "Depth reuse candidates=" << counts.candidates << " rejected=" << counts.candidates - counts.predicted
                      << " recovered=" << counts.recovered << " repeated=" << counts.repeated << '\n';
            return counts;
        }
        return DepthPredictionCounts{};
    };
    compare(false);
    ASSERT_GE(predicted.frame_plan().gpu_shadow_views, 6U);
    EXPECT_EQ(std::ranges::count(predicted.capture_surface_ids().pixels, 7U), 0);
    auto const shadowed = predicted.capture_linear();
    world.sections[2].casts_shadows = false;
    auto const closed = compare(true);
    auto const clear = predicted.capture_linear();
    double     gain = 0;
    for (std::size_t i = 0; i < clear.pixels.size(); i += 4) {
        gain += clear.pixels[i] - shadowed.pixels[i];
    }
    EXPECT_GT(gain, .1);
    world.sections[2].casts_shadows = true;
    EXPECT_LT(closed.predicted, closed.candidates);
    test::set_translation(world.sections[1], {3.F, 0, 0});
    auto const open = compare(true);
    EXPECT_GT(open.recovered, 0U);
    EXPECT_GT(std::ranges::count(predicted.capture_surface_ids().pixels, hidden_id), 0);
    world.sections[1] = door;
    compare(true);
    auto masked = door;
    masked.mesh = sloped_sheet();
    DirectX::XMStoreFloat4x4(&masked.transform, DirectX::XMMatrixIdentity());
    masked.authored_outward_normals = false;
    masked.material.base_color_texture.image = texture(false, true);
    masked.material.alpha_cutoff = .5F;
    world.sections[1] = masked;
    auto const cutout = compare(true);
    EXPECT_GT(cutout.recovered, 0U);
    EXPECT_GT(std::ranges::count(predicted.capture_surface_ids().pixels, hidden_id), 0);
    world.camera.position.x = 2.8F;
    world.camera.yaw = -.47F;
    compare(true);
    direct.reset_surface_history();
    predicted.reset_surface_history();
    compare(false);
    direct.resize(width + 8, height + 6);
    predicted.resize(width + 8, height + 6);
    compare(false);
    world.camera.position.x = 0;
    world.camera.yaw = 0;
    world.sections[0].mesh = test::route::panel();
    test::set_scale(world.sections[0], {1, 1, 1});
    world.sections[0].material.double_sided = true;
    reference.static_mesh_lod_error_pixels = .00001F;
    reference.mesh_page_budget_kib = 1U;
    compare(true);
    EXPECT_EQ(predicted.mesh_lods().paging.resident, 0U);
    reference.mesh_page_budget_kib = 2048U;
    compare(true);
    EXPECT_GT(predicted.mesh_lods().paging.resident, 0U);
    EXPECT_EQ(predicted.mesh_lods().paging.resident, direct.mesh_lods().paging.resident);
    // Geometry crossing the eye cannot be projected conservatively.
    test::set_translation(world.sections[1], {0, 0, -6});
    compare(true);

    // Ordered layers use their own draw list after opaque recovery.
    auto glass = test::section(99);
    glass.material.alpha_blend = true;
    test::set_translation(glass, {0, 0, -2});
    world.sections.push_back(glass);
    compare(true);
    EXPECT_TRUE(predicted.frame_plan().executes(Stage::ViewLayers));

    // Reuse a producer slot after a resize while its consumer can still be
    // pending. The old pyramid, view heap and arguments must survive it.
    auto queued = reference;
    queued.gpu_frustum_culling = queued.gpu_occlusion_culling = true;
    queued.depth_prediction = DepthPrediction::Enabled;
    for (unsigned i = 0; i < 3; ++i) {
        predicted.draw(world.camera, queued);
        predicted.draw(world.camera, queued, FrameExecution::Queued);
        EXPECT_EQ(predicted.frame_plan().effective.depth_prediction, DepthPrediction::Enabled);
        predicted.draw(world.camera, queued, FrameExecution::Queued);
        EXPECT_EQ(predicted.frame_plan().effective.depth_prediction, DepthPrediction::Enabled);
        predicted.resize(width + 16 + i, height + 12 + i);
        predicted.draw(world.camera, queued);
        EXPECT_EQ(predicted.frame_plan().effective.depth_prediction, DepthPrediction::Off);
        direct.resize(width + 16 + i, height + 12 + i);
        direct.draw(world.camera, reference);
        EXPECT_EQ(predicted.capture_visibility().depth, direct.capture_visibility().depth);
        compare_ids(direct, predicted);
    }
}

TEST(RendererVisibilityPipelineGpu, CameraDisocclusionRecoversWinningRow) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         direct(device, test::shader_assets(), resources);
    Renderer         predicted(device, test::shader_assets(), resources);
    direct.resize(640, 360);
    predicted.resize(640, 360);
    auto world = test::world();
    auto hidden = test::section(hidden_id);
    test::set_scale(hidden, {.4F, .4F, .4F});
    test::set_translation(hidden, {0, 0, 4});
    auto wall = test::section(foreground_id);
    test::set_scale(wall, {2, 4, .1F});
    world.sections = {hidden, wall};
    auto reference = geometry_fixture_options(Output::SurfaceId);
    reference.gpu_frustum_culling = false;
    auto frame = reference;
    frame.gpu_frustum_culling = frame.gpu_occlusion_culling = true;
    frame.depth_prediction = DepthPrediction::Measure;
    test::publish(direct, world, false);
    test::publish(predicted, world, false);
    Renderer production(device, test::shader_assets(), resources);
    production.resize(640, 360);
    test::publish(production, world, false);
    // Only the camera moves. A cold start and an explicit cut must both
    // ignore stale predictions, even when the previous pyramid still exists.
    for (bool wave : {false, true}) {
        frame.wave_culling = wave;
        unsigned step = 0;
        for (float x : {0.F, 0.F, 6.F, 6.F, 3.F, 0.F, 0.F, -6.F, -6.F, 0.F}) {
            SCOPED_TRACE(testing::Message() << "wave=" << wave << " step=" << step);
            bool const cut = step == 0 || step == 9;
            if (cut) {
                predicted.reset_surface_history();
                production.reset_surface_history();
            }
            world.camera.position = {x, 0, -6};
            world.camera.yaw = -std::atan(x / 10.F);
            direct.draw(world.camera, reference);
            predicted.draw(world.camera, frame);
            auto enabled = frame;
            enabled.depth_prediction = DepthPrediction::Enabled;
            production.draw(world.camera, enabled);
            ASSERT_EQ(production.frame_plan().effective.depth_prediction, cut ? DepthPrediction::Off : DepthPrediction::Enabled);
            auto const truth = direct.capture_visibility();
            auto const result = production.capture_visibility();
            ASSERT_EQ(result.depth, truth.depth);
            ASSERT_EQ(result.identities, truth.identities);
            auto const actual = predicted.capture_visibility();
            ASSERT_EQ(actual.depth, truth.depth);
            ASSERT_EQ(actual.identities, truth.identities);
            EXPECT_EQ(predicted.frame_plan().effective.wave_culling, wave && device.capabilities().wave_operations);
            EXPECT_FALSE(direct.frame_plan().executes(Stage::Culling));
            auto const decisions = predicted.capture_culling_decisions();
            ASSERT_EQ(decisions.prediction_measured, !cut);
            ASSERT_EQ(decisions.rows.size(), 2U);
            auto const rear = std::ranges::find(decisions.rows, 0U, &CullingDecision::source_row);
            ASSERT_NE(rear, decisions.rows.end());
            auto const hits = std::ranges::count(direct.capture_surface_ids().pixels, hidden_id);
            if (x == 0.F)
                EXPECT_EQ(hits, 0);
            if (step == 2 || step == 7) {
                EXPECT_GT(hits, 0);
                EXPECT_FALSE(rear->predicted);
                EXPECT_TRUE(rear->submitted);
                EXPECT_EQ(decisions.counts().recovered, 1U);
            }
            if (step == 3 || step == 8)
                EXPECT_TRUE(rear->predicted && rear->submitted);
            ++step;
        }
    }
}

TEST(RendererVisibilityPipelineGpu, OrderedPrefixRetainsEqualDepthAndMaskedCoverage) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         direct(device, test::shader_assets(), resources);
    Renderer         ordered(device, test::shader_assets(), resources);
    auto             world = test::world();
    world.camera.position = {0, 0, -6};
    auto front = test::section(foreground_id);
    front.mesh = sloped_sheet();
    front.material.double_sided = true;
    front.material.base_color_texture.image = texture(false, true);
    front.material.alpha_cutoff = .5F;
    auto back = test::section(hidden_id);
    back.mesh = sloped_sheet();
    back.material.double_sided = true;
    world.sections = {front, back};
    for (auto* view : {&direct, &ordered}) {
        view->resize(width, height);
        test::publish(*view, world, false);
    }
    FrameOptions frame{.technique = Technique::Hard, .ambient_occlusion = false};
    frame.gpu_frustum_culling = true;
    auto split = frame;
    split.gpu_occlusion_culling = true;
    split.depth_prediction = DepthPrediction::OrderedPrefix;
    for (auto x : {0.F, .35F, -.15F}) {
        world.camera.position.x = x;
        direct.draw(world.camera, frame);
        ordered.draw(world.camera, split);
        ASSERT_EQ(ordered.frame_plan().effective.depth_prediction, DepthPrediction::OrderedPrefix);
        auto exact = direct.capture_visibility();
        auto actual = ordered.capture_visibility();
        EXPECT_EQ(actual.depth, exact.depth);
        EXPECT_EQ(actual.identities, exact.identities);
        compare_ids(direct, ordered);
        test::require_close_images(
            ordered.capture_linear(), direct.capture_linear(), 3,
            [](float a, float b) { return .0001F * std::max({1.F, std::abs(a), std::abs(b)}); }, "Ordered prefix lighting");
    }
}

TEST(RendererVisibilityPipelineGpu, PreviousDepthCompleteFrameCost) {
    using namespace renderer;
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency() || !graphics::graphics_diagnostics_options().gpu_timestamps) {
        GTEST_SKIP() << "Direct queue GPU timestamps unavailable.";
    }
    auto     resources = std::make_shared<RenderResources>(device);
    Renderer control(device, test::shader_assets(), resources);
    Renderer candidate(device, test::shader_assets(), resources);
    control.resize(384, 256);
    candidate.resize(384, 256);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 12.F;
    world.camera.orthographic_height_m = 8.F;
    auto wall = test::section(1);
    test::set_scale(wall, {14.F, 10.F, .2F});
    world.sections.push_back(wall);
    auto panel = test::section(2);
    panel.mesh = test::route::panel();
    // The visibility atlas stores representation-local triangle numbers.
    // Normalize only the explicitly reordered panels when checking source IDs.
    std::vector<unsigned> source;
    static_cast<void>(assets::build_mesh_clusters(panel.mesh, &source));
    ASSERT_EQ(source.size(), panel.mesh->indices.size() / 3);
    auto const source_ids = [&](std::vector<std::uint8_t> bytes) {
        for (std::size_t offset = 0; offset < bytes.size(); offset += 8U) {
            std::array<unsigned, 2> id{};
            std::memcpy(id.data(), bytes.data() + offset, 8U);
            if (id[0] > 1U) {
                id[1] = (id[1] & 0x80000000U) | source.at(id[1] & 0x7fffffffU);
                std::memcpy(bytes.data() + offset, id.data(), 8U);
            }
        }
        return bytes;
    };
    panel.material.double_sided = true;
    for (unsigned index = 0; index < 24; ++index) {
        panel.id = index + 2U;
        test::set_translation(panel, {0, 0, 1.F + float(index) * .3F});
        world.sections.push_back(panel);
    }
    FrameOptions base{.technique = Technique::Off, .ambient_occlusion = false};
    base.mesh_cluster_culling = base.gpu_frustum_culling = base.gpu_occlusion_culling = true;
    auto experiment = base;
    experiment.depth_prediction = DepthPrediction::Enabled;
    auto ordered = experiment;
    ordered.depth_prediction = DepthPrediction::OrderedPrefix;
    Renderer incremental(device, test::shader_assets(), resources);
    incremental.resize(384, 256);
    struct Scene {
        unsigned panels;
        bool     covered;
    };
    for (auto [panels, covered] : {Scene{24, false}, Scene{24, true}, Scene{1, false}}) {
        world.sections.resize(panels + 1U);
        world.camera.position.x = 0;
        test::set_translation(world.sections.front(), {covered ? 0.F : 30.F, 0, 0});
        test::publish(incremental, world, false);
        for (auto* view : {&control, &candidate}) {
            test::publish(*view, world, false);
            // The baseline no longer builds an unused pyramid. Seed the
            // prediction candidate from its own cold, fully recovered frame.
            view->draw(world.camera, view == &candidate ? experiment : base);
            ASSERT_EQ(view->frame_plan().executes(Stage::DepthPyramid), view == &candidate);
            ASSERT_GT(view->mesh_lods().cluster_instances, 0U);
        }
        // Track the current camera's own rejections separately. The wall in
        // the open case is outside the frustum, not occluded by old depth.
        auto frustum = base;
        frustum.gpu_occlusion_culling = false;
        control.draw(world.camera, frustum);
        auto const visible = control.capture_culling_counts();
        auto const frustum_count = std::accumulate(visible.begin(), visible.end(), std::size_t{});
        control.draw(world.camera, base);
        auto diagnostic = experiment;
        diagnostic.depth_prediction = DepthPrediction::Measure;
        candidate.draw(world.camera, diagnostic);
        auto const counts = candidate.capture_depth_prediction();
        auto const cold = control.capture_visibility();
        auto const warm = candidate.capture_visibility();
        ASSERT_EQ(cold.depth, warm.depth);
        ASSERT_EQ(cold.identities, warm.identities);
        EXPECT_LE(counts.predicted, frustum_count);
        EXPECT_LE(frustum_count, counts.candidates);

        // These comparisons run outside the timing loop. An unculled view
        // draws the same source triangles at each distinct camera position.
        auto unculled = base;
        unculled.gpu_frustum_culling = unculled.gpu_occlusion_culling = unculled.mesh_cluster_culling = false;
        for (unsigned pose = 0; pose < 5; ++pose) {
            world.camera.position.x = .015F * float(pose);
            control.draw(world.camera, unculled);
            candidate.draw(world.camera, experiment);
            auto const exact = control.capture_visibility();
            auto const predicted = candidate.capture_visibility();
            ASSERT_EQ(predicted.depth, exact.depth);
            ASSERT_EQ(source_ids(predicted.identities), exact.identities);
            incremental.draw(world.camera, ordered);
            auto const prefix = incremental.capture_visibility();
            ASSERT_EQ(prefix.depth, exact.depth);
            ASSERT_EQ(source_ids(prefix.identities), exact.identities);
            compare_ids(control, candidate);
        }
        control.draw(world.camera, base);
        constexpr unsigned          samples = 61;
        std::array<double, samples> current{}, predicted{}, prefix_ms{};
        auto const                  measure = [&](Renderer& view, FrameOptions frame) {
            view.draw(world.camera, frame);
            auto const completed = view.latest_completed_frame();
            require(completed && completed->frame_id == view.last_recorded_frame_id() &&
                        completed->plan.effective.depth_prediction == frame.depth_prediction,
                    "Depth prediction did not execute on this frame");
            return test::frame_cost(*completed).total_ms;
        };
        for (unsigned i = 0; i < samples; ++i) {
            world.camera.position.x = .015F * float(i % 5U);
            if (i % 2U) {
                prefix_ms[i] = measure(incremental, ordered);
                current[i] = measure(control, base);
                predicted[i] = measure(candidate, experiment);
            } else {
                predicted[i] = measure(candidate, experiment);
                current[i] = measure(control, base);
                prefix_ms[i] = measure(incremental, ordered);
            }
        }
        compare_ids(control, candidate);
        EXPECT_EQ(control.capture_visibility().identities, candidate.capture_visibility().identities);
        std::cout << "Previous depth 384x256 panels=" << panels << " covered=" << covered << " candidates=" << counts.candidates
                  << " frustum=" << frustum_count << " rejected=" << frustum_count - counts.predicted << " recovered=" << counts.recovered
                  << " repeated=" << counts.repeated << " current_median_ms=" << test::percentile(current, .5)
                  << " previous_median_ms=" << test::percentile(predicted, .5) << " current_p95_ms=" << test::percentile(current, .95)
                  << " ordered_median_ms=" << test::percentile(prefix_ms, .5) << " ordered_p95_ms=" << test::percentile(prefix_ms, .95)
                  << " previous_p95_ms=" << test::percentile(predicted, .95) << '\n';
    }
}

TEST(RendererVisibilityPipelineGpu, LocalPressureRetainsFullResolutionGeometry) {
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<renderer::RenderResources>(device);
    auto             world = test::world();
    world.camera.position = {0, 0, -6};
    auto sheet = test::section(foreground_id);
    sheet.authored_outward_normals = false;
    sheet.mesh = sloped_sheet();
    world.sections = {sheet};
    renderer::FrameOptions frame;
    frame.output = renderer::Output::WorldPosition;
    auto draw = [&](bool pressure) {
        renderer::Renderer view(device, test::shader_assets(), resources);
        view.resize(width, height);
        test::publish(view, world, false);
        if (pressure)
            device.set_optional_growth_limit(0);
        view.draw(world.camera, frame);
        EXPECT_TRUE(view.frame_plan().available());
        auto const& upload = view.mesh_lods().paging.visibility;
        EXPECT_EQ(upload.resident_views > 0, pressure);
        EXPECT_EQ(upload.payload_bytes == 0, pressure);
        EXPECT_GT(std::ranges::count(view.capture_surface_ids().pixels, foreground_id), 0);
        return view.capture_linear(frame.output).pixels;
    };
    auto expected = draw(false);
    EXPECT_TRUE(expected == draw(true));
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, UniformVertexTailPreservesShading) {
    graphics::Device   device(test::validation());
    auto               resources = std::make_shared<renderer::RenderResources>(device);
    renderer::Renderer view(device, test::shader_assets(), resources);
    view.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto sheet = test::section(foreground_id);
    sheet.authored_outward_normals = false;
    sheet.material.base_color_texture.image = texture(false, false);
    sheet.material.base_color_texture.texcoord = 1U;
    auto mesh = std::make_shared<assets::MeshAsset>(*sloped_sheet());
    mesh->vertices.resize(24576, mesh->vertices.front());
    for (auto& vertex : mesh->vertices) {
        vertex.uv1 = {0.31F, 0.67F};
        vertex.color = {0.9F, 0.25F, 0.6F, 1.F};
    }
    auto control = std::make_shared<assets::MeshAsset>(*mesh);
    // Only the unused vertex differs. A one-bit change must prevent broadcasting.
    control->vertices.back().color.x = std::nextafter(0.9F, 1.F);
    renderer::FrameOptions frame;
    frame.technique = renderer::Technique::Off;
    frame.ambient_occlusion = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    auto draw = [&](auto const& source) {
        sheet.mesh = source;
        world.sections = {sheet};
        test::publish(view, world, false);
        view.draw(world.camera, frame);
        EXPECT_TRUE(view.frame_plan().effective.visibility_buffer());
        EXPECT_EQ(view.mesh_lods().paging.visibility.header_bytes, 32U);
        EXPECT_EQ(view.mesh_lods().paging.visibility.resident_views, 2U);
        EXPECT_EQ(view.mesh_lods().paging.visibility.payload_bytes, 0U);
        EXPECT_GT(std::ranges::count(view.capture_surface_ids().pixels, foreground_id), 0);
        return view.capture_linear().pixels;
    };
    auto expected = draw(control);
    ASSERT_TRUE(resources->find_mesh(*control));
    EXPECT_EQ(resources->find_mesh(*control)->vertex_view.StrideInBytes, 72U);
    auto actual = draw(mesh);
    ASSERT_TRUE(resources->find_mesh(*mesh));
    EXPECT_EQ(resources->find_mesh(*mesh)->vertex_view.StrideInBytes, 48U);
    EXPECT_TRUE(expected == actual);
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, SpatialInstanceHierarchyPreservesLaneOrder) {
    using namespace renderer;
    graphics::Device   device(test::validation());
    RenderResources    resources(device);
    FrustumCulling     culling(device, test::shader_assets());
    constexpr unsigned n = 4096 + 275;
    for (unsigned variant : {0U, 1U, 2U}) {
        SCOPED_TRACE(variant);
        bool const                  pair = variant == 1;
        bool const                  mixed_roles = variant != 2;
        unsigned const              ranges = pair ? 2U : 1U;
        std::array<CullingBatch, 1> batches{{{.first = 0, .count = n, .index_count = ranges * 3, .command_count = ranges}}};
        std::vector<CullingCommand> commands{{0, n, 3, 0, 0, 0, 0, pair ? 1U : ~0U}};
        if (pair)
            commands.push_back({n, n, 3, 0, 3, 0, 0, ~0U, 1.F});
        // Alternate distant clusters within every wave. Neither the instance block
        // parent nor a consecutive 64-row bound could reject either side.
        std::vector<CullingBounds> boxes;
        for (unsigned j = 0; j < ranges; ++j) {
            for (unsigned i = 0; i < n; ++i) {
                float x = i % 2 ? 8.F : -8.F;
                boxes.push_back({{x - .1F, -.1F, .1F}, {x + .1F, .1F, .2F}, mixed_roles && i % 17 == 0 ? 2U : 1U});
            }
        }
        auto layout = IndirectDrawLayout::prepare(batches, commands, boxes.size(), n);
        auto hierarchy = boxes;
        layout.append_parents(hierarchy);
        for (auto const& block : layout.blocks) {
            auto const root = block.parent_bounds;
            ASSERT_LT(root + 2, hierarchy.size());
            EXPECT_LT(hierarchy[root].min.x, 0.F);
            EXPECT_GT(hierarchy[root].max.x, 0.F);
            EXPECT_LT(hierarchy[root + 1].max.x, 0.F);
            EXPECT_GT(hierarchy[root + 2].min.x, 0.F);
            EXPECT_EQ(hierarchy[root + 1].casts_shadows, 0x55555555U);
            EXPECT_EQ(hierarchy[root + 2].casts_shadows, 0x55555555U);
        }
        auto publication = culling.prepare(boxes, batches, std::move(commands), n);
        culling.publish(std::move(publication));
        for (bool wave : {false, true}) {
            if (wave && !device.capabilities().wave_operations)
                continue;
            auto frame = geometry_fixture_options(Output::SurfaceId);
            frame.gpu_frustum_culling = true;
            frame.wave_culling = wave;
            auto const plan = make_frame_plan(frame, {.has_instances = true, .wave_operations = device.capabilities().wave_operations});
            ASSERT_EQ(culling.poll_pipeline(resources, plan, true, false).state, PipelinePreparation::State::Ready);
            for (float shift : {8.F, 0.F, -8.F, 16.F, 8.F}) {
                DirectX::XMFLOAT4X4 projection;
                DirectX::XMStoreFloat4x4(&projection, DirectX::XMMatrixIdentity());
                SCOPED_TRACE(wave);
                SCOPED_TRACE(shift);
                bool const enclosed = shift == 16.F;
                projection._41 = enclosed ? 0.F : shift;
                projection._44 = enclosed ? 16.F : (shift > 0 ? .5F : 1.F);
                culling.record(device.begin(), projection, plan.effective);
                device.submit(true);
                auto const decisions = culling.capture_decisions();
                ASSERT_EQ(decisions.rows.size(), boxes.size());
                for (unsigned j = 0; j < ranges; ++j) {
                    for (unsigned i = 0; i < n; ++i) {
                        auto const& row = decisions.rows[j * n + i];
                        bool const  selected = !pair || j == unsigned(projection._44 >= 1.F);
                        bool const  visible = enclosed || (i % 2 ? shift < 0 : shift > 0);
                        ASSERT_EQ(row.source_row, i);
                        ASSERT_EQ(row.submitted, selected && visible && (!mixed_roles || i % 17 != 0)) << i;
                    }
                }
            }
        }
    }
}

TEST(RendererVisibilityPipelineGpu, CrossPagePackedAndPairSelection) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    FrustumCulling   culling(device, test::shader_assets());
    // Row zero owns the upper range. Rows 1-2 share a binding, row 3 is
    // independent and row 4 has a local replacement below the same upper
    // range. Row 5 is a separate two-command root for the pair fast path.
    std::array<CullingBatch, 6> batches{{
        {.first = 0, .count = 1, .index_count = 3},
        {.first = 1, .count = 1, .index_count = 3, .first_command = 1, .pool = 1},
        {.first = 2, .count = 1, .index_count = 3, .first_command = 2, .first_index = 3, .pool = 1},
        {.first = 3, .count = 1, .index_count = 3, .first_command = 3},
        {.first = 4, .count = 1, .index_count = 6, .first_command = 4, .command_count = 2},
        {.first = 5, .count = 1, .index_count = 6, .first_command = 6, .command_count = 2},
    }};
    std::vector<CullingCommand> commands{
        {0, 1, 3, 0, 0, 0, 0, ~0U, 2.F}, {1, 1, 3, 1, 0, 0, 0, 0},      {2, 1, 3, 2, 0, 0, 0, 0}, {3, 1, 3, 3, 0, 0, 0, 0},
        {4, 1, 3, 4, 0, 0, 0, 5},        {5, 1, 3, 4, 3, 0, 0, 0, 1.F}, {6, 1, 3, 5, 0, 0, 0, 7}, {7, 1, 3, 5, 3, 0, 0, ~0U, 1.F},
    };
    std::array<CullingBounds, 8> bounds;
    bounds.fill({{-.1F, -.1F, .1F}, {.1F, .1F, .2F}, 1});
    auto publication = culling.prepare(bounds, batches, std::move(commands), batches.size());
    ASSERT_EQ(batches[1].submission_span, 2U);
    ASSERT_EQ(publication.layout.blocks.at(batches[1].first_block).command_count, 0U);
    ASSERT_GE(batches[3].first_block, publication.layout.regular_blocks);
    culling.publish(std::move(publication));
    for (bool wave : {false, true}) {
        if (wave && !device.capabilities().wave_operations)
            continue;
        SCOPED_TRACE(wave);
        auto frame = geometry_fixture_options(Output::SurfaceId);
        frame.gpu_frustum_culling = true;
        frame.wave_culling = wave;
        auto const plan = make_frame_plan(frame, {.has_instances = true, .wave_operations = device.capabilities().wave_operations});
        ASSERT_TRUE(plan.pass(Stage::Culling).required);
        ASSERT_EQ(plan.effective.wave_culling, wave);
        ASSERT_EQ(culling.poll_pipeline(resources, plan, true, false).state, PipelinePreparation::State::Ready);
        auto check = [&](float w, std::vector<unsigned> const& expected) {
            SCOPED_TRACE(w);
            DirectX::XMFLOAT4X4 projection;
            DirectX::XMStoreFloat4x4(&projection, DirectX::XMMatrixIdentity());
            projection._44 = w;
            culling.record(device.begin(), projection, plan.effective);
            device.submit(true);
            EXPECT_EQ(culling.capture_counts(), expected);
        };
        check(.5F, {0, 1, 1, 1, 1, 0, 1, 0});
        check(1.F, {0, 1, 1, 1, 0, 1, 0, 1});
        check(2.F, {1, 0, 0, 0, 0, 0, 0, 1});
        check(.5F, {0, 1, 1, 1, 1, 0, 1, 0});
    }
}

TEST(RendererVisibilityPipelineGpu, CullingPublicationRetainsUnchangedTables) {
    graphics::Device         device(test::validation());
    renderer::FrustumCulling culling(device, test::shader_assets());
    auto                     prepare = [&](float x, int vertex) {
        renderer::CullingBounds bounds{{x, 0, 0}, {x + 1, 1, 1}, 1};
        renderer::CullingBatch  batch{.first = 0, .count = 1, .index_count = 3, .base_vertex = vertex};
        return culling.prepare({&bounds, 1}, {&batch, 1}, {{0, 1, 3, 0, 0}}, 1);
    };
    auto initial = prepare(0, 0);
    culling.publish(initial);
    auto moved = prepare(2, 0);
    EXPECT_NE(initial.bounds.Get(), moved.bounds.Get());
    EXPECT_EQ(initial.blocks.Get(), moved.blocks.Get());
    EXPECT_EQ(initial.commands.Get(), moved.commands.Get());
    EXPECT_EQ(initial.draw_arguments.Get(), moved.draw_arguments.Get());
    EXPECT_EQ(culling.retired_resources(moved), (std::array<ID3D12Resource*, 4>{initial.bounds.Get(), nullptr, nullptr, nullptr}));
    culling.publish(moved);
    auto relocated = prepare(2, 3);
    EXPECT_NE(moved.commands.Get(), relocated.commands.Get());
    EXPECT_EQ(culling.retired_resources(relocated),
              (std::array<ID3D12Resource*, 4>{moved.bounds.Get(), nullptr, moved.commands.Get(), nullptr}));
    culling.publish(relocated);
    auto empty = culling.prepare({}, {}, {}, 0);
    EXPECT_EQ(culling.retired_resources(empty), (std::array<ID3D12Resource*, 4>{relocated.bounds.Get(), relocated.blocks.Get(),
                                                                                relocated.commands.Get(), relocated.draw_arguments.Get()}));
}

TEST(RendererVisibilityPipelineGpu, OriginalRowsAcrossIndirectBlocks) {
    graphics::Device   device(test::validation());
    auto               resources = std::make_shared<renderer::RenderResources>(device);
    renderer::Renderer control(device, test::shader_assets(), resources);
    renderer::Renderer indirect(device, test::shader_assets(), resources);
    control.resize(width, height);
    indirect.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};

    auto sheet = test::section(0x10'1234'5678ULL);
    sheet.mesh = sloped_sheet();
    test::set_scale(sheet, {.1F, .1F, .1F});
    test::set_translation(sheet, {-3, 0, 0});
    world.sections.push_back(sheet);
    std::vector<unsigned> expected{1U, 0U};

    // Dense runs, gaps crossing lanes 31/32 and 63/64, and a partial
    // second block. All IDs have identical low words.
    auto box = test::section(1);
    for (unsigned row = 0; row < 4193U; ++row) {
        bool const keep = row < 128 || (row % 64U != 31U && row % 64U != 32U && row % 7U != 0U);
        box.id = (std::uint64_t{row + 100} << 32U) | 0x1234'5678ULL;
        test::set_scale(box, {row % 2 ? -.075F : .075F, .055F, .09F});
        test::set_translation(
            box, {keep ? (static_cast<float>(row % 65U) - 32.F) * .09F : 200.F, (static_cast<float>(row / 65U) - 32.F) * .075F, 0.F});
        world.sections.push_back(box);
        expected[1] += keep ? 1U : 0U;
    }
    // More than one group of singleton meshes, sharing the same two
    // source meshes but requiring distinct nonzero instance offsets.
    for (unsigned i = 0; i < 67U; ++i) {
        auto row = i % 2U ? box : sheet;
        row.id = (std::uint64_t{i + 5000} << 32U) | 0x1234'5678ULL;
        bool const keep = i % 3U == 0;
        test::set_translation(row, {keep ? 3.4F : -100.F, (static_cast<float>(i) - 33.F) * .075F, 0.F});
        world.sections.push_back(row);
        expected.push_back(keep ? 1U : 0U);
    }
    test::publish(control, world, false);
    test::publish(indirect, world, false);
    renderer::FrameOptions frame{.output = renderer::Output::SurfaceId, .ambient_occlusion = false, .gpu_frustum_culling = false};
    control.draw(world.camera, frame);
    auto const ids = control.capture_surface_ids().pixels;
    EXPECT_GT(std::ranges::count_if(ids, [](auto id) { return (id >> 32U) > 100U; }), 500);
    frame.gpu_frustum_culling = true;
    for (bool wave : {false, true}) {
        frame.wave_culling = wave;
        indirect.draw(world.camera, frame);
        EXPECT_EQ(indirect.capture_culling_counts(), expected);
        compare_ids(control, indirect);
    }
}

TEST(RendererVisibilityPipelineGpu, Contracts) {
    auto validation = tajs::test::validation();
    diagnostic_directory = tajs::test::runtime_options().diagnostics;
    verify_packed_geometry();
    graphics::Device device(validation);
    verify_modes(device, tajs::test::shader_assets());
    device.wait_idle();
    std::cout << "Visibility identities, gradients, motion and conservative current-depth culling passed.\n";
}

TEST(RendererVisibilityPipelineGpu, ReliefDetailTransitions) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    constexpr unsigned w = 512, h = 256;
    auto               options = geometry_fixture_options(Output::VertexNormal);
    options.gpu_geometry = options.mesh_cluster_culling = true;
    options.mesh_page_budget_kib = 32768;
    options.static_mesh_lod_error_pixels = .5F;
    auto measure = [&](Renderer& view, char const* phase) {
        auto const                           image = view.capture_linear(Output::VertexNormal);
        auto const                           visibility = view.capture_visibility();
        std::vector<std::array<unsigned, 2>> ids(w * h);
        require(visibility.identities.size() == ids.size() * sizeof(ids[0]), "Invalid visibility dimensions");
        std::memcpy(ids.data(), visibility.identities.data(), visibility.identities.size());
        float    boundary = 0, interior = 0;
        unsigned edges = 0;
        for (unsigned i = 0; i < w * h; ++i) {
            require(ids[i][0] != 0, "Hole in relief");
            unsigned const x = i % w, y = i / w;
            bool const     edge = (x && ids[i - 1][0] != ids[i][0]) || (y && ids[i - w][0] != ids[i][0]) ||
                                  (x + 1 < w && ids[i + 1][0] != ids[i][0]) || (y + 1 < h && ids[i + w][0] != ids[i][0]);
            edges += edge;
            float const u = (float(x) + .5F) / w, v = 1.F - (float(y) + .5F) / h;
            float const dx = .06F * std::cos(12 * u) * std::cos(16 * v), dy = -.16F * std::sin(12 * u) * std::sin(16 * v);
            float const n = 1.F / std::sqrt(1 + dx * dx + dy * dy);
            std::array  expected{dx * n, dy * n, -n};
            for (unsigned c = 0; c < 3; ++c) {
                auto&       worst = edge ? boundary : interior;
                float const actual = image.pixels[i * 4 + c];
                require(std::isfinite(actual), "Nonfinite normal");
                worst = std::max(worst, std::abs(expected[c] - actual));
            }
        }
        std::ranges::sort(ids);
        auto const  triangles = std::unique(ids.begin(), ids.end()) - ids.begin();
        auto const& pages = view.mesh_lods().paging;
        std::cout << "relief " << phase << " resident=" << pages.resident << " pending=" << pages.pending_sources
                  << " visible_triangles=" << triangles << " boundary_pixels=" << edges << " boundary_error=" << boundary
                  << " interior_error=" << interior << '\n';
        // The source-detail bound remains independent of the simplified LOD.
        if (pages.resident) {
            EXPECT_GT(edges, 0U);
            EXPECT_LT(boundary, .002F);
        }
        EXPECT_LT(interior, .003F);
        return std::pair{triangles, image.pixels};
    };
    Renderer interactive(device, test::shader_assets());
    interactive.resize(w, h);
    interactive.set_interactive_world(world, options);
    interactive.draw(world.camera, options);
    measure(interactive, "first");
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (interactive.mesh_lods().paging.pending_sources && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        interactive.draw(world.camera, options);
    }
    ASSERT_EQ(interactive.mesh_lods().paging.pending_sources, 0U);
    ASSERT_GT(interactive.mesh_lods().paging.resident, 1U);
    auto const settled = measure(interactive, "settled");
    Renderer   pinned(device, test::shader_assets());
    pinned.resize(w, h);
    pinned.set_capture_world(world, {&options, 1});
    pinned.draw(world.camera, options);
    ASSERT_GT(pinned.mesh_lods().paging.resident, 1U);
    auto const fixed = measure(pinned, "fixed");
    EXPECT_TRUE(fixed == settled);
    options.static_mesh_lod_error_pixels = .00001F;
    pinned.set_capture_world(world, {&options, 1});
    pinned.draw(world.camera, options);
    auto const fine = measure(pinned, "fine");
    EXPECT_EQ(fine.first, 32768);
    EXPECT_LT(fixed.first, fine.first);
}

void check_chart(renderer::Renderer& view, renderer::Output output, scene::Camera const& camera) {
    using renderer::Output;
    auto const image = view.capture_linear(output);
    auto const w = image.width, h = image.height;
    ASSERT_GT(w, 0U);
    ASSERT_GT(h, 0U);
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) {
            float const u = .5F + (camera.position.x + ((float(x) + .5F) / float(w) - .5F) * camera.orthographic_width_m) / 16.F;
            float const v = .5F + (.5F - (float(y) + .5F) / float(h)) * camera.orthographic_height_m / 8.F;
            bool const  right = u >= .5F;
            auto const* pixel = image.pixels.data() + 4 * (y * w + x);
            if (output == Output::Uv0) {
                ASSERT_NEAR(pixel[0], right ? 1.5F - u : u, .0006F) << x << "," << y;
                ASSERT_NEAR(pixel[1], v, .0006F);
            } else {
                ASSERT_GT(pixel[0] * (right ? -1.F : 1.F), .99F);
                ASSERT_NEAR(pixel[3], right ? 1.F : -1.F, 1.e-6F);
            }
        }
}

TEST(RendererVisibilityPipelineGpu, VisibilityDebugViews) {
    using namespace renderer;
    graphics::Device   device(test::validation());
    Renderer           view(device, test::shader_assets());
    constexpr unsigned w = 320, h = 180;
    view.resize(w, h);
    auto world = scene::geometry_fixture("geo-mirrored");
    world.sections[0].id = 101;
    world.sections[1].id = 202;
    for (auto output : {Output::VisibilityRow, Output::PrimitiveId, Output::FaceOrientation}) {
        SCOPED_TRACE(static_cast<int>(output));
        auto frame = geometry_fixture_options(output);
        view.set_capture_world(world, {&frame, 1});
        view.draw(world.camera, frame);
        ASSERT_TRUE(view.frame_plan().available());
        ASSERT_FALSE(view.frame_plan().executes(Stage::Surface));
        auto const display = view.capture();
        auto const hit = view.capture_linear(output);
        auto const stable = view.capture_linear(Output::SurfaceId);
        ASSERT_EQ(display.size(), w * h * 4U);
        ASSERT_EQ(hit.pixels.size(), display.size());
        ASSERT_EQ(stable.pixels.size(), display.size());
        std::array<unsigned, 3>                 counts{};
        std::array<std::array<unsigned, 12>, 2> colors{};
        for (unsigned i = 0; i < w * h; ++i) {
            unsigned const row = static_cast<unsigned>(hit.pixels[i * 4]);
            ASSERT_LE(row, 2U);
            ++counts[row];
            auto const*    rgb = display.data() + i * 4;
            unsigned const color = rgb[0] | (unsigned(rgb[1]) << 8) | (unsigned(rgb[2]) << 16);
            if (!row) {
                ASSERT_EQ(color, 0U);
                continue;
            }
            ASSERT_NE(color, 0U);
            ASSERT_EQ(stable.pixels[i * 4], float(row * 101));
            // The first box faces outward. Reflection in X reverses raster winding.
            bool const front = row == 1;
            ASSERT_EQ(hit.pixels[i * 4 + 2], float(front));
            if (output == Output::FaceOrientation) {
                ASSERT_EQ(rgb[0], front ? 0 : 255);
                ASSERT_NEAR(rgb[1], front ? 255 : 128, 1);
                ASSERT_EQ(rgb[2], 0);
                continue;
            }
            unsigned const index = output == Output::VisibilityRow ? 0 : static_cast<unsigned>(hit.pixels[i * 4 + 1]);
            ASSERT_LT(index, 12U);
            auto& previous = colors[row - 1][index];
            if (previous)
                ASSERT_EQ(color, previous);
            previous = color;
        }
        for (auto count : counts)
            EXPECT_GT(count, 0U);
        if (output != Output::FaceOrientation) {
            std::vector<unsigned> seen;
            for (auto const& row : colors)
                for (auto color : row)
                    if (color)
                        seen.push_back(color);
            std::ranges::sort(seen);
            EXPECT_EQ(std::adjacent_find(seen.begin(), seen.end()), seen.end());
            if (output == Output::PrimitiveId)
                EXPECT_GT(seen.size(), 2U);
        }
    }
}

TEST(RendererVisibilityPipelineGpu, VisibilityRowsShareEntity) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(512, 256);
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    auto frame = geometry_fixture_options(Output::VisibilityRow);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;
    frame.static_mesh_lod_error_pixels = .00001F;
    view.set_capture_world(world, {&frame, 1});
    view.draw(world.camera, frame);
    ASSERT_TRUE(view.frame_plan().effective.gpu_geometry);
    ASSERT_FALSE(view.frame_plan().executes(Stage::Materials) || view.frame_plan().executes(Stage::Lighting) ||
                 view.frame_plan().executes(Stage::Surface));
    auto const& pages = view.mesh_lods().paging;
    ASSERT_GT(pages.resident, 1U);
    EXPECT_EQ(pages.visibility.payload_bytes, 0U);
    EXPECT_EQ(pages.visibility.header_bytes, 0U);
    auto const raw = view.capture_linear(Output::VisibilityRow);
    auto const stable = view.capture_linear(Output::SurfaceId);
    ASSERT_EQ(raw.pixels.size(), stable.pixels.size());
    std::vector<bool> seen(pages.page_rows);
    for (std::size_t i = 0; i < raw.pixels.size(); i += 4) {
        auto const row = static_cast<unsigned>(raw.pixels[i]);
        ASSERT_GT(row, 0U);
        ASSERT_LE(row, seen.size());
        seen[row - 1] = true;
        ASSERT_EQ(stable.pixels[i], 1.F);
    }
    EXPECT_EQ(std::ranges::count(seen, true), pages.resident);
}

TEST(RendererVisibilityPipelineGpu, SourceCorrespondencePreview) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(256, 128);
    auto world = scene::geometry_fixture("geo-seam");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 20;
    world.camera.orthographic_height_m = 10;
    unsigned exact = 0, simplified = 0, background = 0;
    for (unsigned budget : {0U, 256U, 32768U, 256U}) {
        auto frame = geometry_fixture_options(Output::SourceCorrespondence);
        frame.gpu_geometry = frame.mesh_cluster_culling = budget != 0;
        frame.static_mesh_lod_error_pixels = budget ? .00001F : 0.F;
        frame.mesh_page_budget_kib = budget;
        view.set_capture_world(world, {&frame, 1});
        view.draw(world.camera, frame);
        ASSERT_TRUE(view.frame_plan().available());
        ASSERT_FALSE(view.frame_plan().executes(Stage::Lighting) || view.frame_plan().executes(Stage::Materials));
        auto const hits = view.capture_source_hits();
        auto const raw = view.capture_linear(frame.output);
        auto const rgb = view.capture();
        ASSERT_EQ(hits.size(), 256U * 128U);
        ASSERT_EQ(rgb.size(), hits.size() * 4);
        ASSERT_EQ(raw.pixels.size(), rgb.size());
        for (std::size_t i = 0; i < hits.size(); ++i) {
            unsigned const state = !hits[i].entity ? 0U : hits[i].triangle == ~0U ? 2U : 1U;
            ++(state == 0 ? background : state == 1 ? exact : simplified);
            constexpr float palette[][3] = {{0, 0, 0}, {0, .75F, 1}, {1, .5F, 0}};
            for (unsigned c = 0; c < 3; ++c) {
                ASSERT_EQ(raw.pixels[4 * i + c], palette[state][c]);
                ASSERT_NEAR(float(rgb[4 * i + c]), 255.F * palette[state][c], 1.F) << i << " budget " << budget;
            }
        }
    }
    EXPECT_GT(exact, 0U);
    EXPECT_GT(simplified, 0U);
    EXPECT_GT(background, 0U);
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, PageResidencyPreviewMatchesPublishedBacking) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(512, 256);
    auto world = scene::geometry_fixture("geo-seam");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    for (unsigned budget : {0U, 256U, 32768U, 256U, 0U}) {
        SCOPED_TRACE(budget);
        auto frame = geometry_fixture_options(Output::PageResidency);
        frame.gpu_geometry = frame.mesh_cluster_culling = budget != 0;
        frame.static_mesh_lod_error_pixels = budget ? .00001F : 0.F;
        frame.recover_mesh_detail = false; // Exercise the page cut even with a retained source.
        frame.mesh_page_budget_kib = budget;
        view.set_capture_world(world, {&frame, 1});
        for (unsigned repeat = 0; repeat < 2; ++repeat) {
            view.draw(world.camera, frame);
            ASSERT_TRUE(view.frame_plan().available());
            ASSERT_FALSE(view.frame_plan().executes(Stage::Surface) || view.frame_plan().executes(Stage::Lighting) ||
                         view.frame_plan().executes(Stage::Materials));
            auto const& pages = view.mesh_lods().paging;
            ASSERT_EQ(pages.visibility.payload_bytes, 0U);
            ASSERT_EQ(pages.visibility.header_bytes, 0U);
            if (budget == 256) {
                ASSERT_GT(pages.resident, 0U);
                ASSERT_LT(pages.resident, pages.pages);
            } else if (budget) {
                ASSERT_GT(pages.resident, 1U);
                ASSERT_EQ(pages.resident, pages.pages);
            }
            auto const hit = view.capture_linear(Output::PageResidency);
            auto const rgb = view.capture();
            ASSERT_EQ(hit.pixels.size(), 512U * 256U * 4U);
            ASSERT_EQ(rgb.size(), hit.pixels.size());
            std::vector<int> backing(pages.pages + 1, -1);
            for (std::size_t i = 0; i < rgb.size(); i += 4) {
                auto const state = static_cast<int>(hit.pixels[i]);
                auto const page = static_cast<unsigned>(hit.pixels[i + 1]);
                ASSERT_EQ(hit.pixels[i + 3], 1.F);
                ASSERT_LT(page, backing.size());
                ASSERT_EQ(page == 0, budget == 0);
                if (backing[page] != -1)
                    ASSERT_EQ(backing[page], state);
                backing[page] = state;
                if (!budget)
                    ASSERT_EQ(state, 0);
                else
                    ASSERT_TRUE(state == 1 || state == 2);
                // Compare exact preview channels to the CPU publication for each winning row.
                constexpr unsigned palette[][3] = {{128, 128, 128}, {255, 128, 0}, {0, 191, 255}};
                for (unsigned c = 0; c < 3; ++c)
                    ASSERT_NEAR(float(rgb[i + c]), float(palette[state][c]), 1.F);
            }
            if (budget) {
                EXPECT_EQ(std::ranges::count(backing, 2), pages.resident);
                EXPECT_EQ(std::ranges::count(backing, 1), pages.pages - pages.resident);
            }
        }
    }
}

TEST(RendererVisibilityPipelineGpu, AnimatedBlockLayouts) {
    using namespace renderer;
    graphics::Device device(test::validation());
    FrustumCulling   culling(device, test::shader_assets());
    // A replacement pair, independent clusters straddling a 4096-row
    // boundary, and pooled singletons sharing a common parent.
    std::vector<CullingBatch>   batches;
    std::vector<CullingCommand> commands;
    unsigned                    rows = 0, leaves = 0;
    auto                        add = [&](unsigned count, unsigned clusters, bool pool) {
        auto first = static_cast<unsigned>(commands.size());
        batches.push_back({.first = rows,
                           .count = count,
                           .index_count = clusters * 3,
                           .first_command = first,
                           .command_count = clusters,
                           .pool = pool ? 1ULL : 0ULL,
                           .cluster_bounds = clusters > 1});
        for (unsigned j = 0; j < clusters; ++j) {
            commands.push_back({leaves, count, 3, rows, 3 * j});
            leaves += count;
        }
        if (clusters == 2)
            commands[first].parent = first + 1;
        rows += count;
    };
    add(600, 2, false);
    add(1500, 3, false);
    for (unsigned i = 0; i < 256; ++i)
        add(1, 1, true);
    std::array const dirty{63U, 64U, 511U, 512U, 600U + 1365U, 2100U + 173U};
    auto             box = [&](unsigned row, unsigned cluster, bool moved) {
        float const x = moved && std::ranges::contains(dirty, row) ? -float(row + 100) : float(row);
        float const y = cluster == ~0U ? 0.F : float(cluster + 1);
        return CullingBounds{{x, y, 0}, {x + 1, y + 1, 1}, 1U, y * .25F};
    };
    auto build = [&](bool moved) {
        std::vector<CullingBounds> result;
        for (auto const& batch : batches)
            for (unsigned j = 0; j < batch.command_count; ++j)
                for (unsigned i = 0; i < batch.count; ++i)
                    result.push_back(box(batch.first + i, batch.cluster_bounds ? j : ~0U, moved));
        return result;
    };
    auto original = build(false);
    auto publication = culling.prepare(original, batches, commands, rows, nullptr, true);
    ASSERT_EQ(batches.back().submission_span, 0U);
    auto layout = publication.layout;
    culling.publish(std::move(publication));
    layout.append_parents(original);
    auto expected = build(true);
    layout.append_parents(expected);
    auto patch = culling.prepare_patch(batches, dirty, [&](unsigned row, unsigned cluster) { return box(row, cluster, true); });
    ASSERT_TRUE(patch);
    std::size_t next = 0;
    for (auto [first, count] : patch->ranges) {
        ASSERT_LE(first + count, original.size());
        ASSERT_LE(next + count, patch->data.size());
        std::copy_n(patch->data.begin() + next, count, original.begin() + first);
        next += count;
    }
    ASSERT_EQ(next, patch->data.size());
    ASSERT_LT(next, 100U);
    ASSERT_EQ(original.size(), expected.size());
    EXPECT_EQ(std::memcmp(original.data(), expected.data(), expected.size() * sizeof(CullingBounds)), 0);
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, AnimatedResidentPages) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets()), fresh(device, test::shader_assets());
    view.resize(256, 128);
    fresh.resize(256, 128);
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{0}});
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = 32768;
    // Finish cooking independently of CPU worker timing, then exercise the
    // interactive pose path against an independently selected full scene.
    view.set_capture_world(world, {&frame, 1});
    view.draw(world.camera, frame);
    view.set_interactive_world(world, frame);
    view.draw(world.camera, frame);
    ASSERT_TRUE(view.mesh_lods().paging.fully_resident);
    auto const* layout = view.geometry_rows();
    ASSERT_NE(layout, nullptr);
    ASSERT_GT(layout->rows(0).size(), 1U);
    for (float x : {1.F, -2.F, 0.F}) {
        auto& row = world.sections.front();
        test::set_translation(row, {x, 0, 0});
        world.bounds = row.bounds = test::bounds(row);
        auto const stats = view.set_interactive_world(world, frame);
        EXPECT_TRUE(view.mesh_lods().pose_reused);
        EXPECT_EQ(layout, view.geometry_rows());
        EXPECT_EQ(stats.mesh_uploads, 0U);
        EXPECT_GT(stats.culling_patch_bytes, 0U);
        view.draw(world.camera, frame);
        auto control = world;
        control.animation_layout.reset();
        fresh.set_capture_world(std::move(control), {&frame, 1});
        fresh.draw(world.camera, frame);
        auto const hits = view.capture_source_hits();
        EXPECT_TRUE(hits == fresh.capture_source_hits());
        EXPECT_TRUE(std::ranges::any_of(hits, [&](auto const& hit) { return hit.entity == row.id; }));
    }
    frame.mesh_page_budget_kib = 1;
    view.set_interactive_world(world, frame);
    EXPECT_FALSE(view.mesh_lods().pose_reused);
    EXPECT_FALSE(view.mesh_lods().paging.fully_resident);
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, AnimatedClusterBounds) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets()), fresh(device, test::shader_assets());
    view.resize(128, 128);
    fresh.resize(128, 128);
    auto               world = scene::geometry_fixture("geo-grid", 16);
    constexpr unsigned mover = 5;
    world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{mover}});
    auto mesh = test::route::panel();
    auto place = [](auto& row, float x) {
        test::set_translation(row, {x, 0, 0});
        row.bounds = test::bounds(row);
    };
    for (auto& row : world.sections) {
        row.mesh = mesh;
        row.material.double_sided = true;
        place(row, 30.F);
    }
    world.bounds = {{-40, -8, -1}, {40, 8, 1}};
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;
    view.set_interactive_world(world, frame);
    view.draw(world.camera, frame);
    // Measure pose reuse only after the asynchronous cluster cook is published.
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (view.mesh_lods().paging.pending_sources && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        view.draw(world.camera, frame);
    }
    ASSERT_EQ(view.mesh_lods().paging.pending_sources, 0U);
    ASSERT_GT(view.mesh_lods().cluster_instances, 0U);
    auto const* layout = view.geometry_rows();
    ASSERT_NE(layout, nullptr);
    for (float x : {0.F, -30.F, .25F, 30.F}) {
        SCOPED_TRACE(x);
        place(world.sections[mover], x);
        auto const stats = view.set_interactive_world(world, frame);
        EXPECT_EQ(view.geometry_rows(), layout);
        auto const& status = view.mesh_lods();
        EXPECT_TRUE(status.pose_reused) << status.paging.fully_resident << " pages " << status.paging.pages << " eligible "
                                        << status.eligible_sections << " pending " << status.paging.pending_sources;
        EXPECT_GT(view.mesh_lods().cluster_instances, 0U);
        EXPECT_GT(stats.culling_patch_bytes, sizeof(CullingBounds));
        EXPECT_EQ(stats.mesh_uploads, 0U);
        view.draw(world.camera, frame);
        auto control = world;
        control.animation_layout.reset();
        fresh.set_capture_world(std::move(control), {&frame, 1});
        fresh.draw(world.camera, frame);
        auto const hits = view.capture_source_hits();
        EXPECT_TRUE(hits == fresh.capture_source_hits());
        EXPECT_EQ(std::ranges::any_of(hits, [&](auto const& hit) { return hit.entity == world.sections[mover].id; }), std::abs(x) < 1.F);
    }
    test::set_scale(world.sections[mover], {2.F, 2.F, 2.F});
    place(world.sections[mover], 0.F);
    view.set_interactive_world(world, frame);
    EXPECT_FALSE(view.mesh_lods().pose_reused);
    view.draw(world.camera, frame);
    world.animation_layout.reset();
    fresh.set_capture_world(world, {&frame, 1});
    fresh.draw(world.camera, frame);
    EXPECT_TRUE(view.capture_source_hits() == fresh.capture_source_hits());
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, IncrementalAnimatedBounds) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets()), fresh(device, test::shader_assets());
    view.resize(256, 256);
    fresh.resize(256, 256);
    constexpr unsigned block = IndirectDrawLayout::instance_block_rows;
    constexpr unsigned mover = block + 127;
    auto               world = scene::geometry_fixture("geo-grid", 8192);
    world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{mover}});
    auto place = [&](unsigned i, float x) {
        auto& row = world.sections[i];
        test::set_translation(row, {x, 0, -.5F});
        row.bounds = test::bounds(row);
    };
    // Initially reject the whole second block. Bringing just its last lane
    // of chunk one into view requires both the parent and its spatial split.
    for (unsigned i = block; i < 2 * block; ++i)
        place(i, 8.F);
    world.bounds.min.x = -9.F;
    world.bounds.max.x = 9.F;
    world.bounds.min.z = -1.F;
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;
    view.set_interactive_world(world, frame);
    view.draw(world.camera, frame);
    ASSERT_TRUE(view.frame_plan().effective.gpu_geometry);
    ASSERT_EQ(view.capture_culling_decisions().counts().final_visible, world.sections.size() - block);
    for (float x : {0.F, -8.F, .25F, 8.F, 0.F}) {
        SCOPED_TRACE(x);
        place(mover, x);
        device.wait_idle();
        SceneUploadStats stats;
        test::run_with_gpu_held(device, [&] {
            view.draw(world.camera, frame, FrameExecution::Queued);
            auto const prior = device.last_submission();
            stats = view.set_interactive_world(world, frame);
            EXPECT_FALSE(device.submission_complete(prior));
        });
        EXPECT_TRUE(view.mesh_lods().pose_reused);
        EXPECT_EQ(stats.culling_patch_bytes, (2U + 2U * (block / 64U)) * sizeof(CullingBounds));
        EXPECT_EQ(stats.mesh_uploads, 0U);
        view.draw(world.camera, frame);
        auto control = world;
        control.animation_layout.reset();
        fresh.set_capture_world(std::move(control), {&frame, 1});
        fresh.draw(world.camera, frame);
        bool const inside = std::abs(x) < 1.F;
        auto const actual = view.capture_culling_decisions();
        auto const expected = fresh.capture_culling_decisions();
        ASSERT_EQ(actual.rows.size(), world.sections.size());
        ASSERT_EQ(actual.rows.size(), expected.rows.size());
        for (unsigned i = 0; i < actual.rows.size(); ++i) {
            ASSERT_EQ(actual.rows[i].source_row, i);
            ASSERT_EQ(actual.rows[i].submitted, expected.rows[i].submitted) << i;
            ASSERT_EQ(actual.rows[i].submitted, i < block || i >= 2 * block || (inside && i == mover)) << i;
        }
        auto const hits = view.capture_source_hits();
        EXPECT_EQ(hits, fresh.capture_source_hits());
        EXPECT_EQ(std::ranges::any_of(hits, [&](auto const& hit) { return hit.entity == world.sections[mover].id; }), inside);
    }
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, RotatingSurfaceHistory) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(256, 256);
    auto world = scene::geometry_fixture("geo-grid", 64);
    world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{0, 1}});
    world.bounds.min.z = -1.F;
    auto frame = geometry_fixture_options(Output::MotionVectors);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;
    auto place = [&](unsigned i, float x) {
        auto& row = world.sections[i];
        test::set_translation(row, {x, 0, -.5F});
        row.bounds = test::bounds(row);
    };
    place(0, -.75F);
    place(1, .75F);
    view.set_interactive_world(world, frame);
    for (unsigned n = 0; n < 2U * graphics::CommandQueue::slot_count; ++n)
        view.draw(world.camera, frame);
    ASSERT_TRUE(view.frame_plan().effective.gpu_geometry);
    for (unsigned i = 0; i < 6; ++i) {
        place(i % 2, (i % 2 ? 1.F : -1.F) * (i / 2 == 1 ? .75F : .35F));
        view.set_interactive_world(world, frame);
        view.draw(world.camera, frame);
        auto const motion = view.capture_linear(frame.output);
        unsigned   moving = 0;
        for (std::size_t p = 0; p < motion.pixels.size(); p += 4) {
            if (motion.pixels[p + 3] > 0.F && std::abs(motion.pixels[p]) > .0001F) {
                ASSERT_EQ((p / 4) % 256 >= 128, i % 2 == 1);
                ++moving;
            }
        }
        ASSERT_GT(moving, 0U);
    }
    // Drain every slot with the pose held. No old displacement may reappear.
    for (unsigned n = 0; n < 2U * graphics::CommandQueue::slot_count; ++n) {
        view.draw(world.camera, frame);
        auto const still = view.capture_linear(frame.output);
        for (std::size_t p = 0; p < still.pixels.size(); p += 4)
            if (still.pixels[p + 3] > 0.F)
                ASSERT_NEAR(still.pixels[p], 0.F, .0001F);
    }
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, QueuedPoseOwnership) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets()), replacement(device, test::shader_assets());
    view.resize(128, 128);
    replacement.resize(128, 128);
    auto world = scene::geometry_fixture("geo-grid", 64);
    world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{35, 17}});
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;
    world.bounds.max.x = 20;
    view.set_interactive_world(world, frame);
    view.draw(world.camera, frame);
    auto const    original = view.capture_source_hits();
    PosePublisher publisher;
    auto          first = publisher.capture(world);
    auto          move = [&](unsigned i) {
        auto& row = world.sections[i];
        test::set_translation(row, {18, 0, 0});
        row.bounds = test::bounds(row);
    };
    move(17);
    auto bad = world;
    bad.sections[35].bounds.min.x = bad.sections[35].bounds.max.x + 1.F;
    EXPECT_THROW(view.publish_interactive(publisher.capture(bad), frame), std::invalid_argument);
    view.draw(world.camera, frame);
    ASSERT_TRUE(original == view.capture_source_hits());
    auto second = publisher.capture(world);
    ASSERT_EQ(second.queued_rows(), 2U);
    // A subsequent layout is independent even if a pending request still
    // references the old static rows. No render view is required at capture.
    world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{35}});
    move(35);
    auto third = publisher.capture(world);
    ASSERT_EQ(third.queued_rows(), 1U);
    publisher = {};
    view.publish_interactive(std::move(second), frame);
    EXPECT_TRUE(view.mesh_lods().pose_reused);
    view.draw(world.camera, frame);
    auto const hits = view.capture_source_hits();
    auto       covered = [&](auto const& image, unsigned i) {
        return std::ranges::any_of(image, [&](auto const& hit) { return hit.entity == world.sections[i].id; });
    };
    ASSERT_TRUE(covered(original, 17));
    ASSERT_FALSE(covered(hits, 17));
    ASSERT_TRUE(covered(hits, 35));
    view.publish_interactive(std::move(third), frame);
    EXPECT_FALSE(view.mesh_lods().pose_reused);
    view.draw(world.camera, frame);
    auto const after = view.capture_source_hits();
    EXPECT_FALSE(covered(after, 17));
    EXPECT_FALSE(covered(after, 35));
    EXPECT_TRUE(covered(after, 10));
    replacement.publish_interactive(std::move(first), frame);
    replacement.draw(world.camera, frame);
    EXPECT_TRUE(original == replacement.capture_source_hits());
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, LogicalReplacementKeepsPhysicalDraws) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(256, 256);
    auto world = scene::geometry_fixture("geo-grid", 64);
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_frustum_culling = true;
    auto publish = [&] {
        auto stats = view.set_interactive_world(world, frame);
        view.draw(world.camera, frame);
        return stats;
    };
    publish();
    auto const initial = view.capture_surface_ids().pixels;
    auto&      row = world.sections.at(32);
    auto const previous = row.id;
    ASSERT_TRUE(std::ranges::contains(initial, previous));
    auto       allocations = [&] { return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::Visibility).allocation_count; };
    auto const before = allocations();
    row.id = 1000001;
    auto const stats = publish();
    EXPECT_EQ(stats.mesh_uploads, 0U);
    EXPECT_EQ(allocations(), before);
    auto expected = initial;
    std::ranges::replace(expected, previous, row.id);
    EXPECT_EQ(view.capture_surface_ids().pixels, expected);
    // A replacement with changed bounds must not retain the old visible draw.
    row.id++;
    row.transform._41 += 100.F;
    row.bounds = test::bounds(row);
    publish();
    EXPECT_FALSE(std::ranges::contains(view.capture_surface_ids().pixels, row.id));
}

TEST(RendererVisibilityPipelineGpu, StructuralTailReusesResidentTables) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(256, 256);
    auto world = scene::geometry_fixture("geo-grid", 16);
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;
    auto verify = [&](unsigned count, unsigned dirty) {
        SCOPED_TRACE(count);
        auto const stats = view.set_interactive_world(world, frame);
        EXPECT_EQ(stats.instance_bytes, dirty * sizeof(InstanceData));
        view.draw(world.camera, frame);
        EXPECT_EQ(view.capture_culling_decisions().counts().final_visible, count);
        Renderer fresh(device, test::shader_assets());
        fresh.resize(256, 256);
        fresh.set_interactive_world(world, frame);
        fresh.draw(world.camera, frame);
        EXPECT_EQ(view.capture_source_hits(), fresh.capture_source_hits());
    };
    verify(16, 16);
    auto tail = world.sections.back();
    world.sections.pop_back();
    verify(15, 0);
    tail.id = 9001;
    world.sections.push_back(tail);
    verify(16, 1);
    world.sections.erase(world.sections.end() - 2);
    verify(15, 1);
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, OneMoverAmongHundredThousand) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(256, 256);
    constexpr unsigned count = 100001;
    constexpr unsigned mover = 32768;
    auto               world = scene::geometry_fixture("geo-grid", count);
    world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{mover}});
    world.bounds.max.x = 9.F;
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;
    view.set_interactive_world(world, frame);
    view.draw(world.camera, frame);
    ASSERT_EQ(view.capture_culling_decisions().counts().final_visible, count);
    auto allocations = [&] { return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::Visibility).allocation_count; };
    for (unsigned i = 0; i < 2U * graphics::CommandQueue::slot_count; ++i)
        view.draw(world.camera, frame);
    auto const    initial = allocations();
    PosePublisher publisher;
    auto const*   layout = view.geometry_rows();
    ASSERT_NE(layout, nullptr);
    ASSERT_EQ(layout->dynamic_slots.size(), 1U);
    ASSERT_EQ(layout->rows(mover).size(), 1U);
    ASSERT_EQ(layout->dynamic_rows.at(layout->dynamic_slots.front()), layout->rows(mover).front());
    using Clock = std::chrono::steady_clock;
    using Microseconds = std::chrono::duration<double, std::micro>;
    bool cold = true;
    for (float x : {8.F, 0.F, 8.F}) {
        auto& row = world.sections[mover];
        test::set_translation(row, {x, 0, 0});
        row.bounds = test::bounds(row);
        auto const start = Clock::now();
        auto       queued = publisher.capture(world);
        auto const captured = Clock::now();
        ASSERT_EQ(queued.queued_rows(), 1U);
        auto const stats = view.publish_interactive(std::move(queued), frame);
        auto const published = Clock::now();
        ASSERT_TRUE(view.mesh_lods().pose_reused);
        EXPECT_EQ(layout, view.geometry_rows());
        EXPECT_EQ(stats.culling_patch_bytes, (2U + 2U * (IndirectDrawLayout::instance_block_rows / 64U)) * sizeof(CullingBounds));
        EXPECT_EQ(stats.instance_bytes, sizeof(InstanceData));
        EXPECT_EQ(stats.transport_rows, 1U);
        EXPECT_EQ(stats.mesh_uploads, 0U);
        EXPECT_EQ(allocations(), initial);
        view.draw(world.camera, frame);
        auto const decisions = view.capture_culling_decisions();
        auto       completed = view.latest_completed_frame();
        ASSERT_TRUE(completed);
        std::cout << "placement_count=" << count << " publisher_cold=" << cold << " capture_us=" << Microseconds(captured - start).count()
                  << " publish_us=" << Microseconds(published - captured).count()
                  << " full_table_bytes=" << sizeof(scene::EvaluatedStaticMeshSection) * count
                  << " queued_bytes=" << sizeof(scene::EvaluatedStaticMeshSection) << " instance_bytes=" << stats.instance_bytes
                  << " bounds_bytes=" << stats.culling_patch_bytes << " surface_bytes=" << completed->workload.surface_upload_bytes << '\n';
        cold = false;
        EXPECT_EQ(completed->workload.surface_upload_bytes, sizeof(GpuSurfaceInstance));
        ASSERT_EQ(decisions.rows.size(), count);
        EXPECT_EQ(decisions.rows[mover].submitted, x == 0.F);
        EXPECT_EQ(decisions.counts().final_visible, count - unsigned(x != 0.F));
    }
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, IncrementalTransportClassification) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(128, 128);
    auto world = scene::geometry_fixture("geo-grid", 64);
    world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{0, 1}});
    auto frame = geometry_fixture_options(Output::Roughness);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;
    bool initial = true;
    for (unsigned mask : {0U, 1U, 3U, 1U, 0U, 2U, 0U}) {
        SCOPED_TRACE(mask);
        world.sections[0].material.diffuse_transmission = (mask & 1) ? .5F : 0.F;
        world.sections[1].material.medium_interface = (mask & 2) != 0;
        auto stats = view.set_interactive_world(world, frame);
        EXPECT_EQ(stats.transport_rows, initial ? 64U : 2U);
        initial = false;
        view.draw(world.camera, frame);
        auto const& a = view.frame_plan().availability;
        EXPECT_EQ(a.has_back_transmission, bool(mask & 1));
        EXPECT_EQ(a.has_medium_interfaces, bool(mask & 2));
        EXPECT_EQ(a.has_complex_path_transport, bool(mask & 2));
        EXPECT_EQ(a.has_thin_path_transport, mask == 1);
    }
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, AnimatedLayerAdmission) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets()), fresh(device, test::shader_assets());
    view.resize(128, 128);
    fresh.resize(128, 128);
    auto world = scene::geometry_fixture("geo-grid", 64);
    world.sections[17].mesh = std::make_shared<assets::MeshAsset>(*world.sections[17].mesh);
    world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{17, 18}});
    auto frame = geometry_fixture_options(Output::Roughness);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;
    for (unsigned mask : {1U, 0U, 2U, 6U, 4U, 0U, 1U, 0U}) {
        SCOPED_TRACE(mask);
        auto& m = world.sections[17].material;
        m.alpha_blend = (mask & 1) != 0;
        m.coat = (mask & 2) ? .5F : 0.F;
        world.sections[18].material.anisotropy = (mask & 4) ? .5F : 0.F;
        view.set_interactive_world(world, frame);
        view.draw(world.camera, frame);
        auto const& a = view.frame_plan().availability;
        EXPECT_EQ(a.has_view_layers, bool(mask & 1));
        EXPECT_EQ(a.needs_extended_material, bool(mask & 6));
        EXPECT_EQ(a.has_unsupported_reflection_lobes, bool(mask & 5));
        ASSERT_TRUE(view.frame_plan().effective.visibility_buffer());
        if (!m.alpha_blend) {
            auto const ids = view.capture_linear(Output::SurfaceId);
            bool       covered = false;
            for (std::size_t p = 0; p < ids.pixels.size(); p += 4)
                covered |= ids.pixels[p] == static_cast<float>(world.sections[17].id);
            ASSERT_TRUE(covered);
        }
        auto full = world;
        full.animation_layout.reset();
        fresh.set_capture_world(std::move(full), {&frame, 1});
        fresh.draw(world.camera, frame);
        EXPECT_TRUE(view.capture_linear(frame.output).pixels == fresh.capture_linear(frame.output).pixels);
    }
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, SparseAnimationMatchesFullMaterialPublication) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets()), control(device, test::shader_assets());
    view.resize(256, 256);
    control.resize(256, 256);
    auto world = scene::geometry_fixture("geo-grid", 256);
    // The second mesh bin moves source 17 to the final physical slot.
    world.sections[17].mesh = std::make_shared<assets::MeshAsset>(*world.sections[17].mesh);
    world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{17, 18, 238}});
    auto frame = geometry_fixture_options(Output::Roughness);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;
    for (auto i : world.animation_layout->dynamic_sections) {
        world.sections[i].material.specular_glossiness = true;
        world.sections[i].material.glossiness = .25F;
    }
    view.set_interactive_world(world, frame);
    view.draw(world.camera, frame);
    auto const  initial = view.capture_linear(frame.output);
    auto const* layout = view.geometry_rows();
    ASSERT_NE(layout, nullptr);
    ASSERT_TRUE(layout->grouped);
    ASSERT_EQ(layout->rows(17).size(), 1U);
    EXPECT_EQ(layout->rows(17).front(), 255U);
    EXPECT_EQ(layout->dynamic_rows, (std::vector<unsigned>{17U, 237U, 255U}));
    for (unsigned pose = 0; pose < 4; ++pose) {
        for (auto i : world.animation_layout->dynamic_sections) {
            auto& row = world.sections[i];
            row.transform._43 = pose % 2 ? .15F : 0.F;
            row.bounds = test::bounds(row);
            row.material.glossiness = pose % 2 ? .75F : .25F;
        }
        auto const stats = view.set_interactive_world(world, frame);
        EXPECT_TRUE(view.mesh_lods().pose_reused);
        EXPECT_EQ(view.geometry_rows(), layout);
        EXPECT_EQ(stats.instance_bytes, pose ? 3U * sizeof(InstanceData) : 0U);
        EXPECT_EQ(stats.mesh_uploads, 0U);
        EXPECT_EQ(stats.texture_uploads, 0U);
        view.draw(world.camera, frame);
        auto full = world;
        full.animation_layout.reset();
        control.set_capture_world(std::move(full), {&frame, 1});
        control.draw(world.camera, frame);
        auto const actual = view.capture_linear(frame.output);
        EXPECT_EQ(actual.pixels, control.capture_linear(frame.output).pixels);
        EXPECT_EQ(view.capture_source_hits(), control.capture_source_hits());
        EXPECT_EQ(actual.pixels == initial.pixels, pose % 2 == 0);
        auto const ids = view.capture_surface_ids();
        for (auto i : world.animation_layout->dynamic_sections) {
            auto const it = std::ranges::find(ids.pixels, world.sections[i].id);
            ASSERT_NE(it, ids.pixels.end());
            EXPECT_NEAR(actual.pixels[4 * (it - ids.pixels.begin())], pose % 2 ? .25F : .75F, .001F);
        }
    }
    // Collapse the second bin. A previous permutation would update the wrong
    // material slots even though the number of placements is unchanged.
    world.sections[17].mesh = world.sections[0].mesh;
    view.set_interactive_world(world, frame);
    view.draw(world.camera, frame);
    ASSERT_NE(view.geometry_rows(), nullptr);
    EXPECT_FALSE(view.mesh_lods().pose_reused);
    EXPECT_EQ(view.geometry_rows()->rows(17).front(), 17U);
    EXPECT_EQ(view.geometry_rows()->dynamic_rows, (std::vector<unsigned>{17U, 18U, 238U}));
    world.animation_layout.reset();
    control.set_capture_world(world, {&frame, 1});
    control.draw(world.camera, frame);
    EXPECT_EQ(view.capture_source_hits(), control.capture_source_hits());
    EXPECT_EQ(view.capture_linear(frame.output).pixels, control.capture_linear(frame.output).pixels);
}

TEST(RendererVisibilityPipelineGpu, PagedMaterialAndTopologyEdits) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(512, 128);
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 32;
    world.camera.orthographic_height_m = 8;
    world.sections.push_back(world.sections.front());
    for (unsigned i = 0; i < 2; ++i) {
        auto& row = world.sections[i];
        row.id = i ? hidden_id : foreground_id;
        row.primitive = 17 + i;
        row.material.base_color = i ? DirectX::XMFLOAT3{0, 1, 0} : DirectX::XMFLOAT3{1, 0, 0};
        test::set_translation(row, {i ? 8.F : -8.F, 0, 0});
        row.bounds = test::bounds(row);
    }
    world.bounds.min.x = world.sections.front().bounds.min.x;
    world.bounds.max.x = world.sections.back().bounds.max.x;
    auto frame = geometry_fixture_options(Output::BaseColor);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = 32768;
    auto publish = [&] {
        auto const stats = view.set_capture_world(world, {&frame, 1});
        view.draw(world.camera, frame);
        EXPECT_TRUE(view.frame_plan().effective.gpu_geometry);
        return stats;
    };
    publish();
    auto const original = view.capture_source_hits();
    ASSERT_EQ(original.size(), 512U * 128U);
    auto const* layout = view.geometry_rows();
    ASSERT_NE(layout, nullptr);
    for (unsigned source : {0U, 1U}) {
        auto slots = layout->rows(source);
        ASSERT_EQ(slots.size(), 8U);
        for (unsigned page = 0; page < slots.size(); ++page)
            EXPECT_EQ(slots[page], 2U * page + source);
    }
    auto check = [&](unsigned channel, bool cube) {
        auto const hits = view.capture_source_hits();
        auto const colors = view.capture_linear(Output::BaseColor);
        ASSERT_EQ(hits.size(), original.size());
        ASSERT_EQ(colors.pixels.size(), hits.size() * 4);
        unsigned left = 0;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            bool const right = i % 512 >= 256;
            if (!right && cube && !hits[i].entity)
                continue;
            if (right || !cube)
                ASSERT_EQ(hits[i], original[i]) << i;
            else
                ASSERT_LT(hits[i].triangle, 12U);
            ASSERT_EQ(hits[i].entity, right ? hidden_id : foreground_id);
            ASSERT_EQ(hits[i].primitive, right ? 18U : 17U);
            for (unsigned c = 0; c < 3; ++c)
                ASSERT_NEAR(colors.pixels[i * 4 + c], c == (right ? 1U : channel) ? 1.F : 0.F, .001F) << i;
            left += !right;
        }
        EXPECT_EQ(left, cube ? 256U : 32768U);
    };
    check(0, false);
    world.sections.front().material.base_color = {0, 0, 1};
    auto const edited = publish();
    EXPECT_EQ(edited.mesh_uploads, 0U);
    EXPECT_EQ(edited.texture_uploads, 0U);
    EXPECT_EQ(edited.instance_bytes, 8U * sizeof(InstanceData));
    check(2, false);
    std::swap(world.sections[0], world.sections[1]);
    EXPECT_EQ(publish().mesh_uploads, 0U);
    check(2, false);
    auto& left = world.sections.back();
    left.material.roughness = .25F;
    left.material.metallic = .75F;
    left.material.emission = {4.F, 2.F, .5F};
    for (auto output : {Output::Roughness, Output::Metallic, Output::Emission}) {
        SCOPED_TRACE(static_cast<int>(output));
        frame.output = output;
        auto const stats = publish();
        EXPECT_EQ(stats.mesh_uploads, 0U);
        EXPECT_EQ(stats.instance_bytes, output == Output::Roughness ? 8U * sizeof(InstanceData) : 0U);
        EXPECT_THROW(static_cast<void>(view.capture_linear(Output::BaseColor)), std::logic_error);
        auto const preview = view.capture_linear(output);
        auto const hits = view.capture_source_hits();
        ASSERT_EQ(hits.size(), original.size());
        ASSERT_EQ(preview.pixels.size(), hits.size() * 4);
        for (std::size_t i = 0; i < hits.size(); ++i) {
            ASSERT_EQ(hits[i], original[i]);
            auto const& material = world.sections[i % 512 < 256 ? 1 : 0].material;
            auto const  value = output == Output::Roughness ? material.roughness : material.metallic;
            auto const  rgb = output == Output::Emission ? material.emission : DirectX::XMFLOAT3{value, value, value};
            ASSERT_NEAR(preview.pixels[i * 4], rgb.x, .001F);
            ASSERT_NEAR(preview.pixels[i * 4 + 1], rgb.y, .001F);
            ASSERT_NEAR(preview.pixels[i * 4 + 2], rgb.z, .001F);
        }
    }
    frame.output = Output::BaseColor;
    auto const prior = left;
    left.mesh = scene::geometry_fixture("geo-cube").sections.front().mesh;
    left.bounds = test::bounds(left);
    left.material.double_sided = true;
    auto const replaced = publish();
    EXPECT_EQ(replaced.mesh_uploads, 1U);
    check(2, true);
    left = prior;
    publish();
    check(2, false);
    EXPECT_EQ(publish().instance_bytes, 0U);
}

TEST(RendererVisibilityPipelineGpu, SourceFacesSurvivePageReordering) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(512, 256);
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    auto& row = world.sections.front();
    row.id = foreground_id;
    row.foliage_owner = hidden_id;
    row.primitive = 17;
    auto frame = geometry_fixture_options(Output::SurfaceId);
    view.set_capture_world(world, {&frame, 1});
    view.draw(world.camera, frame);
    auto const original = view.capture_source_hits();
    ASSERT_EQ(original.size(), 512U * 256U);
    for (auto const& hit : original) {
        ASSERT_EQ(hit.entity, foreground_id);
        ASSERT_EQ(hit.foliage_owner, hidden_id);
        ASSERT_EQ(hit.primitive, 17U);
        ASSERT_LT(hit.triangle, row.mesh->indices.size() / 3);
    }
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;
    frame.output = Output::ClusterHeight;
    for (float error : {.00001F, .5F, .00001F}) {
        frame.static_mesh_lod_error_pixels = error;
        view.set_capture_world(world, {&frame, 1});
        view.draw(world.camera, frame, FrameExecution::Queued);
        ASSERT_EQ(view.mesh_lods().paging.resident, 8U);
        auto const hits = view.capture_source_hits();
        ASSERT_EQ(hits.size(), original.size());
        auto const levels = view.capture_linear(Output::ClusterHeight);
        ASSERT_EQ(levels.pixels.size(), hits.size() * 4);
        unsigned simplified = 0;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            ASSERT_EQ(hits[i].triangle == ~0U, levels.pixels[i * 4 + 2] > 0) << i;
            if (hits[i].triangle == ~0U) {
                ++simplified;
                ASSERT_EQ(hits[i].entity, foreground_id);
                ASSERT_EQ(hits[i].foliage_owner, hidden_id);
                ASSERT_EQ(hits[i].primitive, 17U);
            } else {
                ASSERT_EQ(hits[i], original[i]) << i;
            }
        }
        EXPECT_EQ(simplified > 0, error == .5F);
    }

    // Cross page boundaries with only one refinement funded. Pinned
    // replacements cannot inherit the prior detailed face mapping.
    auto& camera = world.camera;
    camera.orthographic_width_m = 4;
    camera.orthographic_height_m = 2;
    camera.position.x = -6;
    frame.mesh_page_budget_kib = 256;
    frame.output = Output::PageResidency;
    view.set_capture_world(world, {&frame, 1});
    Renderer exact(device, test::shader_assets());
    exact.resize(512, 256);
    auto control = geometry_fixture_options(Output::SurfaceId);
    exact.set_capture_world(world, {&control, 1});
    unsigned patches = 0, matched = 0, coarse = 0;
    for (float x : {-6.F, 0.F, 6.F, 0.F, -6.F}) {
        camera.position.x = x;
        exact.camera_moved();
        exact.draw(camera, control);
        auto const source = exact.capture_source_hits();
        view.camera_moved();
        view.draw(camera, frame);
        patches += view.mesh_lods().paging.preparation.page_patch;
        auto const hits = view.capture_source_hits();
        auto const backing = view.capture_linear(Output::PageResidency);
        ASSERT_EQ(hits.size(), source.size());
        ASSERT_EQ(backing.pixels.size(), hits.size() * 4);
        for (std::size_t i = 0; i < hits.size(); ++i) {
            ASSERT_EQ(hits[i].entity, foreground_id);
            ASSERT_EQ(hits[i].foliage_owner, hidden_id);
            ASSERT_EQ(hits[i].primitive, 17U);
            if (backing.pixels[4 * i] == float(scene::PageResidency::Pinned)) {
                ASSERT_EQ(hits[i].triangle, ~0U);
                ++coarse;
            } else if (hits[i].triangle != ~0U) {
                ASSERT_EQ(hits[i], source[i]) << i;
                ++matched;
            }
        }
    }
    EXPECT_GT(patches, 1U);
    EXPECT_GT(matched, 0U);
    EXPECT_GT(coarse, 0U);
}

TEST(RendererVisibilityPipelineGpu, WinningClusterPreview) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(512, 256);
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    for (float error : {.00001F, .5F}) {
        SCOPED_TRACE(error);
        for (auto output : {Output::ClusterId, Output::ClusterHeight}) {
            auto frame = geometry_fixture_options(output);
            frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
            frame.static_mesh_lod_error_pixels = error;
            frame.mesh_page_budget_kib = 32768;
            view.set_capture_world(world, {&frame, 1});
            view.draw(world.camera, frame);
            ASSERT_TRUE(view.frame_plan().effective.gpu_geometry);
            ASSERT_EQ(view.mesh_lods().paging.resident, 8U);
            ASSERT_FALSE(view.frame_plan().executes(Stage::Surface));
            auto const                                decisions = view.capture_culling_decisions();
            std::vector<std::vector<CullingDecision>> rows(8);
            for (auto const& d : decisions.rows) {
                ASSERT_LT(d.source_row, rows.size());
                rows[d.source_row].push_back(d);
            }
            auto const raw = view.capture_linear(Output::VisibilityRow);
            auto const clusters = view.capture_linear(output);
            auto const display = view.capture();
            ASSERT_EQ(clusters.pixels.size(), display.size());
            ASSERT_EQ(raw.pixels.size(), display.size());
            unsigned parents = 0;
            for (std::size_t i = 0; i < display.size(); i += 4) {
                auto const row = static_cast<unsigned>(clusters.pixels[i]);
                auto const cluster = static_cast<unsigned>(clusters.pixels[i + 1]);
                auto const height = static_cast<unsigned>(clusters.pixels[i + 2]);
                ASSERT_EQ(raw.pixels[i], float(row));
                ASSERT_GT(row, 0U);
                ASSERT_LE(row, rows.size());
                ASSERT_GT(cluster, 0U);
                ASSERT_LE(cluster, rows[row - 1].size());
                auto const& command = rows[row - 1][cluster - 1];
                ASSERT_TRUE(command.submitted);
                unsigned const index = 3U * static_cast<unsigned>(raw.pixels[i + 1]);
                ASSERT_GE(index, command.first_index);
                ASSERT_LT(index, command.first_index + command.index_count);
                parents += height != 0;
                if (output == Output::ClusterHeight) {
                    ASSERT_EQ(display[i], height ? 255 : 0);
                    ASSERT_NEAR(float(display[i + 1]), height == 0 ? 255.F : height == 1 ? 191.F : 0.F, 1.F);
                    ASSERT_EQ(display[i + 2], 0);
                } else {
                    ASSERT_GE(display[i], 45);
                    ASSERT_GE(display[i + 1], 45);
                    ASSERT_GE(display[i + 2], 45);
                }
            }
            std::cout << "hierarchy error_px=" << error << " parent_pixels=" << parents << '\n';
            if (error < .001F)
                EXPECT_EQ(parents, 0U);
            else
                EXPECT_GT(parents, 0U);
        }
    }
}

TEST(RendererVisibilityPipelineGpu, MovingChartSeam) {
    using namespace renderer;
    graphics::Device     device(test::validation());
    constexpr std::array travel{-6.F, -3.F, -1.F, 0.F, 1.F, 3.F, 6.F, 3.F, 1.F, 0.F, -1.F, -3.F, -6.F};
    for (auto output : {Output::Uv0, Output::Tangent, Output::PageResidency}) {
        SCOPED_TRACE(static_cast<int>(output));
        Renderer view(device, test::shader_assets());
        view.resize(512, 256);
        auto  world = scene::geometry_fixture("geo-seam");
        auto& camera = world.camera;
        camera.projection_kind = scene::CameraProjection::Orthographic;
        camera.orthographic_width_m = 4;
        camera.orthographic_height_m = 2;
        camera.position.x = travel.front();
        auto frame = geometry_fixture_options(output);
        frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
        frame.static_mesh_lod_error_pixels = .5F;
        frame.mesh_page_budget_kib = 256;
        view.set_capture_world(world, {&frame, 1});
        std::vector<std::size_t> replacements;
        unsigned                 crossings = 0;
        for (std::size_t pose = 0; pose < travel.size(); ++pose) {
            auto const position = travel[pose];
            SCOPED_TRACE(position);
            camera.position.x = position;
            view.camera_moved();
            for (unsigned hold = 0; hold < 2; ++hold) {
                view.draw(camera, frame);
                ASSERT_TRUE(view.frame_plan().effective.gpu_geometry);
                auto const& pages = view.mesh_lods().paging;
                ASSERT_GT(pages.resident, 0U);
                ASSERT_LT(pages.resident, pages.pages);
                ASSERT_LE(pages.resident_bytes, 256U * 1024U);
                std::cout << "chart x=" << position << " hold=" << hold << " loads=" << pages.loads << " staging=" << pages.staging_bytes
                          << " resident=" << pages.resident << "/" << pages.pages << '\n';
                auto const uploads = view.mesh_page_uploads();
                ASSERT_EQ(uploads.size(), pages.uploads);
                if (hold) {
                    EXPECT_EQ(pages.staging_bytes, 0U);
                    EXPECT_TRUE(uploads.empty());
                } else if (pose > 0 && pages.loads && pages.staging_bytes) {
                    // Initial staging includes the pinned fallback. With one
                    // detail slot each subsequent load replaces its owner.
                    ASSERT_EQ(pages.resident, 1U);
                    ASSERT_EQ(uploads.size(), 1U);
                    auto const group = uploads.front().group;
                    if (!replacements.empty())
                        EXPECT_NE(group, replacements.back());
                    replacements.push_back(group);
                    std::cout << "chart replacement group=" << group << '\n';
                    crossings += std::abs(position) < 2.F;
                }
                if (output == Output::PageResidency) {
                    if (!replacements.empty()) {
                        auto const hits = view.capture_linear(output);
                        auto const preview = view.capture();
                        for (std::size_t i = 0; i < hits.pixels.size(); i += 4) {
                            bool const detail = hits.pixels[i + 1] == float(replacements.back() + 1);
                            ASSERT_EQ(hits.pixels[i], detail ? 2.F : 1.F)
                                << "page " << hits.pixels[i + 1] << " loaded group " << replacements.back();
                            ASSERT_EQ(preview[i], detail ? 0 : 255);
                        }
                    }
                } else {
                    ASSERT_NO_FATAL_FAILURE(check_chart(view, output, camera));
                }
            }
        }
        EXPECT_GE(replacements.size(), 2U);
        EXPECT_GT(crossings, 0U);
    }
}

TEST(RendererVisibilityPipelineGpu, MirroredChartSeam) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    auto             world = scene::geometry_fixture("geo-seam");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    constexpr unsigned w = 512, h = 256;
    view.resize(w, h);
    for (float error : {0.F, .5F, .00001F}) {
        SCOPED_TRACE(error);
        for (auto output : {Output::Uv0, Output::Tangent}) {
            auto frame = geometry_fixture_options(output);
            frame.static_mesh_lod_error_pixels = error;
            frame.gpu_geometry = frame.mesh_cluster_culling = error > 0;
            frame.mesh_page_budget_kib = error > 0 ? 32768U : 0U;
            view.set_capture_world(world, {&frame, 1});
            view.draw(world.camera, frame);
            if (error > 0) {
                ASSERT_TRUE(view.frame_plan().effective.gpu_geometry);
                ASSERT_GT(view.mesh_lods().paging.resident, 1U);
            }
            ASSERT_NO_FATAL_FAILURE(check_chart(view, output, world.camera));
        }
    }
}

TEST(RendererVisibilityPipelineGpu, ScalarDiagnosticCapture) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -3};
    world.sections = {test::section(1), test::section(2)};
    test::set_scale(world.sections[1], {5.F, .1F, 5.F});
    test::set_translation(world.sections[1], {0, -.55F, 0});
    test::publish(view, world, false);
    EXPECT_THROW((void)view.capture_linear(Output::ShadowMap), std::logic_error);
    FrameOptions frame;
    frame.technique = Technique::Hard;
    for (auto output : {Output::ShadowMap, Output::Visibility, Output::Occlusion}) {
        SCOPED_TRACE(static_cast<int>(output));
        frame.output = output;
        view.draw(world.camera, frame);
        auto const raw = view.capture_linear(output);
        auto const display = view.capture();
        bool const shadow = output == Output::ShadowMap;
        ASSERT_EQ(raw.width, shadow ? frame_layout::shadow_size : width);
        ASSERT_EQ(raw.height, shadow ? frame_layout::shadow_size : height);
        ASSERT_EQ(raw.pixels.size(), raw.width * raw.height * 4U);
        ASSERT_EQ(display.size(), width * height * 4U);
        bool fractional_depth = false;
        for (std::size_t i = 0; i < raw.pixels.size(); i += 4U) {
            auto const value = raw.pixels[i];
            if (!(value >= 0.F && value <= 1.F && value == raw.pixels[i + 1] && value == raw.pixels[i + 2] && raw.pixels[i + 3] == 1.F))
                FAIL() << "Invalid normalized scalar at pixel " << i / 4U;
            bool const between_bytes = std::abs(value * 255.F - std::round(value * 255.F)) > .0001F;
            if (!shadow && between_bytes)
                FAIL() << "Visibility mask lost R8 normalization at pixel " << i / 4U;
            fractional_depth |= between_bytes;
        }
        EXPECT_EQ(fractional_depth, shadow);
        // The map preview is centered in a square. Compare sample centers
        // away from exact point-filter ties, never the surrounding bars.
        auto const span = shadow ? height : width;
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < span; ++x) {
                if (shadow && (x == span / 2 || y == height / 2))
                    continue;
                auto const sx = (2 * x + 1) * raw.width / (2 * span);
                auto const sy = (2 * y + 1) * raw.height / (2 * height);
                auto const pixel = 4U * (y * width + x + (width - span) / 2);
                auto const expected = std::lround(255.F * raw.pixels[4U * (sy * raw.width + sx)]);
                if (std::abs(static_cast<long>(display[pixel]) - expected) > (shadow ? 1 : 0) || display[pixel] != display[pixel + 1] ||
                    display[pixel] != display[pixel + 2])
                    FAIL() << "Scalar preview differs from raw at " << x << ", " << y;
            }
        }
        if (shadow) {
            view.draw(world.camera, frame);
            ASSERT_TRUE(includes(view.frame_plan().published, FrameProduct::DirectionalShadow));
            EXPECT_TRUE(raw.pixels == view.capture_linear(output).pixels);
        }
    }
    frame.output = Output::Visibility;
    frame.technique = Technique::Off;
    view.draw(world.camera, frame);
    auto const open = view.capture_linear(Output::Visibility);
    EXPECT_TRUE(std::ranges::all_of(open.pixels, [](float x) { return x == 1.F; }));
    EXPECT_THROW((void)view.capture_linear(Output::ShadowMap), std::logic_error);
    EXPECT_THROW((void)view.capture_linear(Output::Occlusion), std::logic_error);
    view.resize(width + 2, height);
    EXPECT_THROW((void)view.capture_linear(Output::Visibility), std::logic_error);
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, GeometryAttributeCapture) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    auto             world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    constexpr unsigned w = 512, h = 256;
    view.resize(w, h);
    for (bool gpu_geometry : {false, true}) {
        SCOPED_TRACE(gpu_geometry);
        for (auto output : attribute_outputs) {
            SCOPED_TRACE(static_cast<int>(output));
            auto options = geometry_fixture_options(output);
            if (gpu_geometry) {
                options.gpu_geometry = options.mesh_cluster_culling = true;
                options.mesh_page_budget_kib = 32768U;
                options.static_mesh_lod_error_pixels = .00001F;
            }
            view.set_capture_world(world, {&options, 1});
            EXPECT_THROW((void)view.capture_linear(Output::Depth), std::logic_error);
            view.draw(world.camera, options);
            ASSERT_FALSE(view.frame_plan().executes(Stage::Lighting));
            ASSERT_TRUE(view.frame_plan().effective.visibility_buffer());
            if (gpu_geometry) {
                ASSERT_TRUE(view.frame_plan().effective.gpu_geometry);
                ASSERT_GT(view.mesh_lods().paging.resident, 1U);
            }
            auto const image = view.capture_linear(output);
            ASSERT_EQ(image.width, w);
            ASSERT_EQ(image.height, h);
            ASSERT_EQ(image.pixels.size(), w * h * 4U);
            auto const preview = view.capture();
            ASSERT_EQ(preview.size(), w * h * 4U);
            // Orthographic XY maps directly to the continuous relief function.
            // Bound interpolation over the 128x128 lattice plus FP16 storage.
            float worst = 0, display_error = 0;
            for (unsigned y = 0; y < h; ++y)
                for (unsigned x = 0; x < w; ++x) {
                    float const                u = (float(x) + .5F) / w, v = 1.F - (float(y) + .5F) / h;
                    float const                dx = .06F * std::cos(12 * u) * std::cos(16 * v);
                    float const                dy = -.16F * std::sin(12 * u) * std::sin(16 * v);
                    float const                n = 1.F / std::sqrt(1 + dx * dx + dy * dy), t = 1.F / std::sqrt(1 + dx * dx);
                    std::array<float, 3> const expected = output == Output::Uv0            ? std::array{u, v, 0.F}
                                                          : output == Output::VertexNormal ? std::array{dx * n, dy * n, -n}
                                                                                           : std::array{t, 0.F, dx * t};
                    for (unsigned c = 0; c < 3; ++c) {
                        float const actual = image.pixels[(y * w + x) * 4 + c];
                        if (!std::isfinite(actual))
                            FAIL() << "Nonfinite attribute";
                        worst = std::max(worst, std::abs(actual - expected[c]));
                        float const display = output == Output::Uv0 ? expected[c] : .5F + .5F * expected[c];
                        display_error = std::max(display_error, std::abs(float(preview[(y * w + x) * 4 + c]) / 255.F - display));
                    }
                }
            EXPECT_LT(display_error, .006F);
            EXPECT_LT(worst, output == Output::Uv0 ? .0006F : .002F);
            EXPECT_THROW((void)view.capture_linear(output == Output::Uv0 ? Output::Tangent : Output::Uv0), std::logic_error);
        }
    }
    view.resize(w / 2, h / 2);
    EXPECT_THROW((void)view.capture_linear(Output::Tangent), std::logic_error);
    auto ids = geometry_fixture_options(Output::SurfaceId);
    world.sections[0].id = 1U << 24;
    view.set_interactive_world(world, ids);
    view.draw(world.camera, ids);
    EXPECT_EQ(view.capture_linear(Output::SurfaceId).pixels.at(0), 16777216.F);
    ++world.sections[0].id;
    view.set_interactive_world(world, ids);
    EXPECT_THROW((void)view.capture_linear(Output::SurfaceId), std::logic_error);
    view.draw(world.camera, ids);
    EXPECT_THROW((void)view.capture_linear(Output::SurfaceId), std::overflow_error);
}

TEST(RendererVisibilityPipelineGpu, MaterialResolveComparison) {
    using namespace renderer;
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency() || !graphics::graphics_diagnostics_options().gpu_timestamps)
        GTEST_SKIP() << "Direct queue GPU timestamps unavailable.";
    Renderer   view(device, test::shader_assets());
    auto const level = scene::open_scene(test::lab_level("Cornell.tscene"));
    auto const room = scene::extract_render_world(level.document, level.assets);
    view.resize(1280, 720);
    test::publish(view, room, false);
    FrameOptions frame;
    frame.technique = Technique::Off;
    frame.ambient_occlusion = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.split_material_resolve = true;
    device.set_optional_resources_enabled(false);
    view.draw(room.camera, frame);
    EXPECT_FALSE(view.frame_plan().effective.split_material_resolve);
    EXPECT_TRUE(view.frame_plan().requested.split_material_resolve);
    EXPECT_FALSE(view.frame_plan().availability.split_material_supported);
    auto const control = view.capture_linear();
    auto const ids = view.capture_surface_ids();
    EXPECT_FALSE(view.frame_plan().executes(Stage::Surface));
    EXPECT_THROW((void)view.capture_linear(Output::Normals), std::logic_error);
    EXPECT_THROW((void)view.capture_linear(Output::MotionVectors), std::logic_error);
    device.set_optional_resources_enabled(true);
    for (bool split : {false, true}) {
        frame.split_material_resolve = split;
        std::array<double, 36> elapsed{}, material{}, lighting{};
        for (unsigned i = 0; i < 12 + elapsed.size(); ++i) {
            view.draw(room.camera, frame);
            auto const completed = view.latest_completed_frame();
            ASSERT_TRUE(completed && completed->frame_id == view.last_recorded_frame_id());
            auto const& plan = completed->plan;
            ASSERT_TRUE(plan.available());
            ASSERT_EQ(plan.primary.effective, FrameProvider::HardwareRaster);
            ASSERT_TRUE(plan.effective.visibility_buffer());
            if (split && !plan.availability.split_material_supported)
                GTEST_SKIP() << "Insufficient full-precision trial storage.";
            ASSERT_EQ(plan.executes(Stage::MaterialResolve), frame.split_material_resolve);
            ASSERT_FALSE(plan.executes(Stage::Surface));
            if (i >= 12) {
                auto const cost = test::frame_cost(*completed);
                elapsed[i - 12] = cost.total_ms;
                material[i - 12] = cost.pass_ms[static_cast<unsigned>(Stage::MaterialResolve)];
                lighting[i - 12] = cost.pass_ms[static_cast<unsigned>(Stage::Lighting)];
            }
        }
        EXPECT_TRUE(view.capture_surface_ids().pixels == ids.pixels);
        auto const image = view.capture_linear();
        double     error = 0, energy = 0;
        ASSERT_EQ(image.pixels.size(), control.pixels.size());
        for (std::size_t i = 0; i < control.pixels.size(); ++i) {
            if (i % 4 == 3)
                continue;
            auto const delta = double(image.pixels[i]) - control.pixels[i];
            error += delta * delta;
            energy += double(control.pixels[i]) * control.pixels[i];
        }
        ASSERT_GT(energy, 0.);
        EXPECT_TRUE(std::isfinite(error));
        test::require_close_images(
            image, control, 3, [](float, float expected) { return 2.e-6F * std::max(1.F, std::abs(expected)); },
            "Fused and split visibility lighting");
        std::cout << "Cornell 1280x720 " << (split ? "split" : "fused") << " gpu_p50_ms=" << test::percentile(elapsed, .5)
                  << " gpu_p95_ms=" << test::percentile(elapsed, .95) << " relative_rgb_rmse=" << std::sqrt(error / energy)
                  << " material_ms=" << (split ? test::percentile(material, .5) : 0.) << " lighting_ms=" << test::percentile(lighting, .5)
                  << '\n';
    }
}

TEST(RendererVisibilityPipelineGpu, CompactMaterialAdmission) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.sections = {test::section(foreground_id)};
    test::set_scale(world.sections.front(), {4, 4, .25F});
    world.sections.reserve(2);
    auto&        material = world.sections.front().material;
    FrameOptions frame;
    frame.technique = Technique::Off;
    frame.ambient_occlusion = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    for (unsigned variant = 0; variant < 4; ++variant) {
        SCOPED_TRACE(variant);
        material.specular_glossiness = variant == 1;
        material.coat = variant == 2 ? .5F : 0.F;
        material.unlit = variant == 3;
        // An off-camera coated row forces the complete BSDF without changing visible pixels.
        auto other = test::section(hidden_id);
        other.material.coat = 1.F;
        test::set_translation(other, {100, 0, 0});
        world.sections.push_back(other);
        test::publish(view, world, false);
        frame.split_material_resolve = false;
        view.draw(world.camera, frame);
        ASSERT_FALSE(view.frame_plan().compact_material);
        auto const control = view.capture_linear();
        world.sections.pop_back();
        test::publish(view, world, false);
        view.draw(world.camera, frame);
        ASSERT_EQ(view.frame_plan().compact_material, variant != 2);
        test::require_close_images(
            view.capture_linear(), control, 3, [](float, float expected) { return 2.e-6F * std::max(1.F, std::abs(expected)); },
            "General and compact fused lighting");
        frame.split_material_resolve = true;
        view.draw(world.camera, frame);
        auto const& plan = view.frame_plan();
        ASSERT_TRUE(plan.requested.split_material_resolve);
        ASSERT_EQ(plan.executes(Stage::MaterialResolve), variant != 2);
        auto const reasons = plan.fallback_reasons();
        EXPECT_EQ(std::ranges::find(reasons, FrameFallback::SplitMaterialLayoutUnavailable) != reasons.end(), variant == 2);
        test::require_close_images(
            view.capture_linear(), control, 3, [](float, float expected) { return 2.e-6F * std::max(1.F, std::abs(expected)); },
            "Odd-sized split and fused lighting");
    }
}
