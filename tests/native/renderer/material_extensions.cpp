#include "tests/support/primary_cases.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
using Rgb = std::array<double, 3U>;
constexpr unsigned width = 33U, height = 25U;
constexpr double   pi = std::numbers::pi;

void progress(std::string_view stage) {
    static auto const start = std::chrono::steady_clock::now();
    auto const        elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::cout << std::format("[{:.3f}s] {}\n", elapsed, stage) << std::flush;
}

char const* provider(renderer::FrameOptions const& frame) {
    if (frame.output == renderer::Output::PathReference) {
        return "independent path";
    }
    if (frame.path_transport) {
        return "visibility path";
    }
    return frame.software_primary() ? "software primary" : "raster visibility buffer";
}

using tajs::test::require;

Rgb center(platform::LinearImage const& image) {
    auto const offset = (static_cast<std::size_t>(height / 2U) * width + width / 2U) * 4U;
    return {image.pixels.at(offset), image.pixels.at(offset + 1U), image.pixels.at(offset + 2U)};
}

void expect(Rgb actual, Rgb wanted, double tolerance, char const* context) {
    for (unsigned c = 0U; c < 3U; ++c) {
        if (!std::isfinite(actual[c]) || std::abs(actual[c] - wanted[c]) > tolerance * std::max(1.0, std::abs(wanted[c]))) {
            throw std::runtime_error(std::format("{} channel {}: got {}, expected {}.", context, c, actual[c], wanted[c]));
        }
    }
}

void expect_interval(Rgb actual, Rgb first, Rgb second, double tolerance, char const* context) {
    for (unsigned c = 0U; c < 3U; ++c) {
        auto const low = std::min(first[c], second[c]), high = std::max(first[c], second[c]);
        auto const margin = tolerance * std::max({1.0, std::abs(low), std::abs(high)});
        if (!std::isfinite(actual[c]) || actual[c] < low - margin || actual[c] > high + margin) {
            throw std::runtime_error(std::format("{} channel {}: got {}, expected [{}, {}].", context, c, actual[c], low, high));
        }
    }
}

std::shared_ptr<assets::ImageAsset const> texel(std::array<std::uint8_t, 4U> rgba) {
    auto result = std::make_shared<assets::ImageAsset>();
    result->encoded.resize(22U, 0U);
    result->encoded[2U] = 2U;
    result->encoded[12U] = result->encoded[14U] = 1U;
    result->encoded[16U] = 32U;
    result->encoded[17U] = 0x28U;
    result->encoded[18U] = rgba[2U];
    result->encoded[19U] = rgba[1U];
    result->encoded[20U] = rgba[0U];
    result->encoded[21U] = rgba[3U];
    return result;
}

std::shared_ptr<assets::MeshAsset const> sheet(DirectX::XMFLOAT4 tangent = {1, 0, 0, 1}) {
    auto result = std::make_shared<assets::MeshAsset>();
    result->vertices = {{.position = {-2, -2, 0}, .normal = {0, 0, -1}, .uv = {0, 0}, .tangent = tangent},
                        {.position = {2, -2, 0}, .normal = {0, 0, -1}, .uv = {1, 0}, .tangent = tangent},
                        {.position = {2, 2, 0}, .normal = {0, 0, -1}, .uv = {1, 1}, .tangent = tangent},
                        {.position = {-2, 2, 0}, .normal = {0, 0, -1}, .uv = {0, 1}, .tangent = tangent}};
    result->indices = {0, 2, 1, 0, 3, 2};
    result->min = {-2, -2, 0};
    result->max = {2, 2, 0};
    result->texcoord_mask = 1U;
    return result;
}

std::array<renderer::FrameOptions, tajs::test::primary_cases.size() + 2> modes() {
    std::array<renderer::FrameOptions, tajs::test::primary_cases.size() + 2> result{};
    for (auto& frame : result) {
        frame.ambient_occlusion = false;
        frame.reference_bounces = 1U;
        frame.reference_samples = 1U;
    }
    for (std::size_t i = 0; i < tajs::test::primary_cases.size(); ++i)
        tajs::test::primary_cases[i].apply(result[i]);
    result[tajs::test::primary_cases.size()].path_transport = true;
    result.back().output = renderer::Output::PathReference;
    return result;
}

