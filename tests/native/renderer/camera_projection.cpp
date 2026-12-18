#include "tests/support/primary_cases.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/platform/pfm_image.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/scene/components.h"

#include <array>
#include <cmath>
#include <format>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
using namespace DirectX;
using Rgb = std::array<float, 3>;
constexpr unsigned                width = 65, height = 49;
constexpr Rgb                     background{.03125F, .0625F, .125F};
constexpr std::array<Rgb, 4>      colors{{{.5F, .0625F, .03125F}, {.0625F, .5F, .03125F}, {.03125F, .125F, .5F}, {.5F, .25F, .03125F}}};
constexpr std::array<XMFLOAT3, 4> centers{{{-.85F, .65F, 0}, {.85F, .65F, 0}, {-.85F, -.65F, 0}, {.85F, -.65F, 0}}};

using tajs::test::require;

void rgb(core::LinearImage const& image, std::size_t pixel, Rgb expected, std::string const& label, bool retained_primary = false) {
    for (unsigned channel = 0; channel < 3; ++channel) {
        auto const actual = image.pixels[pixel * 4 + channel];
        // Shared primary stores interpolated unit vertex modulation in FP16.
        // A float barycentric sum just below one truncates to its predecessor,
        // 1 - 2^-11; load_primary multiplies that retained value into base color.
        // Bound exactly this storage interval, with only float arithmetic slack.
        float const lower = expected[channel] * (retained_primary ? 1.F - 0x1p-11F : 1.F);
        float const slack = retained_primary ? 8.F * std::numeric_limits<float>::epsilon() : .0002F;
        require(std::isfinite(actual) && actual >= lower - slack && actual <= expected[channel] + slack,
                std::format("{}: channel {} is {}, expected [{}, {}] with arithmetic slack {}.", label, channel, actual, lower,
                            expected[channel], slack));
    }
}

std::shared_ptr<std::vector<std::uint8_t> const> environment(bool hemispheres) {
    core::LinearImage image{.width = 32, .height = 16, .pixels = std::vector<float>(32 * 16 * 4, 1.F)};
    for (unsigned y = 0; y < image.height; ++y) {
        auto const color = hemispheres ? (y < image.height / 2 ? Rgb{1, 0, 0} : Rgb{0, 0, 1}) : background;
        for (unsigned x = 0; x < image.width; ++x)
            for (unsigned channel = 0; channel < 3; ++channel)
                image.pixels[(y * image.width + x) * 4 + channel] = color[channel];
    }
    // Preserve these analytic texels exactly. RGBE reconstructs mantissa-bin
    // midpoints, including nonzero values in the red/blue sky's zero channels.
    return std::make_shared<std::vector<std::uint8_t> const>(platform::encode_pfm(image));
}

std::shared_ptr<assets::MeshAsset const> plane(bool front) {
    auto        mesh = std::make_shared<assets::MeshAsset>();
    float const normal = front ? -1.F : 1.F;
    mesh->vertices = {{.position = {-.33F, -.33F, 0}, .normal = {0, 0, normal}, .uv = {0, 0}, .tangent = {1, 0, 0, normal}},
                      {.position = {.33F, -.33F, 0}, .normal = {0, 0, normal}, .uv = {1, 0}, .tangent = {1, 0, 0, normal}},
                      {.position = {.33F, .33F, 0}, .normal = {0, 0, normal}, .uv = {1, 1}, .tangent = {1, 0, 0, normal}},
                      {.position = {-.33F, .33F, 0}, .normal = {0, 0, normal}, .uv = {0, 1}, .tangent = {1, 0, 0, normal}}};
    mesh->indices = front ? std::vector<std::uint32_t>{0, 2, 1, 0, 3, 2} : std::vector<std::uint32_t>{0, 1, 2, 0, 2, 3};
    mesh->min = {-.33F, -.33F, 0};
    mesh->max = {.33F, .33F, 0};
    return mesh;
}

scene::RenderWorldSnapshot geometry_world() {
    auto world = test::world();
    world.camera.position = {0, 0, -4};
    world.lights.front().properties.intensity = 0;
    world.environment.encoded = environment(false);
    auto normal = std::make_shared<assets::ImageAsset>();
    normal->encoded = platform::encode_pfm({.width = 1, .height = 1, .pixels = {.5F, .75F, 1.F, 1.F}});
    for (unsigned index = 0; index < centers.size(); ++index) {
        auto section = test::section(index + 1);
        section.mesh = plane(index == 0 || index == 2);
        section.authored_outward_normals = false;
        section.material.unlit = true;
        section.material.base_color = {colors[index][0], colors[index][1], colors[index][2]};
        section.material.double_sided = index == 3;
        if (index == 0) {
            section.material.normal_texture.image = normal;
            section.material.normal_texture.color_space = assets::TextureColorSpace::Linear;
        }
        test::set_translation(section, centers[index]);
        world.sections.push_back(std::move(section));
    }
    return world;
}

