#include "tests/support/primary_cases.h"
#include "tests/support/mapped_reflection.h"
#include "tests/support/lighting_route.h"
#include "engine/platform/image.h"
#include "engine/platform/png.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/assets/material_edit.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/platform/pfm_image.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <chrono>
#include <cmath>
#include <format>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
using Vector = std::array<double, 3U>;
constexpr unsigned width = 33U, height = 25U;
static_assert(static_cast<unsigned>(assets::MaterialProperty::BaseColorTexture) == 39U);
static_assert(static_cast<unsigned>(assets::MaterialProperty::MultiscatterColorTexture) == 61U);
static_assert(static_cast<unsigned>(assets::MaterialProperty::BumpTexture) == 62U);
static_assert(static_cast<unsigned>(assets::MaterialProperty::BumpScale) == 63U);
static_assert(static_cast<unsigned>(assets::MaterialProperty::InterfaceIor) == 64U);
static_assert(static_cast<unsigned>(assets::MaterialProperty::Hair) == 74U);
static_assert(static_cast<unsigned>(assets::MaterialProperty::DisplacementSteps) == 79U);
static_assert(static_cast<unsigned>(assets::MaterialProperty::RecessedDisplacement) == 80U);
static_assert(assets::material_property_count == 81U && assets::material_texture_count == 24U);

using tajs::test::require;

template <class Action> void require_rejected(Action&& action, char const* message) {
    bool rejected = false;
    try {
        action();
    } catch (std::exception const&) {
        rejected = true;
    }
    require(rejected, message);
}

Vector normalized(Vector value) {
    auto const length = std::hypot(value[0], value[1], value[2]);
    for (auto& component : value) {
        component /= length;
    }
    return value;
}

std::shared_ptr<assets::ImageAsset const> image(float u_slope, float v_slope, float center) {
    constexpr unsigned side = 16U;
    core::LinearImage  pixels{.width = side, .height = side, .pixels = std::vector<float>(side * side * 4U)};
    for (unsigned y = 0U; y < side; ++y) {
        for (unsigned x = 0U; x < side; ++x) {
            auto const value = center + u_slope * ((x + .5F) / side - .5F) + v_slope * ((y + .5F) / side - .5F);
            auto const index = (y * side + x) * 4U;
            pixels.pixels[index] = pixels.pixels[index + 1U] = pixels.pixels[index + 2U] = value;
            pixels.pixels[index + 3U] = 1;
        }
    }
    auto result = std::make_shared<assets::ImageAsset>();
    result->encoded = platform::encode_pfm(pixels);
    return result;
}

void verify_native(std::filesystem::path const& directory) {
    assets::AssetDatabase database;
    auto const            texture = database.create(
        "Signed height", assets::Texture2DAsset{.image = image(1.2F, -.65F, -.3F), .color_space = assets::TextureColorSpace::Linear});
    auto const                        parent = database.create("Bumped surface", assets::MaterialAsset{});
    assets::AssetTextureBinding const binding{.texture = texture,
                                              .texcoord = 1U,
                                              .address_u = assets::TextureAddress::Clamp,
                                              .address_v = assets::TextureAddress::Mirror,
                                              .transform = {.offset = {.2F, -.4F}, .scale = {2, -3}, .rotation = .7F},
                                              .sampling = {.magnification = assets::TextureFilter::Nearest}};
    database.set_material_texture(parent, "bump_texture", binding);
    EXPECT_FALSE(database.resolve_material(parent).recessed_displacement);
    ASSERT_TRUE(database.set_material_parameter(parent, "recessed_displacement", "true"));
    require(database.set_material_parameter(parent, "displacement_steps", "3"), "Native displacement steps must be editable.");
    require_rejected([&] { database.set_material_parameter(parent, "displacement_steps", "1.5"); }, "Reject fractional subdivisions.");
    require_rejected([&] { database.set_material_parameter(parent, "displacement_steps", "7"); }, "Reject unbounded subdivisions.");
    require(database.set_material_parameter(parent, "bump_scale_m", "-25 cm"), "Signed metre bump edits must be accepted.");
    auto const child = database.create("Bump override", assets::MaterialInstanceAsset{.parent = parent});
    EXPECT_TRUE(database.resolve_material(child).recessed_displacement);
    ASSERT_TRUE(database.set_material_parameter(child, "recessed_displacement", "false"));
    require(database.set_material_parameter(child, "bump_scale_m", "-25 cm"), "An equal-value bump override must be authored.");
    database.set_material_parameter(parent, "bump_scale_m", "10 mm");
    require(database.resolve_material(child).bump_scale == -.25F, "The scale override must remain independent of the height binding.");
    database.set_material_texture(child, "bump_texture", assets::AssetTextureBinding{});
    require(!database.resolve_material(child).bump_texture.image, "An explicit empty height binding must suppress inheritance.");

    std::vector<assets::AssetRecord> records;
    for (auto const& record : database.records()) {
        records.push_back(assets::decode_native_asset(assets::encode_native_asset(record, directory), directory));
    }
    auto        reopened = assets::AssetDatabase::from_records(records);
    auto const* instance = reopened.find(child)->get<assets::MaterialInstanceAsset>();
    require(instance && instance->overridden.count() == 3U && instance->overridden.test(62U) && instance->overridden.test(63U) &&
                instance->overridden.test(80U) && !reopened.resolve_material(child).recessed_displacement &&
                reopened.resolve_material(child).bump_scale == -.25F && !reopened.resolve_material(child).bump_texture.image,
            "Native material roundtrip must retain the convention, signed scale, and cleared height map overrides.");
    reopened.set_material_parameter(child, "recessed_displacement", std::nullopt);
    reopened.set_material_texture(child, "bump_texture", std::nullopt);
    reopened.set_material_parameter(child, "bump_scale_m", std::nullopt);
    auto const resolved = reopened.resolve_material(child);
    require(resolved.displacement_steps == 3 && resolved.recessed_displacement,
            "Displacement settings must roundtrip through native material inheritance.");
    require(resolved.bump_scale == .01F && resolved.bump_texture.image && resolved.bump_texture.texcoord == 1U &&
                resolved.bump_texture.transform == binding.transform && resolved.bump_texture.address_u == binding.address_u &&
                resolved.bump_texture.address_v == binding.address_v && resolved.bump_texture.sampling == binding.sampling &&
                resolved.bump_texture.color_space == assets::TextureColorSpace::Linear,
            "Reset must recover the current parent scale and the complete native height binding.");
    require(platform::decode_pfm(resolved.bump_texture.image->encoded, false).pixels.front() < 0.0F,
            "Signed floating-point height samples must survive native texture storage.");
    auto const before = reopened.find(child)->revision;
    require_rejected([&] { reopened.set_material_parameter(child, "bump_scale_m", "nan"); }, "Nonfinite bump scales must be rejected.");
    require_rejected([&] { reopened.set_material_texture(child, "bump_scale_m", binding); },
                     "A scalar appended after texture properties must not be accepted by the texture API.");
    require_rejected([&] { reopened.set_material_parameter(child, "bump_texture", "1"); },
                     "A height map must not be accepted by the scalar API.");
    require(reopened.find(child)->revision == before, "Rejected bump edits must preserve the material revision.");
    auto invalid = reopened.resolve_authored_material(parent);
    invalid.surface.bump_scale = std::numeric_limits<float>::infinity();
    require_rejected([&] { reopened.replace(parent, invalid); }, "Programmatic bump scale edits must enforce finite metres.");
    assets::MeshAsset no_uv;
    no_uv.texcoord_mask = 0U;
    require_rejected([&] { assets::validate_material_geometry(no_uv, resolved); },
                     "Height maps must require their selected UV channel on shaded surfaces.");
    reopened.validate();
}

std::shared_ptr<assets::MeshAsset const> sheet(float curvature = 0) {
    auto       result = std::make_shared<assets::MeshAsset>();
    auto const z = -std::sqrt(1.F - curvature * curvature);
    result->vertices = {
        {.position = {-1, -1, 0}, .normal = {-curvature, 0, z}, .uv = {0, 0}, .tangent = {1, 0, 0, 1}, .uv1 = {0, 0}},
        {.position = {1, -1, 0}, .normal = {curvature, 0, z}, .uv = {1, 0}, .tangent = {1, 0, 0, 1}, .uv1 = {0, 1}},
        {.position = {1, 1, 0}, .normal = {curvature, 0, z}, .uv = {1, 1}, .tangent = {1, 0, 0, 1}, .uv1 = {1, 1}},
        {.position = {-1, 1, 0}, .normal = {-curvature, 0, z}, .uv = {0, 1}, .tangent = {1, 0, 0, 1}, .uv1 = {1, 0}},
    };
    result->indices = {0, 2, 1, 0, 3, 2};
    result->min = {-1, -1, 0};
    result->max = {1, 1, 0};
    result->texcoord_mask = 3U;
    return result;
}

void expect_normal(renderer::Renderer& viewer, Vector expected, char const* context, char const* mode) {
    auto const actual = viewer.capture_linear(renderer::Output::Normals);
    auto const offset = (static_cast<std::size_t>(actual.height / 2U) * actual.width + actual.width / 2U) * 4U;
    for (unsigned component = 0U; component < 3U; ++component) {
        if (!std::isfinite(actual.pixels[offset + component]) || std::abs(actual.pixels[offset + component] - expected[component]) > .002) {
            throw std::runtime_error(std::format("{} provider {} component {}: got {}, expected {}.", context, mode, component,
                                                 actual.pixels[offset + component], expected[component]));
        }
    }
    require(viewer.capture_surface_ids().pixels[static_cast<std::size_t>(height / 2U) * width + width / 2U] == 73U,
            "Bump mapping must preserve the source geometry's covered entity.");
}