void draw_material(renderer::Renderer& viewer, scene::RenderWorldSnapshot const& world, renderer::FrameOptions const& frame) {
    using Provider = renderer::FrameProvider;
    using renderer::Stage;
    SCOPED_TRACE(provider(frame));
    viewer.draw(world.camera, frame);
    auto const& plan = viewer.frame_plan();
    bool const  independent = frame.output == renderer::Output::PathReference;
    bool const  path = independent || frame.path_transport;
    bool const  lighting = !path && frame.output == renderer::Output::Lighting;
    EXPECT_TRUE(plan.available());
    // These opaque lighting fixtures have no guide consumer. A material
    // diagnostic or raster-assisted path still needs its surface resolve.
    EXPECT_EQ(plan.executes(Stage::Surface), !independent && !(lighting && frame.visibility_buffer()));
    EXPECT_EQ(plan.executes(Stage::DepthPrepass), !independent && frame.visibility_buffer());
    EXPECT_EQ(plan.executes(Stage::Lighting), lighting);
    EXPECT_EQ(plan.executes(Stage::Reference), path);
    EXPECT_EQ(plan.shared_surfaces, frame.software_primary() || frame.path_transport);
    EXPECT_EQ(plan.path_uses_surface(), frame.path_transport);

    // Independent camera rays bypass the surface pass entirely.
    auto const primary = independent || frame.software_primary() ? Provider::SoftwarePrimary : Provider::HardwareRaster;
    EXPECT_EQ(plan.primary.effective, primary);
    EXPECT_EQ(plan.primary.fallback, renderer::FrameFallback::None);
    auto const output = path ? Provider::PathIntegration : lighting ? Provider::SurfaceLighting : primary;
    EXPECT_EQ(plan.output_producer.effective, output);
    EXPECT_EQ(plan.output_producer.fallback, renderer::FrameFallback::None);
}

Rgb direct(renderer::Renderer& viewer, scene::RenderWorldSnapshot& world, renderer::FrameOptions const& frame) {
    auto const capture = [&](float lux) {
        progress(std::format("{} {} lux: publish", provider(frame), lux));
        world.lights.front().properties.intensity = lux;
        static_cast<void>(test::publish(viewer, world, true));
        progress("draw");
        draw_material(viewer, world, frame);
        progress("readback");
        auto const result = center(viewer.capture_linear(frame.output));
        progress("capture complete");
        return result;
    };
    auto const off = capture(0.F);
    auto       on = capture(10.F);
    for (unsigned c = 0U; c < 3U; ++c) {
        on[c] -= off[c];
    }
    return on;
}