std::size_t pixel_for(scene::Camera const& camera, XMFLOAT3 point) {
    XMFLOAT3 view{};
    XMStoreFloat3(&view, XMVector3TransformCoord(XMLoadFloat3(&point), camera.view()));
    bool const  orthographic = camera.projection_kind == scene::CameraProjection::Orthographic;
    float const half_height =
        orthographic ? camera.orthographic_height_m * .5F : view.z * std::tan(XMConvertToRadians(camera.vertical_fov_degrees * .5F));
    float const    half_width = orthographic ? camera.orthographic_width_m * .5F : half_height * float(width) / float(height);
    float const    image_y = (camera.reflected_y ? -view.y : view.y) / half_height;
    unsigned const x = static_cast<unsigned>((.5F + .5F * view.x / half_width) * width);
    unsigned const y = static_cast<unsigned>((.5F - .5F * image_y) * height);
    require(x < width && y < height, "The independent camera fixture point must be inside the film.");
    return static_cast<std::size_t>(y) * width + x;
}

constexpr unsigned primary_count = static_cast<unsigned>(tajs::test::primary_cases.size());
constexpr unsigned reference_route = primary_count * 2U;
renderer::FrameOptions options(unsigned provider) {
    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    tajs::test::primary_cases[provider % primary_count].apply(frame);
    frame.path_transport = provider >= primary_count && provider < reference_route;
    frame.output = provider == reference_route ? renderer::Output::PathReference : renderer::Output::Lighting;
    frame.gpu_occlusion_culling = frame.visibility_buffer();
    frame.reference_samples = frame.reference_bounces = 1;
    frame.reference_samples_per_frame = 1.F;
    return frame;
}

void geometry(renderer::Renderer& viewer) {
    auto world = geometry_world();
    static_cast<void>(test::publish(viewer, world, true));
    auto const check = [&](unsigned provider, bool back) {
        auto       frame = options(provider);
        bool const surfaces = frame.output != renderer::Output::PathReference && !(frame.path_transport && frame.software_primary());
        frame.capture_guides = surfaces && !back;
        auto const label = std::format("Camera provider {}, projection {}, reflected {}, back {}", provider,
                                       unsigned(world.camera.projection_kind), world.camera.reflected_y, back);
        viewer.reset_surface_history();
        viewer.draw(world.camera, frame);
        auto const radiance = viewer.capture_linear(frame.output);
        for (float value : radiance.pixels)
            require(std::isfinite(value), label + " produced nonfinite radiance.");
        for (unsigned index = 0; index < centers.size(); ++index) {
            bool const visible = index == 3 || ((index == 0 || index == 2) != back);
            rgb(radiance, pixel_for(world.camera, centers[index]), visible ? colors[index] : background, label,
                visible && frame.path_transport);
        }
        if (surfaces) {
            auto const ids = viewer.capture_surface_ids();
            for (unsigned index = 0; index < centers.size(); ++index) {
                bool const visible = index == 3 || ((index == 0 || index == 2) != back);
                require(ids.pixels[pixel_for(world.camera, centers[index])] == (visible ? index + 1U : 0U),
                        label + " changed single-sided coverage or durable identity.");
            }
            if (!back) {
                auto const normals = viewer.capture_linear(renderer::Output::Normals);
                auto const offset = pixel_for(world.camera, centers[0]) * 4;
                Rgb const  expected{0.F, 1.F / std::sqrt(5.F), -2.F / std::sqrt(5.F)};
                for (unsigned channel = 0; channel < 3; ++channel)
                    require(std::abs(normals.pixels[offset + channel] - expected[channel]) < .0015F,
                            label + " changed the authored tangent frame while correcting camera winding.");
            }
        }
    };
    for (unsigned projection = 0; projection < 3; ++projection) {
        world.camera.projection_kind = projection == 2 ? scene::CameraProjection::Orthographic : scene::CameraProjection::Perspective;
        world.camera.far_distance_m = projection == 1 ? 0.F : 100.F;
        world.camera.orthographic_width_m = 6;
        world.camera.orthographic_height_m = 4;
        for (bool reflected : {false, true}) {
            world.camera.reflected_y = reflected;
            for (unsigned provider = 0; provider <= reference_route; ++provider)
                check(provider, false);
        }
    }
    world.camera.projection_kind = scene::CameraProjection::Perspective;
    world.camera.position.z = 4;
    world.camera.yaw = std::numbers::pi_v<float>;
    for (bool reflected : {false, true}) {
        world.camera.reflected_y = reflected;
        for (unsigned provider : {0U, 1U, reference_route})
            check(provider, true);
    }
    std::cout
        << "Camera geometry: finite/infinite/orthographic, both parities, both primary methods with composable and path transport, Path Reference, front/back coverage and tangent normals passed.\n";
}