void verify_rendering(graphics::Device& device, std::filesystem::path const& shaders) {
    renderer::Renderer viewer(device, shaders);
    viewer.resize(width, height);
    auto world = test::world();
    world.camera = {.position = {0, 0, -4}};
    auto section = test::section(73U);
    section.mesh = sheet();
    section.authored_outward_normals = false;
    section.material.bump_texture.image = image(1.2F, -.65F, -.3F);
    section.material.bump_texture.color_space = assets::TextureColorSpace::Linear;
    section.material.bump_texture.address_u = section.material.bump_texture.address_v = assets::TextureAddress::Clamp;
    section.material.bump_scale = .4F;
    world.sections = {section};
    auto& surface = world.sections.front();
    auto& material = surface.material;

    auto const check = [&](Vector expected, char const* context) {
        std::cout << context << '\n' << std::flush;
        static_cast<void>(test::publish(viewer, world, true));
        for (auto const& mode : test::primary_cases) {
            renderer::FrameOptions options;
            options.output = renderer::Output::Normals;
            options.ambient_occlusion = false;
            mode.apply(options);
            viewer.draw(world.camera, options);
            expect_normal(viewer, expected, context, mode.label);
        }
    };

    // h(x,y) = s[-.3 + 1.2(x/2) - .65(y/2)], directed along -Z.
    // Its analytic normal is (-dh/dx, -dh/dy, -1), independent of triangle size,
    // pixel derivatives, tangent normalization, and the height sample's sign.
    check(normalized({-.4 * 1.2 / 2, .4 * .65 / 2, -1}), "Signed metre height ramp");
    world.camera.position = {0, 0, 4};
    world.camera.yaw = std::numbers::pi_v<float>;
    check(normalized({.4 * 1.2 / 2, -.4 * .65 / 2, 1}), "Two-sided height uses the same physical displaced surface");
    world.camera = {.position = {0, 0, -4}};
    test::set_scale(surface, {3, .5F, 2});
    check(normalized({-.4 * 1.2 / 6, .4 * .65, -1}), "Nonuniform world scale preserves physical height");

    material.bump_texture.texcoord = 1U;
    float const angle = .6F, u_scale = 1.2F, v_scale = -.7F;
    float const a00 = std::cos(angle) * u_scale, a01 = -std::sin(angle) * v_scale;
    float const a10 = std::sin(angle) * u_scale, a11 = std::cos(angle) * v_scale;
    material.bump_texture.transform = {
        .offset = {.5F - .5F * (a00 + a01), .5F - .5F * (a10 + a11)}, .scale = {u_scale, v_scale}, .rotation = angle};
    material.bump_scale = -.35F;
    test::set_scale(surface, {2, .75F, 1});
    auto const dhdu = -.35 * (1.2 * a00 - .65 * a10);
    auto const dhdv = -.35 * (1.2 * a01 - .65 * a11);
    // UV1 swaps the original axes before the image's rotation and mirror.
    check(normalized({-dhdv / 4, -dhdu / 1.5, -1}), "UV1 rotation, reflection and negative height scale");

    material.bump_texture.transform.scale = {0, 1};
    check({0, 0, -1}, "Degenerate height UVs retain the shading normal");
    material.bump_texture.transform = {};
    material.bump_texture.texcoord = 0;
    material.bump_scale = 0;
    check({0, 0, -1}, "Zero height scale disables bump");
    material.bump_scale = 1;
    material.bump_texture.image = image(0, 0, -2);
    check({0, 0, -1}, "Constant signed height retains planar normals");
    material.bump_texture.image.reset();
    check({0, 0, -1}, "Absent height binding retains authored normals");

    test::set_scale(surface, {1, 1, 1});
    surface.mesh = sheet(.3F);
    material.bump_texture.image = image(1.2F, -.65F, -.3F);
    material.bump_scale = .5F;
    auto const curvature = .6 / std::sqrt(1.0 - .3 * .3);
    auto const curved = normalized({-.5 * 1.2 / (2 - .15 * curvature), .5 * .65 / 2, -1});
    check(curved, "Smooth normals include signed height times normal derivatives");

    auto asymmetric = std::make_shared<assets::MeshAsset>(*sheet());
    for (auto& vertex : asymmetric->vertices) {
        auto const x = vertex.position.x < 0 ? -.4F : .7F;
        vertex.normal = {x, 0, -std::sqrt(1.F - x * x)};
    }
    surface.mesh = asymmetric;
    test::set_scale(surface, {3, .5F, 2});
    world.camera.position.x = -.9F; // Off-center u=.35, v=.5 on the six-metre-wide plane.
    auto const   left = normalized({-.4 / 3, 0, -std::sqrt(1 - .4 * .4) / 2});
    auto const   right = normalized({.7 / 3, 0, -std::sqrt(1 - .7 * .7) / 2});
    Vector const interpolated{std::lerp(left[0], right[0], .35), 0, std::lerp(left[2], right[2], .35)};
    auto const   smooth = normalized(interpolated);
    // The 2D normal field turns in the XZ plane. Its unit tangent is (-nz,0,nx),
    // and its angular derivative is the projected vertex-normal delta / |N|.
    Vector const smooth_tangent{-smooth[2], 0, smooth[0]};
    auto const   angular_derivative = ((right[0] - left[0]) * smooth_tangent[0] + (right[2] - left[2]) * smooth_tangent[2]) /
                                      std::hypot(interpolated[0], interpolated[2]);
    auto const   local_height = .5 * (-.3 + 1.2 * (.35 - .5));
    auto const   tangent_length = -6 * smooth[2] + local_height * angular_derivative;
    auto const   slope = .5 * 1.2 / tangent_length;
    check(normalized({smooth[0] - slope * smooth_tangent[0], .5 * .65, smooth[2] - slope * smooth_tangent[2]}),
          "Off-center curved normals retain parity under nonuniform scale");
    material.bump_texture.image.reset();
    check(smooth, "Unbumped smooth normals use the same transformed vertex interpolation");

    auto missing_normals = std::make_shared<assets::MeshAsset>(*sheet());
    for (auto& vertex : missing_normals->vertices) {
        vertex.normal = {};
    }
    surface.mesh = missing_normals;
    check({0, 0, -1}, "Missing vertex normals retain the geometric fallback");

    surface.mesh = sheet();
    test::set_scale(surface, {1, 1, 1});
    world.camera.position.x = 0;
    material.bump_texture.image = image(1.2F, -.65F, -.3F);
    auto const base = normalized({-.5 * 1.2 / 2, .5 * .65 / 2, -1});
    auto       normal_map = std::make_shared<assets::ImageAsset>();
    normal_map->encoded = platform::encode_pfm({.width = 1U, .height = 1U, .pixels = {.8F, .5F, .9F, 1}});
    material.normal_texture.image = normal_map;
    material.normal_texture.color_space = assets::TextureColorSpace::Linear;
    auto const tangent = normalized({1 - base[0] * base[0], -base[0] * base[1], -base[0] * base[2]});
    check(normalized({.6 * tangent[0] + .8 * base[0], .6 * tangent[1] + .8 * base[1], .6 * tangent[2] + .8 * base[2]}),
          "Tangent normal maps layer over the physically bumped base");
}
} // namespace

TEST(RendererBumpMappingGpu, Contracts) {
    tajs::test::TestDirectory temp;
    auto                      validation = tajs::test::validation();
    verify_native(temp.path());
    graphics::Device device(validation);
    verify_rendering(device, tajs::test::shader_assets());
    device.wait_idle();
    std::cout << "Native bump inheritance, signed physical heights, UV transforms and VisBuffer/software ray normals passed.\n";
}

namespace {
using namespace tajs::renderer;
constexpr std::array relief_modes{ReliefMode::Current, ReliefMode::Limited, ReliefMode::Metric, ReliefMode::Shadowed,
                                  ReliefMode::Connected};

assets::TextureBinding linear_map(core::LinearImage const& pixels) {
    auto img = std::make_shared<assets::ImageAsset>();
    img->encoded = platform::encode_pfm(pixels);
    assets::TextureBinding binding;
    binding.image = img;
    binding.color_space = assets::TextureColorSpace::Linear;
    binding.address_u = binding.address_v = assets::TextureAddress::Clamp;
    binding.generate_mips = false;
    return binding;
}

void profile_maps(assets::SurfaceMaterial& material, unsigned row, bool invert) {
    // Texel centers include both crests. The floor is exactly one metre
    // below the hit. Rows 2 and 3 swap the same one-metre glossy strip.
    constexpr unsigned size = 1024;
    core::LinearImage  heights{size + 1, 4, {}}, parameters{size, 4, {}};
    double const       split = row == 0 ? 4. : 3.;
    for (unsigned y = 0; y < 4; ++y) {
        for (unsigned i = 0; i <= size; ++i) {
            double const x = 8. * i / size;
            float const  depth = float(std::min({1., x, 8. - x, std::abs(x - split)}));
            float const  h = invert ? depth : 1 - depth;
            heights.pixels.append_range(std::array{h, h, h, 1.F});
            if (i < size) {
                bool const glossy = (row == 2 && x >= 5 && x < 6) || (row == 3 && x >= 1 && x < 2);
                parameters.pixels.append_range(std::array{1.F, glossy ? .25F : .5F, 1.F, 1.F});
            }
        }
    }
    material.bump_texture = linear_map(heights);
    material.bump_texture.transform.scale[0] = float(size) / (size + 1);
    material.bump_texture.transform.offset[0] = .5F / (size + 1);
    material.bump_scale = invert ? -1.F : 1.F;
    material.roughness = material.metallic = 1;
    material.base_color = {1, 1, 1};
    material.metallic_roughness_texture = linear_map(parameters);
}

TEST(RendererReliefGpu, OpeningAndRoughness) {
    graphics::Device   device(test::validation());
    Renderer           viewer(device, test::shader_assets());
    constexpr unsigned columns = 1024, rows = 12;
    viewer.resize(columns, rows);
    auto  world = test::world();
    auto& camera = world.camera;
    camera.position = {24, 0, -12};
    camera.yaw = -std::atan(2.F);
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = 8 / std::sqrt(5.F);
    camera.orthographic_height_m = camera.orthographic_width_m * rows / columns;
    camera.far_distance_m = 50;
    auto& sun = world.lights.front();
    sun.entity = 90;
    sun.properties.color = {1, 1, 1};
    sun.properties.direction = {-2, 0, -1};
    sun.properties.intensity = 1;
    sun.properties.shadows = true;
    auto& receiver = world.sections.emplace_back(test::section(73));
    receiver.mesh = sheet();
    receiver.authored_outward_normals = false;
    test::set_scale(receiver, {4, 2, 1});
    FrameOptions frame{.technique = Technique::RayTraced, .ambient_occlusion = false};
    frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
    frame.transmission = frame.participating_media = false;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.capture_guides = true;
    select_frame_output(frame, Output::DirectSpecular);
    std::array<double, relief_modes.size()> positive{};
    for (unsigned row : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u}) {
        auto& m = receiver.material;
        profile_maps(m, row == 4 ? 2 : row, row == 4);
        if (row == 5) {
            m.bump_scale = 0;
        } else if (row == 6) {
            m.bump_texture = {};
        } else if (row == 7) {
            m.bump_texture.transform.scale = {0, 1};
        }
        test::publish(viewer, world, true);
        // Flat portion at v=(2,0,1)/sqrt(5), mirrored light. Only
        // the final eighth can see both directions on the unequal floor.
        double const       alpha = (row == 2 || row == 4) ? .0625 : .25;
        double const       c = 1 / std::sqrt(5.);
        double const       expected = c * test::reflection::ggx_control(alpha, c, c, c).brdf;
        std::vector<float> baseline;
        for (auto mode : relief_modes) {
            auto const k = static_cast<unsigned>(mode);
            bool const tests_sun = mode == ReliefMode::Shadowed || mode == ReliefMode::Connected;
            SCOPED_TRACE(std::format("row={} {}", row, relief_names[k]));
            frame.normal_comparison.relief = mode;
            viewer.draw(camera, frame);
            ASSERT_EQ(viewer.frame_plan().effective.normal_comparison.relief, mode);
            ASSERT_EQ(viewer.frame_plan().visibility.effective, FrameProvider::RayTracedShadows);
            auto const ids = viewer.capture_surface_ids();
            auto const image = viewer.capture_linear(Output::DirectSpecular);
            auto const guides = viewer.capture_linear(Output::Normals);
            if (mode == ReliefMode::Current) {
                baseline = image.pixels;
            }
            if (row >= 5) {
                EXPECT_TRUE(image.pixels == baseline);
            }
            unsigned                missed = 0, lit = 0, interior = 0;
            std::string             leaks;
            std::array<unsigned, 4> cuts{};
            double                  sum = 0;
            for (unsigned x = 0; x < columns; ++x) {
                unsigned const pixel = columns * (rows / 2) + x;
                ASSERT_EQ(ids.pixels.at(pixel), 73u);
                double const value = image.pixels.at(4 * pixel);
                ASSERT_TRUE(std::isfinite(value) && value >= 0.);
                sum += value / columns;
                bool const visible = row != 0 && x >= 896;
                lit += value > 1e-5;
                if (visible != (value > 1e-5)) {
                    ++missed;
                    // Count each boundary independently, including both sides
                    // of the middle crest. No interior leak is acceptable.
                    unsigned const crest = row == 0 ? 512 : 384;
                    if (x < 2) {
                        ++cuts[0];
                    } else if (x >= crest - 2 && x < crest + 2) {
                        ++cuts[1];
                    } else if (row != 0 && x >= 894 && x < 898) {
                        ++cuts[2];
                    } else if (x >= 1022) {
                        ++cuts[3];
                    } else {
                        ++interior;
                    }
                    if (tests_sun && row < 5 && missed <= 16) {
                        leaks += std::format(" {}", x);
                    }
                }
                if (visible && value > 1e-5 && x >= 898 && x < 1022) {
                    interior += std::abs(value - expected) > .005 * expected + 1e-5;
                }
            }
            if (row == 2) {
                positive[k] = sum;
                if (tests_sun) {
                    auto off = frame;
                    off.technique = Technique::Off;
                    viewer.draw(camera, off);
                    auto const without_shadows = viewer.capture_linear(Output::DirectSpecular);
                    off.normal_comparison.relief = ReliefMode::Metric;
                    viewer.draw(camera, off);
                    EXPECT_TRUE(viewer.capture_linear(Output::DirectSpecular).pixels == without_shadows.pixels);
                }
                if (mode == ReliefMode::Metric || tests_sun) {
                    EXPECT_NEAR(guides.pixels.at(4 * (columns * (rows / 2) + 960) + 3), .25, .002);
                }
            }
            if (row == 4) {
                EXPECT_NEAR(sum, positive[k], .0001);
            }
            if (row < 5 && tests_sun) {
                EXPECT_EQ(interior, 0u) << leaks;
                for (auto count : cuts) {
                    EXPECT_LE(count, 2u) << leaks;
                }
                if (!leaks.empty()) {
                    std::cout << "First support misses at" << leaks << '\n';
                }
            }
            if (row == 1 && mode == ReliefMode::Metric) {
                EXPECT_GT(missed, 64u);
            }
            std::cout << std::format("Profile row={} mode={} mean={} lit={} support_misses={} interior_misses={}\n", row, relief_names[k],
                                     sum, lit, missed, interior);
        }
    }
}