void verify_paint_order(renderer::Renderer& viewer) {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.lights.front().properties.direction = {.6F, 0, -1};
    world.lights.front().properties.color = {1, 1, 1};
    world.lights.front().properties.shadows = false;
    auto geometry = std::make_shared<assets::MeshAsset>(*sheet());
    for (auto& vertex : geometry->vertices) {
        vertex.color = {.25F, .5F, .75F, 1};
    }
    auto row = test::section(123);
    row.mesh = geometry;
    world.sections = {row};
    assets::AssetDatabase database;
    auto const            id = database.create("Authoring fixture", assets::MaterialAsset{});
    database.set_material_parameter(id, "color",
                                    R"({"version":1,"nodes":[{"read":"color"},{"constant":[0.5,0,0]},{"constant":0.5},{"mix":[0,1,2]}]})");
    auto& material = world.sections.front().material;
    material = database.resolve_material(id);
    material.unlit = true;
    material.alpha_cutoff = .5F;
    auto& lower = material.masked_layer.emplace();
    lower.color = {.8F, .4F, .2F};
    lower.mask.image = texel({0, 255, 255, 255});
    lower.color_map.image = texel({255, 255, 255, 0});
    auto& upper = material.masked_layer2.emplace();
    upper.color = {.2F, .6F, 1};
    upper.mask.image = lower.mask.image;
    // Paint is supported on opaque substrates. Reject a cutout explicitly,
    // then verify that alpha in the paint textures never changes coverage.
    EXPECT_THROW(static_cast<void>(test::publish(viewer, world, true)), std::invalid_argument);
    material.alpha_cutoff = 0.F;
    auto const check = [&](Rgb value, char const* label) {
        static_cast<void>(test::publish(viewer, world, true));
        for (auto const& mode : modes()) {
            draw_material(viewer, world, mode);
            auto const output = mode.output;
            expect(center(viewer.capture_linear(output)), value, .005, label);
        }
    };
    check({.125, .125, .1875}, "Zero masks retain the graph-authored substrate with one vertex tint");
    lower.mask.image = texel({255, 0, 0, 0});
    check({.2, .2, .15}, "A zero-alpha paint texture and mask cannot cut holes in the substrate");
    upper.mask.image = lower.mask.image;
    check({.05, .3, .75}, "A full upper mask replaces the lower layer");
    std::swap(lower, upper);
    check({.2, .2, .15}, "Swapping full layers reverses the visible winner");
    std::swap(lower, upper);
    upper.normal_map.image = texel({191, 128, 255, 255});
    upper.normal_scale = .65F;
    upper.roughness = .52F;
    upper.metallic = .72F;
    lower.normal_map.image = texel({32, 192, 255, 255});
    material.unlit = false;
    auto const layered = material;
    auto       flattened = material;
    flattened.base_color = upper.color;
    flattened.metallic = upper.metallic;
    flattened.roughness = upper.roughness;
    flattened.normal_texture = upper.normal_map;
    flattened.normal_scale = upper.normal_scale;
    flattened.masked_layer.reset();
    flattened.masked_layer2.reset();
    for (auto const& mode : modes()) {
        material = layered;
        auto const measured = direct(viewer, world, mode);
        material = flattened;
        expect(measured, direct(viewer, world, mode), .006, "Full second paint layer matches the flattened lit substrate");
    }
}