void sky(renderer::Renderer& viewer) {
    auto world = test::world();
    world.lights.front().properties.intensity = 0;
    world.environment.encoded = environment(true);
    world.camera.position = {1'000'000.F, -2'000'000.F, 3'000'000.F};
    static_cast<void>(test::publish(viewer, world, true));
    for (unsigned projection = 0; projection < 3; ++projection) {
        bool const orthographic = projection == 2;
        world.camera.projection_kind = orthographic ? scene::CameraProjection::Orthographic : scene::CameraProjection::Perspective;
        world.camera.far_distance_m = projection == 1 ? 0.F : 100.F;
        world.camera.pitch = orthographic ? .2F : 0.F;
        for (bool reflected : {false, true}) {
            world.camera.reflected_y = reflected;
            for (unsigned provider : {0U, reference_route}) {
                auto const frame = options(provider);
                viewer.reset_surface_history();
                viewer.draw(world.camera, frame);
                auto const image = viewer.capture_linear(frame.output);
                auto const label = std::format("Sky projection {}, reflected {}, provider {}", projection, reflected, provider);
                for (float value : image.pixels)
                    require(std::isfinite(value), label + " must avoid infinite-far and large-origin reconstruction singularities.");
                if (orthographic) {
                    for (std::size_t pixel = 0; pixel < image.width * image.height; ++pixel)
                        rgb(image, pixel, {1, 0, 0}, label + " must use parallel camera rays");
                } else {
                    rgb(image, (height / 4) * width + width / 2, reflected ? Rgb{0, 0, 1} : Rgb{1, 0, 0}, label);
                    rgb(image, (height * 3 / 4) * width + width / 2, reflected ? Rgb{1, 0, 0} : Rgb{0, 0, 1}, label);
                }
            }
        }
    }
    std::cout << "Camera sky: finite/infinite/reflected perspective and parallel orthographic rays at a large world origin passed.\n";
}

void history(graphics::Device& device) {
    using namespace renderer::frame_layout;
    graphics::DescriptorHeap rtvs(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, temporal_target_rtv + 4U,
                                  D3D12_DESCRIPTOR_HEAP_FLAG_NONE, L"Camera history RTVs");
    graphics::DescriptorHeap srvs(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, temporal_depth_srv + 2U,
                                  D3D12_DESCRIPTOR_HEAP_FLAG_NONE, L"Camera history SRVs");
    renderer::ViewHistory    state(device, rtvs, srvs);
    state.resize(8, 8);
    scene::Camera          camera;
    renderer::FrameOptions frame;
    XMFLOAT4X4             matrix{};
    auto const             begin = [&] {
        auto const projection = camera.projection(1.F);
        XMStoreFloat4x4(&matrix, camera.view() * projection);
        return state.begin_temporal(camera.view(), projection, camera, frame);
    };
    static_cast<void>(begin());
    state.finish_frame(matrix, frame, {}, true);
    static_cast<void>(begin());
    require(state.temporal_valid(), "A stable camera must retain temporal history.");
    auto const change_projection = [&] {
        state.finish_frame(matrix, frame, {}, true);
        static_cast<void>(begin());
        require(!state.temporal_valid(), "A changed projection must reject temporal samples from the previous lens.");
    };
    camera.vertical_fov_degrees += 5.F;
    change_projection();
    camera.aspect_ratio = 2.F;
    change_projection();
    camera.projection_kind = scene::CameraProjection::Orthographic;
    change_projection();
    camera.orthographic_width_m += .25F;
    change_projection();
    camera.orthographic_height_m += .25F;
    change_projection();
    state.finish_frame(matrix, frame, {}, true);
    camera.vertical_fov_degrees += 1.F;
    camera.position.x += .01F;
    static_cast<void>(begin());
    require(state.temporal_valid(), "Camera motion and inactive perspective settings must preserve orthographic history.");
    camera.projection_kind = scene::CameraProjection::Perspective;
    change_projection();
    state.finish_frame(matrix, frame, {}, true);
    camera.reflected_y = true;
    static_cast<void>(begin());
    require(!state.temporal_valid(), "Changing film reflection must invalidate TAA history before reconstruction.");
    state.begin_path(matrix, camera, {.reference_bounces = 1});
    state.finish_frame(matrix, frame,
                       state.schedule_path({.reference_samples = 2, .reference_bounces = 1, .reference_samples_per_frame = 2}), false);
    state.begin_path(matrix, camera, {.reference_bounces = 1});
    require(state.path_samples() == 2, "A stable reflected camera must retain path accumulation.");
    camera.reflected_y = false;
    XMStoreFloat4x4(&matrix, camera.view() * camera.projection(1.F));
    state.begin_path(matrix, camera, {.reference_bounces = 1});
    require(state.path_samples() == 0, "Changing film reflection must reset path accumulation without geometry publication.");
    camera.reflected_y = true;
    camera.yaw = .3F;
    camera.pitch = .2F;
    camera.roll = .4F;
    auto const restored = scene::evaluate_scene_camera(scene::create_default_scene(camera));
    require(restored.reflected_y, "Creating a Level from an evaluated camera must preserve the reflected authored basis.");
    auto const before = camera.view() * camera.projection(1.F);
    auto const after = restored.view() * restored.projection(1.F);
    for (unsigned row = 0; row < 4; ++row)
        require(XMVector4NearEqual(before.r[row], after.r[row], XMVectorReplicate(.0001F)),
                "Default-Level camera roundtrip must preserve reflected projection and roll.");
    std::cout << "Camera history: stable accumulation, reflected TAA/path resets and default-Level preservation passed.\n";
}
// Independent, scalar camera oracle. Rotate local coordinates by roll,
// pitch, then yaw. No production matrix or inverse-projection helpers.
struct CameraPoint {
    double x, y, z;
};
CameraPoint rotate_basis(scene::Camera const& camera, CameraPoint p) {
    double const yaw = camera.yaw, pitch = camera.pitch, roll = camera.roll;
    double const right = p.x * std::cos(roll) - p.y * std::sin(roll);
    double const up = p.y * std::cos(roll) + p.x * std::sin(roll);
    double const forward = p.z * std::cos(pitch) - up * std::sin(pitch);
    return {right * std::cos(yaw) + forward * std::sin(yaw), up * std::cos(pitch) + p.z * std::sin(pitch),
            forward * std::cos(yaw) - right * std::sin(yaw)};
}
XMFLOAT3 world_at(scene::Camera const& camera, CameraPoint p) {
    auto const q = rotate_basis(camera, p);
    return {float(q.x + camera.position.x), float(q.y + camera.position.y), float(q.z + camera.position.z)};
}
scene::Camera analytic_camera(unsigned lens, bool reflected) {
    scene::Camera c;
    c.position = {-2.25F, 1.5F, 3.75F};
    c.yaw = .69F;
    c.pitch = -.37F;
    c.roll = .28F;
    c.reflected_y = reflected;
    c.projection_kind = lens == 2 ? scene::CameraProjection::Orthographic : scene::CameraProjection::Perspective;
    c.near_distance_m = .375F;
    c.far_distance_m = lens == 1 ? 0.F : 21.F;
    c.vertical_fov_degrees = 53.F;
    c.aspect_ratio = lens == 0 ? 1.65F : 0.F;
    c.orthographic_width_m = 6.F;
    c.orthographic_height_m = 4.F;
    return c;
}
CameraPoint film_sample(scene::Camera const& c, double u, double v, double depth) {
    double const y = c.reflected_y ? -v : v;
    if (c.projection_kind == scene::CameraProjection::Orthographic)
        return {u * c.orthographic_width_m * .5, y * c.orthographic_height_m * .5, depth};
    double const half_height = depth * std::tan(c.vertical_fov_degrees * std::numbers::pi / 360.);
    return {u * half_height * (c.aspect_ratio > 0 ? c.aspect_ratio : double(width) / height), y * half_height, depth};
}
double device_depth(scene::Camera const& c, double z) {
    double const n = c.near_distance_m, f = c.far_distance_m;
    if (c.projection_kind == scene::CameraProjection::Orthographic)
        return (z - n) / (f - n);
    return (1. - n / z) * (f == 0 ? 1. : f / (f - n));
}
} // namespace