// A pinned, unrescaled R crop. The source scene's object and UV metrics
// are not those of this benchmark wall. Sweep physical scales explicitly.
constexpr unsigned grid = 65;
core::LinearImage crop_height(core::LinearImage const& source, bool stress) {
    // The second tile maximizes the sum of absolute mixed differences
    // on a 64-pixel grid. Only twelve cells differ even there.
    unsigned const    left = stress ? 64 : 2016, top = stress ? 512 : 2016;
    core::LinearImage crop{grid, grid, {}};
    std::uint64_t     signature = 14695981039346656037ULL;
    for (unsigned y = 0; y < grid; ++y) {
        for (unsigned x = 0; x < grid; ++x) {
            float const h = source.pixels[4 * ((top + y) * source.width + left + x)];
            signature = (signature ^ static_cast<unsigned>(std::lround(h * 65535))) * 1099511628211ULL;
            crop.pixels.append_range(std::array{h, h, h, 1.F});
        }
    }
    // Two WIC gray-to-RGBA samples at (111,512..513) decode as 13506
    // instead of the source 13507. Pin both known sequences, and use
    // exactly the same decoded crop on each side of the experiment.
    if (stress) {
        std::cout << std::format("Stress decoded {:x}\n", signature);
        require(signature == 0xed913bb633098bdaULL || signature == 0x90751502b52d4310ULL, "Lab stress crop changed");
    } else {
        require(signature == 0xfe2898e63948d7d0ULL, "Lab height crop changed");
    }
    return crop;
}

std::shared_ptr<assets::MeshAsset const> measured_panel(core::LinearImage const& crop, float scale) {
    // Match the material's chart at the sample centers, with independent
    // displaced vertices and smooth normals from the metric height samples.
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-5, -2.5F, 0};
    mesh->max = {5, 2.5F, scale};
    auto const z = [&](int x, int y) {
        int const last = grid - 1;
        return scale * (1 - crop.pixels[4 * (std::clamp(x, 0, last) + grid * std::clamp(y, 0, last))]);
    };
    for (int y = 0; y < int(grid); ++y) {
        for (int x = 0; x < int(grid); ++x) {
            float const u = float(x) / (grid - 1), v = float(y) / (grid - 1);
            auto const n = normalized({(z(x + 1, y) - z(x - 1, y)) * (grid - 1) / 20., (z(x, y + 1) - z(x, y - 1)) * (grid - 1) / 10., -1});
            mesh->vertices.push_back({.position = {10 * u - 5, 5 * v - 2.5F, z(x, y)},
                                      .normal = {float(n[0]), float(n[1]), float(n[2])},
                                      .uv = {u, v},
                                      .tangent = {1, 0, 0, -1}});
            if (x + 1 < int(grid) && y + 1 < int(grid)) {
                unsigned const i = unsigned(y) * grid + unsigned(x);
                mesh->indices.insert(mesh->indices.end(), {i, i + grid, i + 1, i + 1, i + grid, i + grid + 1});
            }
        }
    }
    return mesh;
}

struct ReliefCapture {
    platform::LinearImage image;
    SurfaceIdImage        ids;
};

// Keep light evaluation separate from the decision to block a connection.
ReliefCapture direct_capture(Renderer& viewer, scene::RenderWorldSnapshot const& world, ReliefMode mode, bool shadows,
                             Output output = Output::DirectSpecular) {
    FrameOptions frame{.technique = shadows ? Technique::RayTraced : Technique::Off, .ambient_occlusion = false};
    frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
    frame.transmission = frame.participating_media = false;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.normal_comparison.relief = mode;
    select_frame_output(frame, output);
    viewer.draw(world.camera, frame);
    auto const& plan = viewer.frame_plan();
    require(plan.available() && test::visibility_buffer.matches(plan) && plan.effective.normal_comparison.relief == mode &&
                plan.visibility.effective == (shadows ? FrameProvider::RayTracedShadows : FrameProvider::UnoccludedLights),
            "Expected raster lighting with the selected visibility provider");
    bool const sun = world.lights.front().kind == scene::LightKind::Directional;
    EXPECT_EQ(plan.executes(Stage::Visibility), shadows && sun);
    EXPECT_EQ(plan.trace_local_shadows, shadows && (!sun || world.lights.size() > 1));
    EXPECT_FALSE(plan.executes(Stage::Shadow) || plan.executes(Stage::LocalShadows));
    if (!shadows || mode == ReliefMode::Connected) {
        EXPECT_FALSE(plan.executes(Stage::LocalShadowMask));
        EXPECT_EQ(includes(plan.pass(Stage::Lighting).reads, FrameProduct::RayScene), shadows);
    }
    return {viewer.capture_linear(output), viewer.capture_surface_ids()};
}

// Orthographic view along -Z. The recessed chart has no material variation.
// The only possible change to unoccluded light is its connection to the hit.
double clear_specular(bool spot, double x, double z, double nx = 0.) {
    double const d2 = (3 - x) * (3 - x) + (4 + z) * (4 + z);
    double const cosine = spot ? (4 + z) / std::sqrt(d2) : .8;
    double const t = std::clamp((cosine - .5) / (std::sqrt(.75) - .5), 0., 1.);
    double const incident = spot ? 8 * t * t * (3 - 2 * t) / d2 : 1.;
    double const nv = std::sqrt(1 - nx * nx);
    double const nl = nv * cosine + nx * std::sqrt(1 - cosine * cosine);
    return incident * nl * test::reflection::ggx_control(.25, nv, nl, std::sqrt((1 + cosine) / 2)).brdf;
}

void connection_light(scene::RenderWorldSnapshot& world, bool spot) {
    auto& light = world.lights.front();
    light.entity = 90;
    light.position = {3, 0, -4};
    light.properties.color = {1, 1, 1};
    light.properties.inner_degrees = 30;
    light.properties.outer_degrees = 60;
    light.properties.range = 10;
    light.properties.shadows = true;
    light.kind = spot ? scene::LightKind::Spot : scene::LightKind::Directional;
    light.properties.direction = spot ? DirectX::XMFLOAT3{0, 0, 1} : DirectX::XMFLOAT3{3, 0, -4};
    light.properties.intensity = spot ? 8.F : 1.F;
}

// Cross position with an authored shading direction. All vertices stay
// coplanar, so the geometric normal and geometric side never follow the tilt.
TEST(RendererReliefGpu, PositionAndShadingNormal) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(33, 33);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 1;
    auto& wall = world.sections.emplace_back(test::section(73));
    wall.authored_outward_normals = false;
    wall.material.base_color = {1, 1, 1};
    wall.material.metallic = 1;
    wall.material.roughness = .5F;
    for (bool spot : {true, false}) {
        connection_light(world, spot);
        std::array<double, 4> sample{};
        for (unsigned i = 0; i < 4; ++i) {
            double const z = (i & 1u) ? .6 : 0;
            double const nx = (i & 2u) ? .3 : 0;
            auto         mesh = std::make_shared<assets::MeshAsset>(*sheet());
            for (auto& vertex : mesh->vertices) {
                vertex.normal = {float(nx), 0, -float(std::sqrt(1 - nx * nx))};
            }
            wall.mesh = mesh;
            test::set_translation(wall, {0, 0, float(z)});
            test::publish(viewer, world, true);
            auto const         result = direct_capture(viewer, world, ReliefMode::Current, false);
            constexpr unsigned center = 33 * 33 / 2;
            ASSERT_EQ(result.ids.pixels[center], 73u);
            auto const expected = clear_specular(spot, 0, z, nx);
            sample[i] = result.image.pixels[4 * center];
            for (unsigned c = 0; c < 3; ++c) {
                EXPECT_NEAR(result.image.pixels[4 * center + c], expected, .005 * expected + 1e-5);
            }
        }
        for (unsigned i : {0u, 2u}) {
            if (spot) {
                EXPECT_GT(std::abs(sample[i + 1] - sample[i]), .01 * sample[i]);
            } else {
                EXPECT_NEAR(sample[i + 1], sample[i], 1e-5);
            }
        }
        EXPECT_GT(std::abs(sample[2] - sample[0]), .1 * sample[0]);
        // Keep the last recessed sample visible to the camera. A retained,
        // two-sided plane between it and the light is a different caster.
        auto  retained = world;
        auto& proxy = retained.sections.emplace_back(test::section(74));
        proxy.mesh = sheet();
        proxy.readers.camera = false;
        proxy.authored_outward_normals = false;
        proxy.material.double_sided = true;
        for (bool casts : {false, true, false}) {
            proxy.casts_shadows = casts;
            test::publish(viewer, retained, true);
            auto const         lit = direct_capture(viewer, retained, ReliefMode::Current, true);
            constexpr unsigned center = 33 * 33 / 2;
            ASSERT_EQ(lit.ids.pixels[center], 73u);
            EXPECT_NEAR(lit.image.pixels[4 * center], casts ? 0. : sample[3], 1e-5);
        }
        std::cout << std::format("Cross spot={} flat={} recessed={} tilted={} both={} interaction={}\n", spot, sample[0], sample[1],
                                 sample[2], sample[3], sample[3] - sample[2] - sample[1] + sample[0]);
    }
}