void verify_materials(renderer::Renderer& viewer) {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 4;
    world.camera.orthographic_height_m = 4;
    world.lights.front().properties.direction = {0, 0, -1};
    world.lights.front().properties.color = {1, 1, 1};
    world.lights.front().properties.shadows = false;
    auto distractor = test::section(11U);
    test::set_translation(distractor, {10, 0, 0});
    distractor.material.specular_glossiness = true;
    distractor.material.glossiness = .95F;
    distractor.material.iridescence = 1;
    auto target = test::section(0x1234'5678'ABCD'0002ULL);
    target.mesh = sheet();
    world.sections = {distractor, target};
    auto&      material = world.sections[1U].material;
    auto const provider_modes = modes();

    material.base_color = {.65F, .25F, .1F};
    material.metallic = 1;
    material.roughness = 1;
    Rgb const f0{.65, .25, .1};
    progress("zero-film metallic baseline");
    for (auto const& mode : provider_modes) {
        Rgb wanted{};
        for (unsigned c = 0; c < 3; ++c) {
            wanted[c] = 10 * f0[c] / (4 * pi);
        }
        expect(direct(viewer, world, mode), wanted, .001, "Zero-film metallic baseline");
    }
    material.iridescence = 1;
    material.iridescence_ior = 1.3F;
    material.iridescence_thickness_min_nm = 100;
    material.iridescence_thickness_max_nm = 800;
    material.iridescence_texture.image = texel({128, 255, 0, 255});
    material.iridescence_thickness_texture.image = texel({255, 0, 255, 255});
    // Independently evaluated double-precision Khronos two-harmonic fit at
    // normal incidence: F0=(.65,.25,.1), eta=1.3, thickness=100nm.
    // README: KHR_materials_iridescence, Analytic Spectral Integration.
    Rgb const film100{.4829327006774034, .08270493244194561, .01522633728069662};
    progress("thin film and texture channels");
    for (auto const& mode : provider_modes) {
        Rgb wanted{};
        for (unsigned c = 0; c < 3; ++c) {
            wanted[c] = 10 * std::lerp(f0[c], film100[c], 128.0 / 255.0) / (4 * pi);
        }
        expect(direct(viewer, world, mode), wanted, .0015, "Thin-film factor R and thickness G in every provider");
    }

    material = {};
    material.specular_glossiness = true;
    material.base_color = {.6F, .3F, .1F};
    material.specular_color = {.2F, .4F, .6F};
    material.glossiness = .8F;
    material.specular_glossiness_texture.image = texel({128, 64, 192, 128});
    auto const srgb = [](double value) {
        value /= 255;
        return value <= .04045 ? value / 12.92 : std::pow((value + .055) / 1.055, 2.4);
    };
    Rgb const    specular{.2 * srgb(128), .4 * srgb(64), .6 * srgb(192)};
    Rgb const    diffuse{.6, .3, .1};
    double const roughness = 1 - .8 * (128.0 / 255);
    double const diffuse_weight = 1 - *std::ranges::max_element(specular);
    auto const   response = [&](double perceptual_roughness) {
        Rgb          expected{};
        double const alpha = perceptual_roughness * perceptual_roughness;
        for (unsigned c = 0; c < 3; ++c) {
            expected[c] = 10 * (diffuse[c] * diffuse_weight / pi + specular[c] / (4 * pi * alpha * alpha));
        }
        return expected;
    };
    // Shared primary surfaces retain roughness in R16_FLOAT. Evaluate the
    // analytic BSDF at its neighboring representable values, rather than
    // expecting an unquantized roughness or broadening every provider's bound.
    // Direct3D format conversion can truncate; arithmetic round-to-nearest
    // alone is not a portable model for this render-target store.
    // https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm#3.2.2
    double const half_step = std::ldexp(1.0, std::ilogb(roughness) - 10);
    auto const   lower_roughness = response(std::floor(roughness / half_step) * half_step);
    auto const   upper_roughness = response(std::ceil(roughness / half_step) * half_step);
    for (auto const& mode : provider_modes) {
        progress("specular/glossiness");
        auto const measured = direct(viewer, world, mode);
        if (mode.software_primary() || mode.path_transport) {
            expect_interval(measured, lower_roughness, upper_roughness, .002, "Measured specular RGB F0 with retained FP16 roughness");
        } else {
            expect(measured, response(roughness), .002, "Measured specular RGB F0 and linear gloss alpha");
        }
    }

    material = {};
    material.base_color = {1, 1, 1};
    material.metallic = 1;
    material.roughness = .35F;
    material.anisotropy = .8F;
    double const angle = 35 * pi / 180, nl = std::cos(angle), hx = std::sin(angle / 2), nh = std::cos(angle / 2);
    world.lights.front().properties.direction = {static_cast<float>(std::sin(angle)), 0, static_cast<float>(-nl)};
    double const a = .35 * .35, at = std::lerp(a, 1.0, .8 * .8), ab = a;
    for (bool rotated : {false, true}) {
        progress(rotated ? "anisotropy rotated" : "anisotropy along tangent");
        material.anisotropy_rotation = rotated ? static_cast<float>(pi / 2) : 0.F;
        double const along = rotated ? ab : at;
        double const denominator = hx * hx / (along * along) + nh * nh;
        double const d = 1 / (pi * at * ab * denominator * denominator);
        double const visibility = .5 / (nl + std::sqrt(along * along * std::sin(angle) * std::sin(angle) + nl * nl));
        double const response = 10 * d * visibility * nl;
        for (auto const& mode : provider_modes) {
            expect(direct(viewer, world, mode), {response, response, response}, .004, "Rotated anisotropic GGX distribution and masking");
        }
    }

    world.sections[1U].mesh = sheet({0, 1, 0, -1});
    material = {};
    material.normal_texture.image = texel({255, 128, 255, 255});
    for (unsigned mode = 0; mode < tajs::test::primary_cases.size(); ++mode) {
        progress("authored normal tangent: publish");
        auto options = provider_modes[mode];
        options.output = renderer::Output::Normals;
        static_cast<void>(test::publish(viewer, world, true));
        progress("draw normal diagnostic");
        draw_material(viewer, world, options);
        progress("readback normal diagnostic");
        auto const normal = center(viewer.capture_linear(renderer::Output::Normals));
        require(std::abs(normal[0]) < .01 && normal[1] > .7 && normal[2] < -.7,
                "Normal maps must use the authored tangent and handedness in VisBuffer and software primary.");
    }

    world.sections[1U].mesh = sheet();
    material = {};
    material.base_color = {.2F, .4F, .6F};
    material.roughness = .2F;
    material.metallic = .1F;
    material.unlit = true;
    material.masked_layer =
        assets::MaskedSurfaceLayer{.mask = {.image = texel({128, 0, 0, 255})},
                                   .color_map = {.image = texel({255, 128, 255, 255}), .color_space = assets::TextureColorSpace::Linear},
                                   .metallic_roughness_map = {.image = texel({0, 191, 255, 255})},
                                   .normal_map = {.image = texel({255, 128, 255, 255})},
                                   .color = {.8F, .6F, .2F},
                                   .roughness = .8F,
                                   .metallic = .7F};
    for (auto const member : {&assets::MaskedSurfaceLayer::metallic_roughness_map, &assets::MaskedSurfaceLayer::normal_map}) {
        auto& binding = (*material.masked_layer).*member;
        binding.color_space = assets::TextureColorSpace::SRgb;
        EXPECT_THROW(static_cast<void>(test::publish(viewer, world, true)), std::invalid_argument);
        binding.color_space = assets::TextureColorSpace::Automatic;
    }

    auto const weight = 128.0 / 255.0;
    Rgb const  wanted{std::lerp(.2, .8, weight), std::lerp(.4, .6 * weight, weight), std::lerp(.6, .2, weight)};
    auto const blended_roughness = std::lerp(.2, .8 * 191.0 / 255.0, weight);
    static_cast<void>(test::publish(viewer, world, true));
    for (auto const& mode : provider_modes) {
        progress(std::format("masked overlay: {}", provider(mode)));
        draw_material(viewer, world, mode);
        auto const output = mode.output;
        expect(center(viewer.capture_linear(output)), wanted, .005, "Shared masked overlay with independent linear mask");
    }
    for (auto mode : std::span(provider_modes).first(tajs::test::primary_cases.size())) {
        mode.output = renderer::Output::Normals;
        draw_material(viewer, world, mode);
        auto const linear = viewer.capture_linear(mode.output);
        auto const pixel = (static_cast<std::size_t>(height / 2U) * width + width / 2U) * 4U;
        require(std::abs(linear.pixels[pixel + 3U] - blended_roughness) < .005,
                "Masked substrate roughness uses the same weight as color.");
        require(linear.pixels[pixel] > .35F && linear.pixels[pixel] < .42F && linear.pixels[pixel + 2U] < -.9F,
                "Masked substrate normals use the weighted overlay tangent frame in every primary provider.");
    }

    auto const first_overlay_material = material;
    material.masked_layer2 =
        assets::MaskedSurfaceLayer{.mask = {.image = texel({128, 0, 0, 255})}, .color = {.9F, .1F, .3F}, .roughness = .4F, .metallic = .2F};
    material.paint_modifiers = {.image = texel({128, 192, 255, 160}), .color_space = assets::TextureColorSpace::Linear};
    Rgb const  composed{std::lerp(wanted[0], .9, weight) * (128.0 / 255.0), std::lerp(wanted[1], .1, weight) * (192.0 / 255.0),
                        std::lerp(wanted[2], .3, weight)};
    auto const composed_roughness = std::min(1.0, std::lerp(blended_roughness, .4, weight) + 32.0 / 127.0);
    static_cast<void>(test::publish(viewer, world, true));
    for (auto const& mode : provider_modes) {
        draw_material(viewer, world, mode);
        auto const output = mode.output;
        expect(center(viewer.capture_linear(output)), composed, .006, "Ordered overlays and independent tint agree across providers");
    }
    for (auto mode : std::span(provider_modes).first(tajs::test::primary_cases.size())) {
        mode.output = renderer::Output::Normals;
        draw_material(viewer, world, mode);
        auto const linear = viewer.capture_linear(mode.output);
        auto const pixel = (static_cast<std::size_t>(height / 2U) * width + width / 2U) * 4U;
        require(std::abs(linear.pixels[pixel + 3U] - composed_roughness) < .006,
                "Independent roughness modification follows both overlays across primary providers.");
    }
    material = first_overlay_material;

    // Aim the specular half vector near the blended normal. At one bounce the
    // direct-light response exposes the normal and both metallic-roughness factors.
    world.lights.front().properties.direction = {1.F, 0.F, -1.F};
    material.unlit = false;
    auto const masked = material;
    auto       flattened =
        assets::SurfaceMaterial{.base_color = {static_cast<float>(wanted[0]), static_cast<float>(wanted[1]), static_cast<float>(wanted[2])},
                                .roughness = static_cast<float>(blended_roughness),
                                .metallic = static_cast<float>(std::lerp(.1, .7, weight))};
    // For the sampled normal (1, 1/255, 1), blending a normalized map with
    // (0, 0, 1) is equivalent to scaling only the flat map's tangent channels
    // by this ratio before normalization.
    auto const normal_length = std::sqrt(2.0 + 1.0 / (255.0 * 255.0));
    flattened.normal_scale = static_cast<float>(weight / (normal_length * (1.0 - weight) + weight));
    flattened.normal_texture = masked.masked_layer->normal_map;
    for (auto const& mode : std::span(provider_modes).last(2)) {
        progress(std::format("lit masked overlay: {}", provider(mode)));
        material = masked;
        auto const measured = direct(viewer, world, mode);
        material = flattened;
        auto const expected = direct(viewer, world, mode);
        expect(measured, expected, .005, "Lit path masked roughness, metallic, and normal match the flattened surface");
    }
}

void verify_transport_coverage(renderer::Renderer& viewer) {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto&      material = world.sections.emplace_back(test::section(1)).material;
    auto const check = [&](char const* surface, bool limited_reflection, bool explicit_interface) {
        SCOPED_TRACE(surface);
        static_cast<void>(test::publish(viewer, world, false));
        viewer.draw(world.camera, {.technique = renderer::Technique::Off, .ambient_occlusion = false});
        auto const& facts = viewer.frame_plan().availability;
        EXPECT_EQ(facts.has_unsupported_reflection_lobes, limited_reflection);
        EXPECT_EQ(facts.has_explicit_optical_interfaces, explicit_interface);
    };
    material.anisotropy = .8F;
    check("anisotropic substrate", true, false);
    material = {};
    material.retroreflection = .3F;
    check("retroreflective substrate", true, false);
    material = {};
    material.alpha_blend = true;
    check("lit view layer", true, false);
    material = {};
    material.transmission = 1.F;
    check("ordinary refraction", true, false);
    material.interface_ior = .75F;
    check("explicit optical boundary", true, true);
    material.alpha_blend = true;
    check("blended explicit optical boundary", true, true);
    material.unlit = true;
    check("unlit", false, false);
    material.unlit = false;
    material.alpha_blend = false;
    material.metallic = 1.F;
    check("constant metal suppresses transmission", false, false);
    material.metallic = 0.F;
    material.hair = true;
    check("fiber overrides optical boundary", true, false);
    material = {};
    check("ordinary substrate after republish", false, false);
}
} // namespace