TEST(RendererCameraProjectionCpu, ScalarCameraSpace) {
    for (unsigned lens = 0; lens < 3; ++lens) {
        for (bool reflected : {false, true}) {
            auto const camera = analytic_camera(lens, reflected);
            auto const view = camera.view();
            auto const projection = camera.projection(float(width) / height);
            for (double z : {.25, .375, 1., 4., 21., 42.}) {
                for (auto uv : std::array<CameraPoint, 4>{{{0, 0, 0}, {.75, -.5, 0}, {-1, 1, 0}, {1.25, .25, 0}}}) {
                    auto const local = film_sample(camera, uv.x, uv.y, z);
                    auto const point = world_at(camera, local);
                    auto const eye = XMVector3TransformCoord(XMLoadFloat3(&point), view);
                    EXPECT_NEAR(XMVectorGetX(eye), local.x, 1e-5);
                    EXPECT_NEAR(XMVectorGetY(eye), local.y, 1e-5);
                    EXPECT_NEAR(XMVectorGetZ(eye), z, 1e-5);
                    auto const   clip = XMVector4Transform(eye, projection);
                    double const w = XMVectorGetW(clip);
                    EXPECT_NEAR(w, lens == 2 ? 1. : z, 1e-5);
                    EXPECT_NEAR(XMVectorGetX(clip) / w, uv.x, 1e-5);
                    EXPECT_NEAR(XMVectorGetY(clip) / w, uv.y, 1e-5);
                    EXPECT_NEAR(XMVectorGetZ(clip) / w, device_depth(camera, z), 1e-5);
                }
            }
        }
    }
}