TEST(RendererReliefGpu, RecessedLightConnection) {
    graphics::Device   device(test::validation());
    Renderer           viewer(device, test::shader_assets());
    constexpr unsigned columns = 1024, rows = 9;
    viewer.resize(columns, rows);
    auto  world = test::world();
    auto& camera = world.camera;
    camera.position = {0, 0, -6};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = 2;
    camera.orthographic_height_m = 2.F * rows / columns;
    world.sections = {test::section(73), test::section(74)};
    auto& wall = world.sections[0];
    auto& shutter = world.sections[1];
    wall.mesh = shutter.mesh = sheet();
    wall.authored_outward_normals = shutter.authored_outward_normals = false;
    shutter.material.double_sided = true;
    test::set_scale(shutter, {.12F, 1, 1});
    wall.material.base_color = {1, 1, 1};
    wall.material.metallic = 1;
    wall.material.roughness = .5F;
    auto const black = linear_map({2, 2, std::vector<float>(16, 0)});
    struct Stop {
        float x, z;
    };
    for (bool spot : {true, false}) {
        connection_light(world, spot);
        // Use the ordinary evaluator for both geometry and the unshifted plane.
        for (unsigned index = 0; index <= relief_modes.size(); ++index) {
            bool const  displaced = index == relief_modes.size();
            auto const  mode = displaced ? ReliefMode::Current : relief_modes[index];
            bool const  recessed = displaced || mode == ReliefMode::Connected;
            float const z = recessed ? .6F : 0.F;
            test::set_translation(wall, {0, 0, displaced ? z : 0.F});
            wall.material.bump_texture = displaced ? assets::TextureBinding{} : black;
            wall.material.bump_scale = displaced ? 0.F : .6F;
            test::set_translation(shutter, {5, 0, -2});
            test::publish(viewer, world, true);
            auto const clear = direct_capture(viewer, world, mode, false);
            auto const label = displaced ? "geometry" : relief_names[static_cast<unsigned>(mode)];
            for (auto stop : {Stop{1.5F, -2}, Stop{1.8F, -2}, Stop{3.75F, -5}, Stop{5, -2}}) {
                SCOPED_TRACE(std::format("spot={} {} x={} z={}", spot, label, stop.x, stop.z));
                test::set_translation(shutter, {stop.x, 0, stop.z});
                test::publish(viewer, world, true);
                auto const lit = direct_capture(viewer, world, mode, true);
                ASSERT_TRUE(lit.ids.pixels == clear.ids.pixels);
                unsigned blocked = 0, wrong = 0, clear_misses = 0, left = 0, right = 0;
                double   total = 0, error = 0;
                for (unsigned i = 0; i < columns; ++i) {
                    double const   x = (i + .5) * 2 / columns - 1;
                    unsigned const p = columns * (rows / 2) + i;
                    ASSERT_EQ(clear.ids.pixels[p], 73u);
                    double const expected = clear_specular(spot, x, z);
                    double const target = clear_specular(spot, x, .6);
                    double const value = clear.image.pixels[4 * p];
                    total += target;
                    error += std::abs(value - target);
                    clear_misses += std::abs(value - target) > .005 * target + 1e-5;
                    bool const dark = lit.image.pixels[4 * p] < expected * .5;
                    auto const intercept = [&](double depth) { return x + (depth - stop.z) * (spot ? (3 - x) / (4 + depth) : .75); };
                    auto const covered = [&](double depth) { return (!spot || stop.z > -4) && std::abs(intercept(depth) - stop.x) < .12; };
                    blocked += dark;
                    wrong += dark != covered(.6);
                    if (dark != covered(z)) {
                        // Width of two camera pixels projected to the shutter.
                        double const width = 4. / columns * (spot ? (4 + stop.z) / (4 + z) : 1.);
                        ASSERT_LE(std::abs(std::abs(intercept(z) - stop.x) - .12), width) << i;
                        ++(intercept(z) < stop.x ? left : right);
                    }
                    for (unsigned c = 0; c < 3; ++c) {
                        ASSERT_NEAR(clear.image.pixels[4 * p + c], expected, .005 * expected + 1e-5) << i;
                        double const response = dark ? 0. : expected;
                        ASSERT_NEAR(lit.image.pixels[4 * p + c], response, .005 * response + 1e-5) << i;
                    }
                }
                EXPECT_LE(left, 2u);
                EXPECT_LE(right, 2u);
                if (!recessed && stop.x < 2) {
                    EXPECT_GT(wrong, 100u);
                }
                if (!recessed && spot) {
                    EXPECT_GT(clear_misses, 100u);
                }
                std::cout << std::format(
                    "Connection spot={} surface={} shutter={} clear_relative={} clear_misses={} blocked={} edge_misses={} displaced_misses={} mask={} inline={}\n",
                    spot, label, stop.x, error / total, clear_misses, blocked, left + right, wrong,
                    viewer.frame_plan().executes(Stage::LocalShadowMask), viewer.frame_plan().inline_local_shadows());
            }
        }
    }
}

// Follow the centre ray across the diagonal of the two-triangle chart.
// A jump to the exit misses the first shutter. Ignoring the source row
// also misses a folded part of the very same mesh.
TEST(RendererReliefGpu, ProxyCrossing) {
    graphics::Device   device(test::validation());
    Renderer           viewer(device, test::shader_assets());
    constexpr unsigned size = 129, center = size * size / 2;
    viewer.resize(size, size);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 2;
    world.sections = {test::section(73), test::section(74)};
    auto& wall = world.sections[0];
    auto& shutter = world.sections[1];
    wall.mesh = shutter.mesh = sheet();
    wall.authored_outward_normals = shutter.authored_outward_normals = false;
    wall.material.double_sided = shutter.material.double_sided = true;
    wall.material.metallic = 1;
    wall.material.base_color = {1, 1, 1};
    wall.material.roughness = .5F;
    wall.material.bump_texture = linear_map({2, 2, std::vector<float>(16, 0)});
    wall.material.bump_scale = .6F;
    shutter.readers.camera = false;
    test::set_scale(shutter, {.08F, .25F, 1});
    connection_light(world, false);
    auto const sample = [&](bool blocked) {
        test::publish(viewer, world, true);
        auto const current = direct_capture(viewer, world, ReliefMode::Current, false);
        auto const depth = viewer.capture_linear(Output::Depth);
        auto const clear = direct_capture(viewer, world, ReliefMode::Connected, false);
        auto const lit = direct_capture(viewer, world, ReliefMode::Connected, true);
        ASSERT_TRUE(current.ids.pixels == lit.ids.pixels);
        ASSERT_TRUE(depth.pixels == viewer.capture_linear(Output::Depth).pixels);
        ASSERT_EQ(lit.ids.pixels[center], 73u);
        auto const value = clear.image.pixels[4 * center];
        ASSERT_GT(value, .001F);
        EXPECT_NEAR(lit.image.pixels[4 * center], blocked ? 0.F : value, .005F * value + 1e-5F);
    };
    for (float z : {.3F, .001F, 0.F, -.001F, -.3F}) {
        SCOPED_TRACE(z);
        test::set_translation(shutter, {.75F * (.6F - z), 0, z});
        sample(true);
    }
    shutter.casts_shadows = false;
    sample(false);
    // At z=0 the extra patch shares the row and plane but its UV chart
    // differs. At the other depths align its UVs to test the plane guard.
    for (float z : {.3F, 0.F, -.01F}) {
        SCOPED_TRACE(z);
        auto       folded = std::make_shared<assets::MeshAsset>(*sheet());
        auto const patch = sheet();
        for (auto v : patch->vertices) {
            v.position.x = .75F * (.6F - z) + .08F * v.position.x;
            v.position.z = z;
            if (z != 0.F)
                v.uv.x = .725F;
            folded->vertices.push_back(v);
        }
        for (auto i : patch->indices)
            folded->indices.push_back(i + 4);
        folded->min.z = std::min(z, 0.F);
        folded->max.z = std::max(z, 0.F);
        wall.mesh = folded;
        sample(true);
    }

    // The light lies inside the recess. The ray advances 0.15 m in X
    // before reaching it and 0.30 m if incorrectly extended to the plane.
    wall.mesh = sheet();
    connection_light(world, true);
    world.lights.front().position = {.15F, 0, .3F};
    world.lights.front().properties.range = .4F;
    shutter.casts_shadows = true;
    test::set_translation(shutter, {.075F, 0, .45F});
    sample(true);
    test::set_translation(shutter, {.225F, 0, .15F});
    sample(false);
    for (float ridge : {.22F, .08F}) {
        core::LinearImage height_field{257, 2, {}};
        for (unsigned i = 0; i < 514; ++i) {
            float const h = std::abs((float(i % 257) - 128) / 128 - ridge) < .025F ? 1.F : 0.F;
            height_field.pixels.append_range(std::array{h, h, h, 1.F});
        }
        wall.material.bump_texture = linear_map(height_field);
        sample(ridge < .15F);
    }

    // A hard map stores the nearest surface from the sun. Observe the
    // recessed mesh with the shutter alone, then behind a retained plane.
    connection_light(world, false);
    wall.material.bump_texture = {};
    wall.material.bump_scale = 0;
    test::set_translation(wall, {0, 0, .6F});
    test::set_translation(shutter, {.225F, 0, .3F});
    auto& proxy = world.sections.emplace_back(test::section(75));
    proxy.mesh = sheet();
    proxy.readers.camera = false;
    proxy.material.double_sided = true;
    proxy.authored_outward_normals = false;
    FrameOptions frame{.technique = Technique::Hard, .ambient_occlusion = false};
    frame.normal_comparison.relief = ReliefMode::Connected;
    // Receiver depth diagnostics require Lighting. Isolate direct specular
    // through the contribution settings on both draws.
    select_frame_output(frame, Output::Lighting);
    frame.direct_diffuse = frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
    frame.transmission = frame.participating_media = false;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    std::array<float, 4> levels{}, depths{};
    for (unsigned bits = 0; bits < 4; ++bits) {
        proxy.casts_shadows = (bits & 2) != 0;
        world.sections[1].casts_shadows = (bits & 1) != 0;
        test::publish(viewer, world, true);
        viewer.draw(world.camera, frame);
        auto const& plan = viewer.frame_plan();
        ASSERT_EQ(plan.visibility.effective, FrameProvider::HardShadows);
        ASSERT_EQ(plan.effective.normal_comparison.relief, ReliefMode::Current);
        ASSERT_EQ(viewer.capture_surface_ids().pixels[center], 73u);
        levels[bits] = viewer.capture_linear(Output::Lighting).pixels[4 * center];
        auto probe = frame;
        probe.normal_comparison = {};
        probe.shadow_receiver = ShadowReceiverRequest{size / 2, size / 2, 0};
        viewer.draw(world.camera, probe);
        EXPECT_FLOAT_EQ(viewer.capture_linear(Output::Lighting).pixels[4 * center], levels[bits]);
        auto const witness = viewer.shadow_receiver(*probe.shadow_receiver);
        ASSERT_TRUE(witness && witness->receiver);
        ASSERT_EQ(witness->source, ReceiverSource::Map);
        ASSERT_EQ(witness->sample.comparison.w, 1.F);
        depths[bits] = witness->sample.comparison.z;
    }
    std::cout << std::format("Hard depth clear={} shutter={} proxy={} both={}\n", depths[0], depths[1], depths[2], depths[3]);
    EXPECT_LT(depths[2], depths[1]);
    EXPECT_FLOAT_EQ(depths[2], depths[3]);
    std::cout << std::format("Hard receiver clear={} shutter={} proxy={} both={}\n", levels[0], levels[1], levels[2], levels[3]);
    EXPECT_GT(levels[0], .001F);
    for (unsigned i = 1; i < 4; ++i)
        EXPECT_NEAR(levels[i], 0., 1e-5);
}