TEST(RendererMaterialExtensionsGpu, PackedSignalsAndIndependentCoverage) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.lights.clear();
    auto& row = world.sections.emplace_back(test::section(123));
    auto  mesh = std::make_shared<assets::MeshAsset>(*sheet());
    for (auto& vertex : mesh->vertices)
        vertex.uv1 = {1.25F, .5F};
    mesh->texcoord_mask = 3;
    row.mesh = mesh;
    auto& material = row.material;
    material = {};
    material.metallic = .5F;
    material.roughness = 1;
    material.alpha_cutoff = .5F;
    // A=1-G. The same image supplies coverage on UV0, and either
    // linear G/B or gloss alpha on UV1. TGA stores BGRA.
    auto map = std::make_shared<assets::ImageAsset>();
    map->encoded = texel({128, 51, 102, 204})->encoded;
    map->encoded[12] = 2;
    map->encoded.insert(map->encoded.end(), {153, 204, 128, 51});
    auto& coverage = material.base_color_texture;
    coverage.image = map;
    coverage.transform.scale = {0, 0};
    coverage.transform.offset = {.25F, .5F};
    for (auto primary : test::primary_cases) {
        SCOPED_TRACE(primary.label);
        for (bool gloss : {false, true}) {
            SCOPED_TRACE(gloss);
            material.specular_glossiness = gloss;
            material.glossiness = 1.F;
            material.specular_glossiness_texture = {};
            material.metallic_roughness_texture = {};
            auto& data = gloss ? material.specular_glossiness_texture : material.metallic_roughness_texture;
            data.image = map;
            data.texcoord = 1;
            for (auto address : {assets::TextureAddress::Repeat, assets::TextureAddress::Clamp, assets::TextureAddress::Repeat}) {
                data.address_u = address;
                bool const first = address == assets::TextureAddress::Repeat;
                for (bool covered : {true, false, true}) {
                    coverage.transform.offset[0] = covered ? .25F : .75F;
                    test::publish(viewer, world, true);
                    FrameOptions frame;
                    primary.apply(frame);
                    for (auto output : {Output::Roughness, Output::Metallic}) {
                        select_frame_output(frame, output);
                        viewer.draw(world.camera, frame);
                        ASSERT_TRUE(viewer.frame_plan().available());
                        ASSERT_TRUE(primary.matches(viewer.frame_plan()));
                        auto const   value = center(viewer.capture_linear(output))[0];
                        double const roughness = first ? .2 : .8;
                        double const metallic = gloss ? 0. : (first ? .2 : .3);
                        EXPECT_NEAR(value, covered ? (output == Output::Roughness ? roughness : metallic) : 0., .002);
                    }
                }
            }
        }
    }
}