TEST(RendererCameraProjectionGpu, ObliqueFilmSamples) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.camera = analytic_camera(0, false);
    auto row = test::section(41);
    row.mesh = plane(true);
    row.material.double_sided = true;
    row.authored_outward_normals = false;
    // In eye coordinates the surface is z = 4 + .21x - .15y.
    // Offset the local origin to keep the optical axis away from an edge.
    auto const x = rotate_basis(world.camera, {24, 0, 5.04});
    auto const y = rotate_basis(world.camera, {0, 20, -3});
    auto const z = rotate_basis(world.camera, {0, 0, 1});
    auto const origin = world_at(world.camera, {.125, 0, 4 + .21 * .125});
    row.transform = XMFLOAT4X4{float(x.x), float(x.y), float(x.z), 0, float(y.x), float(y.y), float(y.z), 0,
                               float(z.x), float(z.y), float(z.z), 0, origin.x,   origin.y,   origin.z,   1};
    world.sections = {row};
    test::publish(viewer, world, true);
    for (auto const& provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        for (unsigned lens = 0; lens < 3; ++lens) {
            SCOPED_TRACE(lens);
            for (bool reflected : {false, true}) {
                SCOPED_TRACE(reflected);
                auto const camera = analytic_camera(lens, reflected);
                auto       frame = geometry_fixture_options(Output::WorldPosition);
                provider.apply(frame);
                viewer.draw(camera, frame);
                ASSERT_TRUE(provider.matches(viewer.frame_plan()));
                auto const position = viewer.capture_linear(Output::WorldPosition);
                auto const world_display = viewer.capture();
                auto       display = [&](Output output) {
                    frame.output = output;
                    viewer.draw(camera, frame);
                    return viewer.capture();
                };
                auto const depth_display = display(Output::Depth);
                ASSERT_TRUE(provider.matches(viewer.frame_plan()));
                auto const depth = viewer.capture_linear(Output::Depth);
                auto const ray_display = display(Output::RayHitDistance);
                ASSERT_TRUE(provider.matches(viewer.frame_plan()));
                auto const ray = viewer.capture_linear(Output::RayHitDistance);
                device.begin();
                viewer.record_preview_overlay(nullptr);
                device.submit(false);
                ASSERT_EQ(viewer.capture(), ray_display);
                frame.output = Output::LinearDepth;
                viewer.draw(camera, frame);
                auto const axial = viewer.capture_linear(Output::LinearDepth);
                ASSERT_EQ(position.pixels.size(), 4U * width * height);
                ASSERT_EQ(depth.pixels.size(), position.pixels.size());
                ASSERT_EQ(axial.pixels.size(), position.pixels.size());
                auto const axial_display = viewer.capture();
                ASSERT_EQ(ray.pixels.size(), position.pixels.size());
                for (auto image : {&ray_display, &depth_display, &world_display, &axial_display})
                    ASSERT_EQ(image->size(), position.pixels.size());
                double const span = camera.far_distance_m > 0 ? camera.far_distance_m : 1000.;
                auto const   log_depth = [span](double z) { return 1. - std::log1p(z) / std::log1p(span); };
                for (unsigned py : {0U, 7U, height / 2, height - 1}) {
                    for (unsigned px : {0U, 15U, width / 2, width - 1}) {
                        SCOPED_TRACE(std::format("pixel {},{}", px, py));
                        double const u = 2. * (px + .5) / width - 1., v = 1. - 2. * (py + .5) / height;
                        auto const   sample = film_sample(camera, u, v, 1.);
                        double const dz = .21 * sample.x - .15 * sample.y;
                        double const distance = lens == 2 ? 4. + dz : 4. / (1. - dz);
                        auto const   expected = world_at(camera, film_sample(camera, u, v, distance));
                        auto const   i = 4U * (py * width + px);
                        ASSERT_EQ(position.pixels[i + 3], 1.F);
                        EXPECT_NEAR(position.pixels[i], expected.x, .00015);
                        EXPECT_NEAR(position.pixels[i + 1], expected.y, .00015);
                        EXPECT_NEAR(position.pixels[i + 2], expected.z, .00015);
                        EXPECT_NEAR(depth.pixels[i], device_depth(camera, distance), .00001);
                        EXPECT_NEAR(axial.pixels[i], distance, .00015);
                        // Orthographic rays start at the near plane. Perspective
                        // rays travel farther than axial depth away from center.
                        double const travel = lens == 2 ? distance - camera.near_distance_m : distance * std::hypot(sample.x, sample.y, 1.);
                        ASSERT_EQ(ray.pixels[i + 3], 1.F);
                        std::array const coordinates{expected.x, expected.y, expected.z};
                        for (unsigned c = 0; c < 3; ++c) {
                            auto const axis = coordinates[c];
                            EXPECT_NEAR(ray.pixels[i + c], travel, .0002);
                            EXPECT_NEAR(ray_display[i + c], 255. * log_depth(travel), 1.);
                            EXPECT_NEAR(depth_display[i + c], 255. * log_depth(distance), 1.);
                            EXPECT_NEAR(axial_display[i + c], 255. * (1. - distance / span), 1.);
                            EXPECT_NEAR(world_display[i + c], 255. * (.5 + .5 * axis / (1. + std::abs(axis))), 1.);
                        }
                    }
                }
            }
        }
    }
    device.wait_idle();
}