// Hold the camera population fixed. First allow only the receiver to
// cast, then measure what external casters remove from the remaining light.
struct ConnectionImages {
    ReliefCapture clear, receiver, all;
};

ConnectionImages light_connections(Renderer& viewer, scene::RenderWorldSnapshot world, ReliefMode mode) {
    test::publish(viewer, world, true);
    auto clear = direct_capture(viewer, world, mode, false);
    auto all = direct_capture(viewer, world, mode, true);
    for (std::size_t i = 1; i < world.sections.size(); ++i) {
        world.sections[i].casts_shadows = false;
    }
    test::publish(viewer, world, true);
    auto receiver = direct_capture(viewer, world, mode, true);
    require(clear.ids.pixels == receiver.ids.pixels && clear.ids.pixels == all.ids.pixels, "Shadow participation changed a camera hit");
    return {std::move(clear), std::move(receiver), std::move(all)};
}

Vector rgb(platform::LinearImage const& image, std::size_t p) {
    auto const* v = image.pixels.data() + 4 * p;
    return {v[0], v[1], v[2]};
}

// An open sheet has no side walls. For N=-Z the relief top is z=0.
// Only ordinary positive displacement needs a base translated to z=scale.
// Duplicate seam vertices to preserve the two opposite tangent directions.
TEST(RendererReliefGpu, DisplacementAndChartBoundaries) {
    graphics::Device   device(test::validation());
    Renderer           viewer(device, test::shader_assets());
    constexpr unsigned columns = 1024, rows = 9, mid = columns * (rows / 2);
    viewer.resize(columns, rows);
    enum class Panel { Analytic, Displaced, Connected, Recessed, Inverted };
    for (bool ramp : {false, true}) {
        for (auto kind : {Panel::Analytic, Panel::Displaced, Panel::Connected, Panel::Recessed, Panel::Inverted}) {
            bool const relief = kind == Panel::Connected;
            bool const recessed = kind == Panel::Recessed || kind == Panel::Inverted;
            bool const displaced = kind == Panel::Displaced || recessed;
            SCOPED_TRACE(std::format("ramp={} kind={}", ramp, int(kind)));
            auto world = test::world();
            connection_light(world, false);
            auto& camera = world.camera;
            camera.projection_kind = scene::CameraProjection::Orthographic;
            camera.orthographic_width_m = 4;
            camera.orthographic_height_m = 4.F * rows / columns;
            auto& wall = world.sections.emplace_back(test::section(73));
            auto  mesh = std::make_shared<assets::MeshAsset>();
            mesh->min = {-1, -1, 0};
            mesh->max = {1, 1, .5F};
            mesh->texcoord_mask = 1;
            auto const quad = sheet();
            for (float side : {-1.F, 1.F}) {
                auto const start = unsigned(mesh->vertices.size());
                for (auto v : quad->vertices) {
                    v.position.x = (side + v.position.x) * .5F;
                    v.uv.x = 1 - std::abs(v.position.x);
                    v.tangent = {-side, 0, 0, side};
                    if (kind == Panel::Analytic) {
                        v.position.z = .25F + (ramp ? .125F : 0.F) * std::abs(v.position.x);
                        if (ramp) {
                            auto const n = normalized({side * .125, 0, -1});
                            v.normal = {float(n[0]), 0, float(n[2])};
                        }
                    }
                    mesh->vertices.push_back(v);
                }
                for (auto i : quad->indices) {
                    mesh->indices.push_back(start + i);
                }
            }
            wall.mesh = mesh;
            wall.authored_outward_normals = false;
            auto& m = wall.material;
            m.base_color = {1, 1, 1};
            m.roughness = .5F;
            m.metallic = 1;
            m.double_sided = true;
            if (kind != Panel::Analytic) {
                float const edge = !ramp ? .5F : kind == Panel::Inverted ? .75F : .25F;
                m.bump_texture = linear_map({2, 1, {edge, 0, 0, 1, .5F, 0, 0, 1}});
                m.bump_texture.transform.scale = {.5F, 1};
                m.bump_texture.transform.offset = {.25F, 0};
                m.bump_scale = kind == Panel::Inverted ? -.5F : .5F;
                m.recessed_displacement = recessed;
                if (displaced) {
                    m.displacement_steps = 3;
                }
                if (kind == Panel::Displaced) {
                    test::set_translation(wall, {0, 0, .5F});
                }
            }
            test::publish(viewer, world, true);
            auto const work = viewer.mesh_displacement();
            EXPECT_EQ(work.displaced_sections, displaced ? 1u : 0u);
            EXPECT_EQ(work.displaced_triangles, displaced ? 256u : 0u);
            // Rays through either chart stop before the raised sheet or
            // intersect only the expected surface, never both.
            for (float x : {-.5F, .5F}) {
                auto const trace = [&](float z) { return viewer.trace_shadow_segment({x, 0, z - .01F}, {x, 0, z + .01F}).status; };
                EXPECT_EQ(trace(0), relief ? ShadowSegmentStatus::Blocked : ShadowSegmentStatus::Clear);
                EXPECT_EQ(trace(ramp ? .3125F : .25F), relief ? ShadowSegmentStatus::Clear : ShadowSegmentStatus::Blocked);
            }
            // Leave Connected selected on the recessed products. Published
            // geometry must consume the height once, including at the seam.
            auto const   mode = relief || recessed ? ReliefMode::Connected : ReliefMode::Current;
            double const edge_z = ramp ? .375 : .25;
            for (float sign : {-1.F, 1.F}) {
                camera.position = {-3 * sign, 0, -4};
                camera.yaw = std::atan(.75F * sign);
                auto const hit = direct_capture(viewer, world, mode, false);
                auto const depth = viewer.capture_linear(Output::Depth);
                viewer.draw(camera, geometry_fixture_options(Output::WorldPosition));
                ASSERT_TRUE(viewer.capture_surface_ids().pixels == hit.ids.pixels);
                ASSERT_TRUE(viewer.capture_linear(Output::Depth).pixels == depth.pixels);
                auto const positions = viewer.capture_linear(Output::WorldPosition);
                unsigned   gained = 0, lost = 0;
                double     peak = 0;
                for (unsigned i = 0; i < columns; ++i) {
                    double const u = 4. * (i + .5) / columns - 2;
                    bool const   expected = std::abs(u + .6 * sign * edge_z) < .8;
                    bool const   covered = hit.ids.pixels[mid + i] == 73;
                    gained += covered && !expected;
                    lost += !covered && expected;
                    if (!covered)
                        continue;
                    auto const   p = rgb(positions, mid + i);
                    double const z = relief ? 0. : .25 + (ramp ? .125 : 0.) * std::abs(p[0]);
                    peak = std::max(peak, std::abs(p[2] - z));
                }
                std::cout << std::format("Contour ramp={} kind={} sign={} gained={} lost={} depth={} bytes={}\n", ramp, int(kind), sign,
                                         gained, lost, peak, work.derived_bytes);
                EXPECT_LT(peak, .0001);
                if (relief) {
                    EXPECT_GT(gained, 32u);
                    EXPECT_GT(lost, 32u);
                } else {
                    EXPECT_LE(gained + lost, 2u);
                }
            }
            camera.position = {0, 0, -4};
            camera.yaw = 0;
            auto const clear = direct_capture(viewer, world, mode, false);
            auto const lit = direct_capture(viewer, world, mode, true);
            unsigned   dark = 0;
            for (unsigned i = mid + 256; i < mid + 768; ++i) {
                ASSERT_EQ(clear.ids.pixels[i], 73u);
                ASSERT_GT(clear.image.pixels[4 * i], .001F);
                dark += lit.image.pixels[4 * i] < .5F * clear.image.pixels[4 * i];
            }
            std::cout << std::format("Seam ramp={} kind={} dark={}\n", ramp, int(kind), dark);
            if (!relief)
                EXPECT_EQ(dark, 0u);
            // Hide the panel only from the camera. The distant receiver
            // must still observe its silhouette along the sun direction.
            wall.readers.camera = false;
            auto& back = world.sections.emplace_back(test::section(74));
            back.mesh = quad;
            back.authored_outward_normals = false;
            back.material.roughness = .5F;
            back.material.metallic = 1;
            back.material.base_color = {1, 1, 1};
            test::set_scale(back, {3, 1, 1});
            test::set_translation(back, {0, 0, 1.5F});
            test::publish(viewer, world, true);
            auto const open = direct_capture(viewer, world, mode, false);
            auto const shadow = direct_capture(viewer, world, mode, true);
            unsigned   extra = 0, missing = 0;
            for (unsigned i = 0; i < columns; ++i) {
                double const x = 4. * (i + .5) / columns - 2;
                bool const   expected = std::abs(x + .75 * (1.5 - edge_z)) < 1;
                ASSERT_EQ(shadow.ids.pixels[mid + i], 74u);
                ASSERT_GT(open.image.pixels[4 * (mid + i)], .001F);
                bool const blocked = shadow.image.pixels[4 * (mid + i)] < .5F * open.image.pixels[4 * (mid + i)];
                extra += blocked && !expected;
                missing += !blocked && expected;
            }
            std::cout << std::format("External ramp={} kind={} extra={} missing={}\n", ramp, int(kind), extra, missing);
            if (relief) {
                EXPECT_GT(extra + missing, 60u);
            } else {
                EXPECT_LE(extra + missing, 2u);
            }
        }
    }
}