TEST(RendererMaterialExtensionsGpu, WetnessSignalReplay) {
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.lights.clear();
    world.sections = {test::section(123)};
    auto& row = world.sections.front();
    row.mesh = sheet();
    auto& material = row.material;
    material = {};
    material.roughness = .8F;
    material.base_color_texture.image = texel({255, 255, 255, 255});
    auto& layer = material.masked_layer.emplace();
    layer.roughness = .2F;
    // A two-texel linear ramp produces exact endpoint and midpoint weights.
    // Move only the mask binding. Both image payloads remain immutable.
    auto ramp = std::make_shared<assets::ImageAsset>();
    ramp->encoded = texel({0, 0, 0, 255})->encoded;
    ramp->encoded[12] = 2;
    ramp->encoded.insert(ramp->encoded.end(), {0, 0, 255, 255});
    layer.mask.image = ramp;
    layer.mask.transform.scale = {0, 0};
    struct Sample {
        float  u;
        double expected;
    };
    bool first = true;
    for (auto sample : std::array{Sample{.25F, .8}, Sample{.5F, .5}, Sample{.75F, .2}, Sample{.25F, .8}}) {
        SCOPED_TRACE(sample.u);
        layer.mask.transform.offset = {sample.u, .5F};
        auto const update = test::publish(viewer, world, true);
        if (first) {
            EXPECT_EQ(update.texture_uploads, 2U);
            EXPECT_GT(update.mesh_uploads, 0U);
            first = false;
        } else {
            EXPECT_EQ(update.texture_uploads, 0U);
            EXPECT_EQ(update.mesh_uploads, 0U);
            EXPECT_FALSE(update.ray_blas_uploaded);
        }
        for (auto primary : test::primary_cases) {
            SCOPED_TRACE(primary.label);
            renderer::FrameOptions frame;
            primary.apply(frame);
            frame.output = renderer::Output::Normals;
            auto capture = [&] {
                draw_material(viewer, world, frame);
                auto image = viewer.capture_linear(frame.output);
                return image.pixels.at(4U * ((height / 2U) * width + width / 2U) + 3U);
            };
            auto value = capture();
            EXPECT_NEAR(value, sample.expected, .005);
            EXPECT_EQ(capture(), value);
        }
    }
}

TEST(RendererMaterialExtensionsGpu, Contracts) {
    auto validation = tajs::test::validation();
    progress("device creation");
    graphics::Device device(validation);
    progress("renderer construction");
    renderer::Renderer viewer(device, tajs::test::shader_assets());
    progress("resize");
    viewer.resize(width, height);
    progress("material comparisons");
    verify_materials(viewer);
    verify_paint_order(viewer);
    verify_transport_coverage(viewer);
    device.wait_idle();
    std::cout
        << "Iridescence, native specular/glossiness, anisotropic GGX, authored tangents and shared masked overlay provider parity passed.\n";
}