TEST(RendererCameraProjectionGpu, TriangleIdentityAndAttributes) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.lights.clear();
    world.sections.clear();
    auto& camera = world.camera;
    camera = analytic_camera(0, false);
    camera.position = {};
    camera.pitch = camera.yaw = camera.roll = camera.aspect_ratio = 0;
    camera.vertical_fov_degrees = 90;

    // Overlapping quads, with a different projected diagonal on each.
    // The projected edges avoid pixel centers even after raster snapping.
    struct Patch {
        float x, y, z, sx, sy;
    };
    constexpr Patch patches[] = {{-.637F, -.057F, 3, 4, 3}, {.941F, -.536F, 5, 9, 7}};
    auto const      mesh = plane(true);
    for (auto const& p : patches) {
        // Shared mesh and material, distinct entities with identical low words.
        auto row = test::section((std::uint64_t(world.sections.size() + 1U) << 32U) | 41U);
        row.mesh = mesh;
        row.material.double_sided = true;
        row.transform = XMFLOAT4X4{p.sx, 0, .21F * p.sx, 0, 0, p.sy, 0, 0, 0, 0, 1, 0, p.x, p.y, p.z, 1};
        world.sections.push_back(row);
    }
    test::publish(viewer, world, true);
    auto hash = [](unsigned value) {
        value = (value ^ (value >> 16)) * 0x7feb352dU;
        value = (value ^ (value >> 15)) * 0x846ca68bU;
        return value ^ (value >> 16);
    };
    for (auto const& provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        auto capture = [&](Output output) {
            auto frame = geometry_fixture_options(output);
            frame.gpu_frustum_culling = false;
            provider.apply(frame);
            viewer.draw(camera, frame);
            auto const& plan = viewer.frame_plan();
            require(plan.available() && provider.matches(plan) && plan.fallback_reasons().empty(), "Unexpected primary substitution");
            for (auto stage : {Stage::Lighting, Stage::Culling, Stage::Shadow, Stage::DepthPyramid, Stage::OcclusionCulling})
                require(!plan.executes(stage), "Unexpected work during full-detail inspection");
            return viewer.capture_linear(output);
        };
        auto const uv = capture(Output::Uv0);
        auto const normal = capture(Output::VertexNormal);
        auto const geometric = capture(Output::GeometricNormal);
        auto const tangent = capture(Output::Tangent);
        auto const position = capture(Output::WorldPosition);
        auto const material = capture(Output::MaterialId);
        auto const material_display = viewer.capture();
        auto       surface_frame = geometry_fixture_options(Output::SurfaceId);
        provider.apply(surface_frame);
        viewer.draw(camera, surface_frame);
        ASSERT_TRUE(provider.matches(viewer.frame_plan()));
        auto const entities = viewer.capture_surface_ids();
        auto const entity_display = viewer.capture();
        ASSERT_EQ(entities.pixels.size(), width * height);
        ASSERT_EQ(entity_display.size(), width * height * 4U);
        ASSERT_EQ(material_display.size(), entity_display.size());
        ASSERT_EQ(material.pixels.size(), entity_display.size());
        EXPECT_THROW(static_cast<void>(viewer.capture_linear(Output::SurfaceId)), std::overflow_error);
        auto const id = capture(Output::TriangleIdentity);
        auto const preview = viewer.capture();
        auto const depth = viewer.capture_linear(Output::Depth);
        ASSERT_EQ(preview.size(), 4U * width * height);
        std::array<unsigned, 5> bins{};
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x) {
                auto const i = 4U * (y * width + x);
                SCOPED_TRACE(std::format("pixel {},{}", x, y));
                double const dx = (2. * x + 1. - width) / height, dy = (height - 1. - 2. * y) / height;
                double       z = 0, u = 0, v = 0;
                unsigned     row = 0, triangle = 0;
                for (unsigned k = 0; k < 2; k++) {
                    auto const&  p = patches[k];
                    double const t = (p.z - .21 * p.x) / (1. - .21 * dx);
                    double const a = .5 + (dx * t - p.x) / (.66 * p.sx), b = .5 + (dy * t - p.y) / (.66 * p.sy);
                    if (a < 0 || a > 1 || b < 0 || b > 1 || (row && t >= z))
                        continue;
                    u = a;
                    v = b;
                    z = t;
                    row = k + 1;
                    triangle = b > a;
                }
                ++bins[row ? 1 + 2 * (row - 1) + triangle : 0];
                ASSERT_EQ(id.pixels[i], float(row));
                ASSERT_EQ(id.pixels[i + 1], float(triangle));
                ASSERT_EQ(id.pixels[i + 2], 0.F);
                auto const entity = row ? (std::uint64_t(row) << 32U) | 41U : 0U;
                ASSERT_EQ(entities.pixels[i / 4], entity);
                ASSERT_EQ(material.pixels[i], float(row));
                unsigned const entity_color = hash(41U ^ hash(row));
                unsigned const material_color = hash(row);
                unsigned const color = hash(row ^ hash(triangle));
                for (unsigned c = 0; c < 3; c++) {
                    auto channel = [&](unsigned key) { return row ? .18 * 255. + .82 * ((key >> (8 * c)) & 255U) : 0.; };
                    ASSERT_NEAR(preview[i + c], channel(color), 1.);
                    ASSERT_NEAR(entity_display[i + c], channel(entity_color), 1.);
                    ASSERT_NEAR(material_display[i + c], channel(material_color), 1.);
                }
                ASSERT_NEAR(depth.pixels[i], row ? device_depth(camera, z) : 1., .00002);
                if (!row)
                    continue;
                ASSERT_NEAR(uv.pixels[i], u, .00025);
                ASSERT_NEAR(uv.pixels[i + 1], v, .00025);
                double const n = 1. / std::sqrt(1. + .21 * .21);
                for (unsigned c = 0; c < 3; c++) {
                    ASSERT_NEAR(position.pixels[i + c], (std::array{dx * z, dy * z, z}[c]), .00065);
                    ASSERT_NEAR(normal.pixels[i + c], (std::array{.21 * n, 0., -n}[c]), .0002);
                    ASSERT_NEAR(geometric.pixels[i + c], (std::array{.21 * n, 0., -n}[c]), .001);
                    ASSERT_NEAR(tangent.pixels[i + c], (std::array{n, 0., .21 * n}[c]), .0002);
                }
            }
        for (auto count : bins)
            EXPECT_GT(count, 50U);

        // A republished source row is not a persistent material or entity ID.
        auto reordered = world;
        std::swap(reordered.sections[0], reordered.sections[1]);
        test::publish(viewer, reordered, true);
        viewer.draw(camera, surface_frame);
        ASSERT_TRUE(provider.matches(viewer.frame_plan()));
        EXPECT_EQ(viewer.capture_surface_ids().pixels, entities.pixels);
        EXPECT_EQ(viewer.capture(), entity_display);
        auto const changed = capture(Output::MaterialId);
        ASSERT_EQ(changed.pixels.size(), material.pixels.size());
        for (std::size_t i = 0; i < changed.pixels.size(); i += 4) {
            float const before = material.pixels[i];
            ASSERT_EQ(changed.pixels[i], before == 0.F ? 0.F : 3.F - before) << i / 4;
        }
        test::publish(viewer, world, true);
    }
    device.wait_idle();
}