Vector difference(Vector a, Vector b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
double dot(Vector a, Vector b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
double length(Vector v) { return std::sqrt(dot(v, v)); }
Vector xyz(DirectX::XMFLOAT3 v) { return {v.x, v.y, v.z}; }

struct ReceiverSample {
    std::size_t pixel;
    Vector      plane, inferred, displaced, sampled;
    Vector      view, bumped, smooth, geometric;
};

// Emit chart coordinates and normalized recess through the real material
// lookup. This observes the sampled height, not the marcher's internal t.
std::vector<ReceiverSample> receiver_samples(Renderer& viewer, scene::RenderWorldSnapshot const& reference,
                                             scene::RenderWorldSnapshot mapped, core::LinearImage const& crop) {
    auto const& camera = mapped.camera;
    auto const  eye = xyz(camera.position);
    auto&       wall = mapped.sections.front();
    auto const  scale = wall.material.bump_scale;
    test::publish(viewer, reference, true);
    auto const attribute = [&](Output output) {
        viewer.draw(camera, geometry_fixture_options(output));
        return viewer.capture_linear(output);
    };
    auto const positions = attribute(Output::WorldPosition);
    auto const faces = attribute(Output::GeometricNormal);
    auto const mesh_ids = viewer.capture_surface_ids();
    auto       frame = geometry_fixture_options(Output::WorldPosition);
    frame.output = Output::Lighting;
    frame.capture_guides = true;
    frame.surface_emission = true;
    viewer.draw(camera, frame);
    auto const smooth = viewer.capture_linear(Output::Normals);
    auto       diagnostic = crop;
    for (unsigned y = 0; y < grid; ++y) {
        for (unsigned x = 0; x < grid; ++x) {
            auto const k = 4 * (y * grid + x);
            diagnostic.pixels[k] = float(x) / (grid - 1);
            diagnostic.pixels[k + 1] = float(y) / (grid - 1);
            diagnostic.pixels[k + 2] = 1 - crop.pixels[k];
        }
    }
    wall.material.emission = {1, 1, 1};
    wall.material.emissive_texture = linear_map(diagnostic);
    wall.material.emissive_texture.transform = wall.material.bump_texture.transform;
    test::publish(viewer, mapped, true);
    auto const planes = attribute(Output::WorldPosition);
    viewer.draw(camera, frame);
    auto const original = viewer.capture_linear(Output::Lighting);
    auto const plane_ids = viewer.capture_surface_ids();
    frame.normal_comparison.relief = ReliefMode::Shadowed;
    viewer.draw(camera, frame);
    require(viewer.frame_plan().effective.normal_comparison.relief == ReliefMode::Shadowed &&
                viewer.capture_surface_ids().pixels == plane_ids.pixels,
            "Expected metric lookup without changing geometry");
    auto const shifted = viewer.capture_linear(Output::Lighting);
    auto const normals = viewer.capture_linear(Output::Normals);
    // Subtracting before quantization and filtering need not equal
    // subtracting the sampled height. Observe both through the same lookup.
    wall.material.emissive_texture = wall.material.bump_texture;
    test::publish(viewer, mapped, true);
    viewer.draw(camera, frame);
    auto const                  heights_read = viewer.capture_linear(Output::Lighting);
    std::vector<ReceiverSample> samples;
    std::vector<double>         errors;
    double                      mean = 0, angle = 0, worst = 0, baseline = 0, unshifted = 0, projection = 0;
    unsigned                    exits = 0;
    for (std::size_t p = 0; p < plane_ids.pixels.size(); ++p) {
        if (plane_ids.pixels[p] != wall.id || mesh_ids.pixels[p] != wall.id) {
            continue;
        }
        auto const plane = rgb(planes, p), displaced = rgb(positions, p);
        auto const view = normalized(difference(eye, plane));
        auto const uv = rgb(original, p), hit = rgb(shifted, p);
        unshifted = std::max(unshifted, std::hypot(10 * uv[0] - 5 - plane[0], 5 * uv[1] - 2.5 - plane[1]));
        double const z = scale * hit[2];
        Vector const inferred{plane[0] + view[0] * z / view[2], plane[1] + view[1] * z / view[2], z};
        bool const   outside = std::abs(inferred[0]) > 5 || std::abs(inferred[1]) > 2.5;
        exits += outside;
        if (!outside) {
            projection = std::max(projection, std::hypot(10 * hit[0] - 5 - inferred[0], 5 * hit[1] - 2.5 - inferred[1]));
        }
        auto const   bumped = normalized(rgb(normals, p)), normal = normalized(rgb(smooth, p));
        double const degrees = std::acos(std::clamp(dot(bumped, normal), -1., 1.)) * 180 / std::numbers::pi;
        double const error = length(difference(displaced, inferred));
        require(std::isfinite(error) && std::isfinite(degrees) && z >= 0 && z <= scale, "Invalid receiver sample");
        mean += error;
        baseline += length(difference(displaced, plane));
        angle += degrees;
        worst = std::max(worst, degrees);
        errors.push_back(error);
        double const sampled_z = scale * (1. - heights_read.pixels[4 * p]);
        Vector const sampled{plane[0] + view[0] * sampled_z / view[2], plane[1] + view[1] * sampled_z / view[2], sampled_z};
        samples.push_back({p, plane, inferred, displaced, sampled, view, bumped, normal, normalized(rgb(faces, p))});
    }
    require(samples.size() > 10000, "Insufficient common receiver coverage");
    // Distinguish a disagreement between surfaces from a missed
    // intersection. Evaluate both interpolants at the very same XY.
    auto const heights = [&](Vector point) {
        double const   x = std::clamp((point[0] / 10 + .5) * (grid - 1), 0., double(grid - 1));
        double const   y = std::clamp((point[1] / 5 + .5) * (grid - 1), 0., double(grid - 1));
        unsigned const i = std::min(unsigned(x), grid - 2), j = std::min(unsigned(y), grid - 2);
        double const   u = x - i, v = y - j;
        auto const     at = [&](unsigned a, unsigned b) { return scale * (1. - crop.pixels[4 * ((j + b) * grid + i + a)]); };
        double const   a = at(0, 0), b = at(1, 0), c = at(0, 1), d = at(1, 1);
        double const   triangle = u + v <= 1 ? (1 - u - v) * a + u * b + v * c : (u + v - 1) * d + (1 - u) * c + (1 - v) * b;
        return std::pair{triangle, std::lerp(std::lerp(a, b, u), std::lerp(c, d, u), v)};
    };
    auto const& peak = samples[std::ranges::max_element(errors) - errors.begin()];
    auto const [triangle, bilinear] = heights(peak.displaced);
    std::cout << std::format("Peak x={} y={} triangle_residual={} bilinear_gap={} inferred_residual={}\n", peak.pixel % positions.width,
                             peak.pixel / positions.width, triangle - peak.displaced[2], bilinear - triangle,
                             heights(peak.inferred).second - peak.inferred[2]);
    std::ranges::sort(errors);
    auto const n = samples.size();
    EXPECT_LT(unshifted, .001);
    EXPECT_LT(mean / n, .001);
    EXPECT_GT(baseline / n, .01);
    std::cout << std::format(
        "Receiver n={} plane_m={} inferred_m={} p99_m={} max_m={} mean_deg={} max_deg={} unshifted_m={} projection_m={} exits={}\n", n,
        baseline / n, mean / n, errors[99 * n / 100], errors.back(), angle / n, worst, unshifted, projection, exits);
    return samples;
}

// The benchmark uses opaque, axis-aligned unit boxes. Intersect their
// analytic slabs with the open light segment, excluding the wall itself.
struct LightRay {
    Vector origin, direction;
    double limit;
};

double interval(LightRay ray, Vector center, Vector half, double bias = 0) {
    double lo = bias, hi = ray.limit - bias;
    for (unsigned a = 0; a < 3; ++a) {
        double const x = center[a] - ray.origin[a], d = ray.direction[a];
        if (d == 0) {
            if (std::abs(x) > half[a]) {
                return -std::numeric_limits<double>::infinity();
            }
            continue;
        }
        lo = std::max(lo, x / d - half[a] / std::abs(d));
        hi = std::min(hi, x / d + half[a] / std::abs(d));
    }
    return hi - lo;
}

bool blocks(LightRay ray, Vector center, Vector half) { return interval(ray, center, half) > 0; }

double blocker_span(LightRay ray, scene::RenderWorldSnapshot const& world, double bias = 0, double expansion = 0) {
    double span = -std::numeric_limits<double>::infinity();
    for (std::size_t i = 1; i < world.sections.size(); ++i) {
        auto const& m = world.sections[i].transform;
        auto const  half = .5 + expansion;
        span = std::max(span, interval(ray, {m._41, m._42, m._43}, {half * m._11, half * m._22, half * m._33}, bias));
    }
    return span;
}

bool external_blocker(LightRay ray, scene::RenderWorldSnapshot const& world) { return blocker_span(ray, world) > 0; }

bool crosses_proxy(LightRay ray) {
    if (ray.direction[2] >= 0) {
        return false;
    }
    double const t = -ray.origin[2] / ray.direction[2];
    return t > 0 && t < ray.limit && std::abs(ray.origin[0] + t * ray.direction[0]) < 5 &&
           std::abs(ray.origin[1] + t * ray.direction[1]) < 2.5;
}
LightRay connection(scene::EvaluatedLight const& light, Vector point) {
    if (light.kind == scene::LightKind::Directional) {
        return {point, normalized(xyz(light.properties.direction)), std::numeric_limits<double>::infinity()};
    }
    auto const delta = difference(xyz(light.position), point);
    return {point, normalized(delta), length(delta)};
}

// The independent reference is restricted to this isotropic, opaque
// metallic-roughness wall and the benchmark's sun and finite spots.
Vector highlight(LightRay ray, Vector view, Vector normal, Vector geometric, scene::EvaluatedLight const& light,
                 assets::SurfaceMaterial const& material) {
    auto const&  l = light.properties;
    double const nv = dot(normal, view), nl = dot(normal, ray.direction);
    if (nv <= 0 || nl <= 0 || dot(geometric, ray.direction) <= 0) {
        return {};
    }
    double energy = l.intensity;
    if (light.kind == scene::LightKind::Spot) {
        if (ray.limit >= l.range) {
            return {};
        }
        auto const   rad = std::numbers::pi / 180;
        double const outer = std::cos(l.outer_degrees * rad);
        double const t = std::clamp((-dot(xyz(l.direction), ray.direction) - outer) / (std::cos(l.inner_degrees * rad) - outer), 0., 1.);
        energy *= t * t * (3 - 2 * t) / (ray.limit * ray.limit);
    }
    auto const color = xyz(l.color);
    energy /= dot(color, {.2126, .7152, .0722});
    double const vh = std::sqrt((1 + dot(view, ray.direction)) * .5);
    double const alpha = double(material.roughness) * material.roughness;
    double const projected = nl * test::reflection::ggx_control(alpha, nv, nl, vh).brdf;
    auto const   base = xyz(material.base_color);
    Vector       result{};
    for (unsigned c = 0; c < 3; ++c) {
        double const f0 = std::lerp(.04, base[c], material.metallic);
        result[c] = energy * color[c] * projected * std::lerp(f0, 1., std::pow(1 - vh, 5));
    }
    return result;
}

// Hold the view ray and geometric side fixed across all six position
// and shading combinations. Exchange the geometric side last.
void replay(std::vector<ReceiverSample> const& samples, scene::RenderWorldSnapshot const& world,
            std::array<ConnectionImages, 3> const& views, bool outside, unsigned pose) {
    auto const&           material = world.sections.front().material;
    Vector const          face{0, 0, -1};
    std::array<double, 7> errors{};
    double                signal = 0, baseline = 0, check = 0, connected = 0;
    unsigned              tested = 0, sampled_miss = 0, missed = 0, displaced_miss = 0, original_miss = 0;
    unsigned              supported = 0, mesh_miss = 0, plane_miss = 0, wrong = 0, inferred_miss = 0, proxy = 0, otherwise_clear = 0;
    for (auto const& s : samples) {
        auto const p = s.pixel;
        require(views[0].clear.ids.pixels[p] == world.sections.front().id && views[1].clear.ids.pixels[p] == world.sections.front().id,
                "Receiver changed between diagnostic and lighting");
        std::array<Vector, 7> values{};
        for (auto const& light : world.lights) {
            std::array const rays{connection(light, s.plane), connection(light, s.inferred), connection(light, s.displaced)};
            auto const       response = [&](LightRay ray, Vector n, Vector g) { return highlight(ray, s.view, n, g, light, material); };
            std::array const h{response(rays[0], s.bumped, face),       response(rays[1], s.bumped, face),
                               response(rays[2], s.bumped, face),       response(rays[0], s.smooth, face),
                               response(rays[1], s.smooth, face),       response(rays[2], s.smooth, face),
                               response(rays[2], s.smooth, s.geometric)};
            for (unsigned k = 0; k < values.size(); ++k) {
                for (unsigned c = 0; c < 3; ++c) {
                    values[k][c] += h[k][c];
                }
            }
            if (world.lights.size() == 1 && views[0].receiver.image.pixels[4 * p] > 1e-5F &&
                views[1].receiver.image.pixels[4 * p] > 1e-5F) {
                ++supported;
                bool const plane = external_blocker(rays[0], world);
                bool const estimated = external_blocker(rays[1], world);
                bool const mesh = external_blocker(rays[2], world);
                auto const dark = [&](ConnectionImages const& v) {
                    return v.all.image.pixels[4 * p] < .5F * v.receiver.image.pixels[4 * p];
                };
                mesh_miss += mesh != dark(views[0]);
                plane_miss += plane != dark(views[1]);
                if (views[2].receiver.image.pixels[4 * p] > 1e-5F) {
                    ++tested;
                    bool const blocked = dark(views[2]);
                    auto const sampled_span = blocker_span(connection(light, s.sampled), world);
                    if ((sampled_span > 0) != blocked) {
                        // Keep the ideal result. For this bounded scene, also
                        // bracket the segment by the declared endpoint bias
                        // and the two barycentric edge tolerances of a box.
                        auto const bias = std::clamp(world.camera.near_distance_m * .005, 1e-6, .00025);
                        auto const ray = connection(light, s.sampled);
                        if (blocked) {
                            EXPECT_GT(blocker_span(ray, world, bias, 2e-6), 0.) << p;
                        } else {
                            EXPECT_LE(blocker_span(ray, world, bias), 0.) << p;
                        }
                    }
                    sampled_miss += (sampled_span > 0) != blocked;
                    missed += estimated != blocked;
                    original_miss += dark(views[1]) != dark(views[0]);
                    displaced_miss += blocked != dark(views[0]);
                    if ((blocked != estimated || blocked != dark(views[0]) || (sampled_span > 0) != blocked) &&
                        missed + displaced_miss + sampled_miss <= 8) {
                        std::cout << std::format("Intervals p={} inferred={} sampled={} displaced={} red={}\n", p,
                                                 blocker_span(rays[1], world), sampled_span, blocker_span(rays[2], world),
                                                 views[2].receiver.image.pixels[4 * p]);
                        std::cout << std::format("Connection pixel={} plane={} inferred={} mesh={} connected={}\n", p, plane, estimated,
                                                 mesh, blocked);
                    }
                }
                wrong += plane != mesh;
                inferred_miss += estimated != mesh;
                otherwise_clear += !estimated;
                proxy += !estimated && crosses_proxy(rays[1]);
            }
        }
        auto const actual = rgb(views[0].clear.image, p);
        auto const mapped = rgb(views[1].clear.image, p);
        for (unsigned c = 0; c < 3; ++c) {
            signal += actual[c];
            baseline += mapped[c];
            check += std::abs(values[0][c] - mapped[c]);
            connected += std::abs(values[1][c] - views[2].clear.image.pixels[4 * p + c]);
            for (unsigned k = 0; k < values.size(); ++k) {
                errors[k] += std::abs(values[k][c] - actual[c]);
            }
        }
    }
    require(signal > 0 && baseline > 0, "Cannot normalize a dark replay");
    for (auto& err : errors) {
        err /= signal;
        require(std::isfinite(err), "Invalid crossed response");
    }
    auto const light = world.lights.size() == 1 ? world.lights.front().entity : 0u;
    std::cout << std::format("Connected replay outside={} pose={} light={} error={} tested={} missed={} original={} displaced={}\n",
                             outside, pose, light, connected / signal, tested, missed, original_miss, displaced_miss);
    EXPECT_LE(connected / signal, .005);
    EXPECT_LE(check / baseline, .005);
    EXPECT_LE(errors.back(), .005);
    if (world.lights.size() == 1) {
        EXPECT_GT(supported, 0u);
        EXPECT_LE(mesh_miss, .005 * supported);
        EXPECT_LE(plane_miss, .005 * supported);
        EXPECT_GT(tested, .95 * supported);
        EXPECT_LE(missed, .005 * tested);
        std::cout << "Sampled misses " << sampled_miss << '\n';
        EXPECT_LE(sampled_miss, .005 * tested);
        EXPECT_LE(displaced_miss, .005 * tested);
    } else {
        EXPECT_LE(errors[1], .05) << "Inferred position with the mapped shading normal";
    }
    std::cout << std::format(
        "Replay outside={} pose={} light={} signal={} check={} plane={} inferred={} moved={} smooth={} inferred_smooth={} both={} mesh={} supported={} plane_miss={} mesh_miss={} wrong={} inferred_miss={} clear={} proxy={}\n",
        outside, pose, light, signal / (3 * samples.size()), check / baseline, errors[0], errors[1], errors[2], errors[3], errors[4],
        errors[5], errors[6], supported, plane_miss, mesh_miss, wrong, inferred_miss, otherwise_clear, proxy);
}

// Move each disputed edge in world space. Keep the opposite decisions
// far enough from the barycentric tolerance to demand an exact result.
void check_contact(Renderer& viewer, scene::RenderWorldSnapshot world, std::vector<ReceiverSample> const& samples, bool stress) {
    unsigned const p = stress ? 70818 : 69390;
    auto const     sample = std::ranges::find(samples, p, &ReceiverSample::pixel);
    ASSERT_NE(sample, samples.end());
    world.lights = {world.lights[stress ? 1 : 3]};
    auto const ray = connection(world.lights.front(), sample->sampled);
    auto const bias = std::clamp(world.camera.near_distance_m * .005, 1e-6, .00025);
    auto&      box = world.sections[stress ? 3 : 4];
    ASSERT_EQ(box.id, stress ? 4u : 5u);
    auto const y = box.transform._42;
    for (float delta : {-.001F, -.00001F, .00001F, .001F}) {
        box.transform._42 = y + delta;
        test::publish(viewer, world, true);
        auto const lit = direct_capture(viewer, world, ReliefMode::Connected, true);
        ASSERT_EQ(lit.ids.pixels[p], world.sections.front().id);
        double const value = lit.image.pixels[4 * p];
        // The floor must extend beyond the excluded start of the ray.
        // At 10 micrometres the other box has already cleared its edge.
        bool const expected = blocker_span(ray, world, bias) > 0;
        EXPECT_EQ(blocker_span(ray, world) > 0, delta > 0);
        EXPECT_EQ(expected, delta > 0 && (!stress || delta > .0001F));
        if (expected) {
            EXPECT_LT(value, 1e-6) << p << " delta=" << delta;
        } else {
            EXPECT_GT(value, 1e-5) << p << " delta=" << delta;
        }
        std::cout << std::format("Contact p={} delta={} red={}\n", p, delta, value);
    }
}

void isolate_connections(Renderer& viewer, scene::RenderWorldSnapshot const& plane, std::shared_ptr<assets::MeshAsset const> geometry,
                         core::LinearImage const& crop, bool outside, unsigned pose, bool stress) {
    auto  reference = plane;
    auto& panel = reference.sections.front();
    panel.mesh = std::move(geometry);
    panel.material.bump_texture = {};
    panel.material.bump_scale = 0;
    SCOPED_TRACE(std::format("outside={} pose={}", outside, pose));
    auto const samples = receiver_samples(viewer, reference, plane, crop);
    if (outside && pose == 0) {
        check_contact(viewer, plane, samples, stress);
    }
    auto mapped = plane;
    // Sum each emitter at each shadow setting before taking absolute
    // differences. A fully occluded light can have zero reference signal.
    std::array<std::vector<double>, 3> sums;
    std::array<SurfaceIdImage, 3>      ids;
    for (std::size_t i = 0; i <= plane.lights.size(); ++i) {
        bool const combined = i == plane.lights.size();
        auto const light = combined ? 0u : plane.lights[i].entity;
        SCOPED_TRACE(std::format("outside={} pose={} light={}", outside, pose, light));
        if (combined) {
            mapped.lights = plane.lights;
        } else {
            mapped.lights = {plane.lights[i]};
        }
        reference.lights = mapped.lights;
        std::array const views{light_connections(viewer, reference, ReliefMode::Current),
                               light_connections(viewer, mapped, ReliefMode::Shadowed),
                               light_connections(viewer, mapped, ReliefMode::Connected)};
        ASSERT_TRUE(views[1].all.ids.pixels == views[2].all.ids.pixels);
        replay(samples, mapped, views, outside, pose);
        for (unsigned v = 0; v < views.size(); ++v) {
            auto const& view = views[v];
            if (i == 0) {
                ids[v] = view.all.ids;
                sums[v].resize(view.all.image.pixels.size() * 3);
            }
            ASSERT_TRUE(ids[v].pixels == view.all.ids.pixels);
            std::size_t index = 0;
            for (auto image : {&view.clear, &view.receiver, &view.all}) {
                for (std::size_t p = 0; p < ids[v].pixels.size(); ++p) {
                    if (ids[v].pixels[p] != panel.id) {
                        continue;
                    }
                    for (unsigned c = 0; c < 3; ++c) {
                        double const value = image->image.pixels[4 * p + c];
                        require(std::isfinite(value) && value >= 0, "Nonfinite or negative direct light");
                        auto& sum = sums[v][index++];
                        if (combined) {
                            if (std::abs(value - sum) > .005 * sum + 1e-5) {
                                FAIL() << "Emitter sum " << sum << " vs " << value << " at pixel " << p << " surface " << v;
                            }
                        } else {
                            sum += value;
                        }
                    }
                }
            }
        }
        if (combined) {
            for (auto output : {Output::DirectSpecular, Output::Lighting}) {
                for (bool shadows : {false, true}) {
                    auto capture = [&](auto const& world, ReliefMode mode) {
                        test::publish(viewer, world, true);
                        return direct_capture(viewer, world, mode, shadows, output);
                    };
                    auto const& a =
                        output == Output::Lighting ? capture(reference, ReliefMode::Current) : (shadows ? views[0].all : views[0].clear);
                    auto const& b =
                        output == Output::Lighting ? capture(mapped, ReliefMode::Connected) : (shadows ? views[2].all : views[2].clear);
                    ASSERT_TRUE(a.ids.pixels == ids[0].pixels && b.ids.pixels == ids[1].pixels);
                    double sum = 0, error = 0;
                    for (std::size_t p = 0; p < a.ids.pixels.size(); ++p) {
                        if (a.ids.pixels[p] != panel.id || b.ids.pixels[p] != panel.id)
                            continue;
                        for (unsigned c = 0; c < 3; ++c) {
                            auto const k = 4 * p + c;
                            sum += std::abs(a.image.pixels[k]);
                            error += std::abs(double(a.image.pixels[k]) - b.image.pixels[k]);
                        }
                    }
                    ASSERT_GT(sum, 0.);
                    ASSERT_TRUE(std::isfinite(error));
                    std::cout << std::format("Connected combined outside={} pose={} lighting={} shadows={} relative={} pass={}\n", outside,
                                             pose, output == Output::Lighting, shadows, error / sum, error <= .05 * sum);
                }
            }
        }
        unsigned count = 0, supported = 0, leaked = 0, lost = 0;
        double   signal = 0, clear = 0, self = 0, external = 0, total = 0;
        for (std::size_t p = 0; p < ids[0].pixels.size(); ++p) {
            if (ids[0].pixels[p] != panel.id || ids[1].pixels[p] != panel.id) {
                continue;
            }
            ++count;
            auto const& a = views[0];
            auto const& b = views[1];
            // One hard light only. Both surfaces must have a measurable
            // pre-blocker response to infer visibility from radiance.
            if (!combined && a.receiver.image.pixels[4 * p] > 1e-5F && b.receiver.image.pixels[4 * p] > 1e-5F) {
                ++supported;
                auto const reaches = [p](ConnectionImages const& v) {
                    double const ratio = v.all.image.pixels[4 * p] / v.receiver.image.pixels[4 * p];
                    require(ratio <= .005 || std::abs(ratio - 1) <= .005, "Expected binary external visibility for one hard light");
                    return ratio > .5;
                };
                bool const visible = reaches(a);
                bool const estimated = reaches(b);
                leaked += estimated && !visible;
                lost += visible && !estimated;
            }
            for (unsigned c = 0; c < 3; ++c) {
                auto const   k = 4 * p + c;
                double const unoccluded = double(b.clear.image.pixels[k]) - a.clear.image.pixels[k];
                double const receiver = double(b.receiver.image.pixels[k]) - a.receiver.image.pixels[k];
                double const final = double(b.all.image.pixels[k]) - a.all.image.pixels[k];
                signal += a.all.image.pixels[k];
                clear += std::abs(unoccluded);
                self += std::abs(receiver - unoccluded);
                external += std::abs(final - receiver);
                total += std::abs(final);
            }
        }
        ASSERT_GT(count, 10000u);
        if (combined) {
            EXPECT_GT(signal, 0.);
        } else {
            EXPECT_GT(supported, 0u);
        }
        double const n = 3. * count;
        std::cout << std::format(
            "Isolate outside={} pose={} light={} pixels={} signal={} clear={} self={} external={} mae={} supported={} leaked={} lost={}\n",
            outside, pose, light, count, signal / n, clear / n, self / n, external / n, total / n, supported, leaked, lost);
    }
}

TEST(RendererReliefGpu, LabBenchmarkReceivers) {
    // The same slab intersects a sun ray but lies beyond the spot.
    EXPECT_FALSE(blocks({{0, 0, 0}, {0, 0, -1}, 4}, {0, 0, -5}, {1, 1, .25}));
    EXPECT_TRUE(blocks({{0, 0, 0}, {0, 0, -1}, 10}, {0, 0, -5}, {1, 1, .25}));
    auto const source =
        test::fixtures().parent_path().parent_path() / "projects/Lab/Content/Source/HiddenAlley/textures/hidden_alley_facade_01_disp.png";
    if (!std::filesystem::exists(source)) {
        GTEST_SKIP() << "Local Hidden Alley height image unavailable";
    }
    auto const [crop, stress] = [&] {
        std::ifstream             stream(source, std::ios::binary);
        std::vector<std::uint8_t> bytes(std::filesystem::file_size(source));
        require(bool(stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))),
                "Read the Lab displacement image");
        auto const decoded = platform::decode_texture_unorm(bytes);
        require(decoded.width == 4096 && decoded.height == 4096, "Unexpected Lab height dimensions");
        return std::pair{crop_height(decoded, false), crop_height(decoded, true)};
    }();
    auto binding = linear_map(crop);
    binding.transform.scale = {float(grid - 1) / grid, float(grid - 1) / grid};
    binding.transform.offset = {.5F / grid, .5F / grid};
    test::TestDirectory evidence;
    graphics::Device    device(test::validation());
    Renderer            viewer(device, test::shader_assets());
    viewer.resize(384, 216);
    FrameOptions frame{.technique = Technique::RayTraced, .ambient_occlusion = false};
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.capture_guides = true;
    for (bool outside : {false, true}) {
        for (float scale : {.04F, .2F, .6F}) {
            auto       world = test::route::make_world(outside);
            auto&      panel = world.sections.front();
            auto const geometry = measured_panel(crop, scale);
            auto const plane = measured_panel(crop, 0);
            for (unsigned pose : {0u, 2u, 5u}) {
                test::route::pose(world, outside, pose);
                for (auto output : {Output::DirectSpecular, Output::Lighting}) {
                    auto const label = std::format("{}-{}-{}-{}", outside ? "outdoor" : "indoor", scale, pose,
                                                   output == Output::Lighting ? "lighting" : "specular");
                    SCOPED_TRACE(label);
                    select_frame_output(frame, output);
                    auto const capture = [&](ReliefMode mode, std::string_view name) {
                        frame.normal_comparison.relief = mode;
                        auto const previous = viewer.frame_plan().effective.normal_comparison.relief;
                        viewer.draw(world.camera, frame);
                        if (previous != mode) {
                            EXPECT_TRUE(viewer.frame_plan().lighting_history_invalidated);
                        }
                        auto const& plan = viewer.frame_plan();
                        require(plan.available() && plan.effective.normal_comparison.relief == mode &&
                                    test::visibility_buffer.matches(plan) && plan.visibility.effective == FrameProvider::RayTracedShadows,
                                "Relief comparison must use the requested raster path");
                        ReliefCapture result{viewer.capture_linear(output), viewer.capture_surface_ids()};
                        if (!test::runtime_options().artifacts.empty() && pose == 0) {
                            platform::write_png(evidence.path() / std::format("{}-{}.png", label, name), result.image.width,
                                                result.image.height, viewer.capture());
                        }
                        return result;
                    };
                    panel.mesh = geometry;
                    panel.material.bump_texture = {};
                    panel.material.bump_scale = 0;
                    test::publish(viewer, world, true);
                    auto const ref = capture(ReliefMode::Current, "geometry");
                    panel.mesh = plane;
                    panel.material.bump_texture = binding;
                    panel.material.bump_scale = scale;
                    test::publish(viewer, world, true);
                    auto const baseline = capture(ReliefMode::Current, "current");
                    bool       changed = false;
                    for (auto mode : relief_modes) {
                        auto const name = relief_names[static_cast<unsigned>(mode)];
                        auto const result = capture(mode, name);
                        ASSERT_TRUE(result.ids.pixels == baseline.ids.pixels);
                        double   signal = 0, error = 0, delta = 0;
                        unsigned count = 0, excluded = 0;
                        for (std::size_t i = 0; i < ref.ids.pixels.size(); ++i) {
                            bool const a = ref.ids.pixels[i] == panel.id, b = result.ids.pixels[i] == panel.id;
                            excluded += a != b;
                            if (!a || !b) {
                                continue;
                            }
                            ++count;
                            for (unsigned c = 0; c < 3; ++c) {
                                auto const   k = 4 * i + c;
                                double const value = result.image.pixels[k], target = ref.image.pixels[k];
                                signal += std::abs(target);
                                error += std::abs(value - target);
                                delta += std::abs(value - baseline.image.pixels[k]);
                            }
                        }
                        ASSERT_GT(count, 10000u);
                        ASSERT_TRUE(std::isfinite(signal) && std::isfinite(error) && std::isfinite(delta));
                        ASSERT_GT(signal, 0.);
                        changed |= delta > 1e-5;
                        std::cout << std::format("Route {} mode={} pixels={} excluded={} signal={} mae={} relative={} delta={}\n", label,
                                                 name, count, excluded, signal / (3 * count), error / (3 * count), error / signal,
                                                 delta / (3 * count));
                    }
                    EXPECT_TRUE(changed);
                    EXPECT_TRUE(capture(ReliefMode::Current, "return").image.pixels == baseline.image.pixels);
                }
                if (scale == .6F) {
                    std::cout << "Tile central\n";
                    isolate_connections(viewer, world, geometry, crop, outside, pose, false);
                    auto  alternate = world;
                    auto& map = alternate.sections.front().material.bump_texture;
                    map = linear_map(stress);
                    map.transform = binding.transform;
                    std::cout << "Tile stress\n";
                    isolate_connections(viewer, alternate, measured_panel(stress, scale), stress, outside, pose, true);
                }
            }
        }
    }
}
} // namespace