TEST(RendererCameraProjectionGpu, MaterialDisplayChannels) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    auto row = test::section(41);
    auto mesh = std::make_shared<assets::MeshAsset>(*plane(true));
    for (auto& vertex : mesh->vertices) {
        vertex.normal = {0, .6F, -.8F};
        vertex.uv.x -= 1.25F;
        vertex.uv.y += 1.125F;
    }
    row.mesh = mesh;
    row.material.double_sided = true;
    row.material.base_color = {.001F, .125F, .75F};
    row.material.emission = {.125F, 1.F, 4.F};
    row.material.roughness = .375F;
    row.material.metallic = .625F;
    world.sections = {row};
    world.camera.position = {0, 0, -2};
    test::publish(viewer, world, true);
    auto srgb = [](float x) { return x <= .0031308F ? x * 12.92F : 1.055F * std::pow(x, 1.F / 2.4F) - .055F; };
    for (auto const& provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        FrameOptions frame;
        provider.apply(frame);
        frame.surface_emission = false;
        frame.specular_indirect = scene::SpecularIndirect::RayTraced;
        frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
        frame.temporal_antialiasing = true;
        frame.exposure_ev = 1.F;
        auto check = [&](Output output, Rgb expected, Rgb display) {
            SCOPED_TRACE(static_cast<int>(output));
            frame.output = output;
            viewer.draw(world.camera, frame);
            ASSERT_TRUE(provider.matches(viewer.frame_plan()));
            auto const& plan = viewer.frame_plan();
            ASSERT_TRUE(plan.available());
            EXPECT_EQ(plan.executes(Stage::Materials), output != Output::Normals);
            auto const publication = frame_publication(frame);
            EXPECT_EQ(publication.ray_scene, frame.software_primary());
            EXPECT_FALSE(publication.directional_casters);
            EXPECT_FALSE(publication.local_casters);
            EXPECT_FALSE(plan.requested.surface_emission);
            EXPECT_EQ(plan.effective.surface_emission, output == Output::Emission);
            for (auto stage :
                 {Stage::Atmosphere, Stage::Shadow, Stage::LocalShadows, Stage::Visibility, Stage::Occlusion, Stage::Probes,
                  Stage::ReceiverLights, Stage::LocalShadowMask, Stage::Sky, Stage::MaterialResolve, Stage::Lighting, Stage::Reflections,
                  Stage::Reference, Stage::Denoise, Stage::Composition, Stage::Reconstruction, Stage::Upscaling, Stage::EyeAdaptation}) {
                EXPECT_FALSE(plan.pass(stage).required) << stages[static_cast<unsigned>(stage)].key;
                EXPECT_FALSE(plan.executes(stage)) << stages[static_cast<unsigned>(stage)].key;
            }
            auto raw = viewer.capture_linear(output);
            auto bytes = viewer.capture();
            ASSERT_EQ(raw.pixels.size(), 4U * width * height);
            ASSERT_EQ(bytes.size(), raw.pixels.size());
            constexpr unsigned center = (width * height / 2) * 4;
            for (unsigned c = 0; c < 3; ++c) {
                SCOPED_TRACE(c);
                EXPECT_NEAR(raw.pixels[center + c], expected[c], .001);
                EXPECT_NEAR(bytes[center + c], 255.F * display[c], 1.);
                EXPECT_EQ(raw.pixels[c], 0.F);
                EXPECT_EQ(bytes[c], 0U);
            }
        };
        check(Output::BaseColor, {.001F, .125F, .75F}, {srgb(.001F), srgb(.125F), srgb(.75F)});
        check(Output::Roughness, {.375F, .375F, .375F}, {.375F, .375F, .375F});
        check(Output::Metallic, {.625F, .625F, .625F}, {.625F, .625F, .625F});
        check(Output::Emission, {.125F, 1.F, 4.F}, {srgb(.2F), srgb(2.F / 3.F), srgb(8.F / 9.F)});
        check(Output::Uv0, {-.75F, 1.625F, 0}, {.25F, .625F, 0});
        check(Output::GeometricNormal, {0, 0, -1}, {.5F, .5F, 0});
        check(Output::VertexNormal, {0, .6F, -.8F}, {.5F, .8F, .1F});
        check(Output::Normals, {0, .6F, -.8F}, {.5F, .8F, .1F});
        check(Output::Tangent, {1, 0, 0}, {1, .5F, .5F});
    }
    device.wait_idle();
}

TEST(RendererCameraProjectionGpu, ViewportProductReadback) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    auto row = test::section(41);
    row.mesh = plane(true);
    row.material.double_sided = true;
    world.sections = {row};
    world.camera.position = {0, 0, -2};
    world.environment.encoded = environment(false);
    test::publish(viewer, world, true);
    for (auto output : viewport_outputs) {
        std::wcout << L"Inspecting " << outputs[static_cast<unsigned>(output)].name << std::endl;
        SCOPED_TRACE(static_cast<int>(output));
        FrameOptions frame;
        frame.output = output;
        if (output == Output::Reflections || output == Output::IndirectSpecular)
            frame.specular_indirect = scene::SpecularIndirect::RayTraced;
        if (output == Output::ProbeDiffuse || output == Output::IndirectDiffuse)
            frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
        viewer.draw(world.camera, frame);
        auto const& plan = viewer.frame_plan();
        ASSERT_EQ(plan.requested.output, output);
        ASSERT_TRUE(plan.available());
        ASSERT_TRUE(plan.executes(Stage::Preview));
        ASSERT_TRUE(includes(plan.pass(Stage::Preview).reads, plan.output_product));
        auto const raw = viewer.capture_linear(output);
        auto const display = viewer.capture();
        ASSERT_EQ(display.size(), 4U * width * height);
        ASSERT_EQ(raw.width, output == Output::ShadowMap ? frame_layout::shadow_size : width);
        ASSERT_EQ(raw.height, output == Output::ShadowMap ? frame_layout::shadow_size : height);
        ASSERT_EQ(raw.pixels.size(), raw.width * raw.height * 4U);
        ASSERT_TRUE(std::ranges::all_of(raw.pixels, [](float x) { return std::isfinite(x); }));
        device.begin();
        viewer.record_preview_overlay(nullptr);
        device.submit(false);
        ASSERT_EQ(viewer.capture(), display);
    }
    device.wait_idle();
}

TEST(RendererCameraProjectionGpu, MissingRayPublicationClearsReference) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    auto row = test::section(41);
    row.mesh = plane(true);
    row.material.double_sided = true;
    world.sections = {row};
    world.camera.position = {0, 0, -2};
    world.environment.encoded = environment(false);
    FrameOptions frame{.output = Output::PathReference, .reference_samples = 1};
    test::publish(viewer, world, true);
    viewer.draw(world.camera, frame);
    ASSERT_TRUE(viewer.frame_plan().available());
    auto const first = viewer.capture();
    ASSERT_FALSE(viewer.capture_linear(frame.output).pixels.empty());

    test::publish(viewer, world, false);
    viewer.draw(world.camera, frame);
    auto const& plan = viewer.frame_plan();
    ASSERT_FALSE(plan.available());
    EXPECT_EQ(plan.output_producer.requested, FrameProvider::PathIntegration);
    EXPECT_EQ(plan.output_producer.effective, FrameProvider::Unavailable);
    EXPECT_EQ(plan.output_producer.fallback, FrameFallback::RaySceneUnavailable);
    EXPECT_FALSE(plan.executes(Stage::Reference));
    EXPECT_EQ(plan.pass(Stage::Preview).reads, FrameProduct::None);
    EXPECT_THROW(static_cast<void>(viewer.capture_linear(frame.output)), std::logic_error);
    auto const clear = viewer.capture();
    ASSERT_EQ(clear.size(), width * height * 4U);
    EXPECT_NE(first, clear);
    EXPECT_TRUE(std::equal(clear.begin() + 4, clear.end(), clear.begin()));
    device.begin();
    viewer.record_preview_overlay(nullptr);
    device.submit(false);
    EXPECT_EQ(viewer.capture(), clear);
    test::publish(viewer, world, true);
    viewer.draw(world.camera, frame);
    ASSERT_TRUE(viewer.frame_plan().available());
    EXPECT_EQ(viewer.capture(), first);
    device.wait_idle();
}

TEST(RendererCameraProjectionGpu, ReceiverOutputSignatures) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.sections = {test::section(41)};
    world.camera.position = {0, 0, -2};
    test::publish(viewer, world, true);
    for (auto const& provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        for (bool emission : {true, false})
            for (bool diffuse : {false, true}) {
                SCOPED_TRACE(emission);
                SCOPED_TRACE(diffuse);
                FrameOptions frame;
                provider.apply(frame);
                frame.technique = Technique::Off;
                frame.ambient_occlusion = false;
                frame.surface_emission = emission;
                frame.diffuse_indirect = diffuse ? scene::DiffuseIndirect::ScreenSpace : scene::DiffuseIndirect::Off;
                frame.specular_indirect = scene::SpecularIndirect::ScreenSpace;
                viewer.draw(world.camera, frame);
                auto const& plan = viewer.frame_plan();
                ASSERT_TRUE(plan.available() && provider.matches(plan));
                ASSERT_EQ(plan.effective.diffuse_indirect, frame.diffuse_indirect);
                ASSERT_EQ(plan.effective.specular_indirect, frame.specular_indirect);
                ASSERT_EQ(includes(plan.pass(Stage::Lighting).writes, FrameProduct::ReflectionSource), !emission);
                auto const raw = viewer.capture_linear(Output::Lighting);
                ASSERT_TRUE(std::ranges::all_of(raw.pixels, [](float x) { return std::isfinite(x); }));
            }
    }
}

TEST(RendererCameraProjectionGpu, Contracts) {
    auto             validation = tajs::test::validation(graphics::ValidationMode::Api);
    graphics::Device device(validation);
    history(device);
    renderer::Renderer viewer(device, tajs::test::shader_assets());
    viewer.resize(width, height);
    geometry(viewer);
    sky(viewer);
    device.wait_idle();
}
