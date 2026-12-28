#include "engine/assets/mesh_pages.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/scene/geometry_fixture.h"
#include "tests/native/renderer/material_trial_fixture.h"
#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
#include "tests/support/tm1_specular.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace tajs;
using test::material_trial::Texel;
using test::material_trial::texture;

constexpr unsigned        side = 256U;
constexpr scene::EntityId front = 0x100000007ULL, emitter = 0x200000007ULL, backing = 0x300000007ULL, paint = 0x400000007ULL;

scene::RenderWorldSnapshot coverage_world(unsigned footprint) {
    using namespace DirectX;
    auto world = test::world();
    world.lights.clear();
    world.environment.strength = 0.F;
    world.camera.position = {0, 0, -4};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 4.F;
    world.camera.orthographic_height_m = 2.F;
    // Power-of-two depth span keeps the inverse projection exact at texel ties.
    world.camera.near_distance_m = 1.F;
    world.camera.far_distance_m = 33.F;
    auto const panel = [&](scene::EntityId id, float x, float z) -> assets::SurfaceMaterial& {
        auto& section = world.sections.emplace_back(test::section(id, assets::PrimitiveKind::Plane));
        // Exact quarter turn. Trigonometric residue tilts the mesh-space ray
        // and moves the intended texel-center and cutoff ties.
        section.transform = {2, 0, 0, 0, 0, 0, -1, 0, 0, 2, 0, 0, 0, 0, 0, 1};
        test::set_translation(section, {x, 0, z});
        section.bounds = test::bounds(section);
        section.material.unlit = true;
        return section.material;
    };
    auto const cutout = [&](scene::EntityId id, float z, auto sample) -> assets::SurfaceMaterial& {
        auto& material = panel(id, -1, z);
        material.opacity = .5F;
        auto& binding = material.base_color_texture;
        binding.image = texture(side, sample);
        // Keep all pixel centers on texel centers even for 4:1 and 8:1 minification.
        auto const  scale = static_cast<float>(footprint);
        float const offset = footprint == 1U ? 0.F : .5F / side;
        binding.transform = {.offset = {offset, offset}, .scale = {scale, scale}};
        return material;
    };

    // Thin stripes disappear if coverage accidentally uses the color mip.
    auto& mask = cutout(front, 0, [](unsigned x, unsigned) {
        bool const stripe = x % 16U < 8U && x % 16U != 0U && x % 2U == 0U;
        return Texel{255, 255, 255, static_cast<std::uint8_t>(stripe ? 128 : 127)};
    });
    mask.alpha_cutoff = .25F;
    mask.base_color = {.75F, .125F, .0625F};
    auto& light =
        cutout(emitter, .5F, [](unsigned, unsigned y) { return Texel{255, 255, 255, static_cast<std::uint8_t>((y & 8U) ? 0 : 255)}; });
    light.unlit = false;
    light.alpha_cutoff = .5F; // Exact equality must survive.
    light.emission = {.125F, 1.5F, .25F};
    panel(backing, -1, 1).base_color = {.0625F, .125F, .875F};
    auto& opaque = panel(paint, 1, 0);
    opaque.base_color = {1, 1, 1};
    opaque.base_color_texture.image =
        texture(side, [](unsigned x, unsigned y) { return ((x ^ y) & 2U) ? Texel{250, 64, 20, 255} : Texel{82, 64, 20, 255}; });
    world.bounds = {{-2, -1, -.01F}, {2, 1, 1.01F}};
    return world;
}

scene::EntityId expected_id(unsigned x, unsigned y, unsigned footprint) {
    if (x >= side) {
        return paint;
    }
    // Orthographic projection maps the plane's +Z edge (v=1) to the top row.
    auto const u = (x * footprint + footprint / 2U) % 16U;
    auto const v = ((side - 1U - y) * footprint + footprint / 2U) % 16U;
    if (u == 2U || u == 4U || u == 6U) {
        return front;
    }
    return v < 8U ? emitter : backing;
}

platform::LinearImage draw(renderer::Renderer& view, scene::Camera const& camera, renderer::FrameOptions const& frame, unsigned footprint) {
    view.draw(camera, frame);
    EXPECT_EQ(view.frame_plan().effective.software_primary(), frame.software_primary());
    EXPECT_EQ(view.frame_plan().effective.visibility_buffer(), frame.visibility_buffer());
    auto const ids = view.capture_surface_ids();
    auto       image = view.capture_linear();
    for (unsigned y = 0; y < side; ++y) {
        for (unsigned x = 0; x < 2U * side; ++x) {
            auto const expected = expected_id(x, y, footprint);
            auto const actual = ids.pixels.at(y * 2U * side + x);
            if (actual != expected) {
                throw std::runtime_error(std::format("Coverage at ({}, {}) got entity {}, expected {}", x, y, actual, expected));
            }
            if (expected == paint) {
                continue;
            }
            // Unlit paint and isolated emission give a linear radiance oracle independent of provider agreement.
            auto const rgb = expected == front     ? std::array{.75F, .125F, .0625F}
                             : expected == emitter ? std::array{.125F, 1.5F, .25F}
                                                   : std::array{.0625F, .125F, .875F};
            for (unsigned c = 0; c < 3U; ++c) {
                auto const value = image.pixels.at((y * 2U * side + x) * 4U + c);
                if (!std::isfinite(value) || std::abs(value - rgb[c]) > .002F) {
                    throw std::runtime_error(std::format("Shading at ({}, {}) channel {} got {}, expected {}", x, y, c, value, rgb[c]));
                }
            }
        }
    }
    return image;
}

float rgb_tolerance(float, float) { return .004F; }
} // namespace

TEST(RendererMaterialCoverageGpu, FilteredMaskAtCutoff) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(2U * side, side);
    auto world = coverage_world(8);
    world.sections.erase(world.sections.begin() + 1);
    world.sections.resize(2);
    world.sections.back().casts_shadows = false;
    world.lights = test::world().lights;
    world.lights.front().properties.direction = {0, 0, -1};
    world.lights.front().properties.shadows = true;
    auto& mask = world.sections.front().material;
    mask.unlit = false;
    mask.opacity = 1;
    mask.alpha_cutoff = .125F;
    auto& binding = mask.base_color_texture;
    binding.image = texture(
        side, [](unsigned x, unsigned y) { return Texel{255, 255, 255, static_cast<std::uint8_t>((x & 1U) && (y & 1U) ? 255 : 0)}; });
    binding.sampling.minification = assets::TextureFilter::Nearest;
    FrameOptions shadow{.technique = Technique::Hard, .output = Output::ShadowMap};
    auto         map = [&](float x) {
        binding.transform = {.offset = {(4.5F + x) / side, 4.75F / side}, .scale = {0, 0}};
        test::publish(view, world, false);
        view.draw(world.camera, shadow);
        return view.capture_linear(shadow.output).pixels;
    };
    auto const clear = map(0);
    auto const blocked = map(1);
    ASSERT_FALSE(clear == blocked);
    // Only the upper-index corner contributes. Its weight is x * 1/4.
    // The camera spans eight texels per pixel, so every center repeats this cell.
    for (float x : {.5F - 1.F / 1024, .5F, .5F + 1.F / 1024}) {
        SCOPED_TRACE(x);
        bool const accepted = x >= .5F;
        EXPECT_TRUE(map(x) == (accepted ? blocked : clear));
        binding.transform = {.offset = {(.5F + x) / side, .75F / side}, .scale = {8, 8}};
        test::publish(view, world, true);
        for (auto path : test::primary_cases) {
            SCOPED_TRACE(path.label);
            FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
            path.apply(frame);
            view.draw(world.camera, frame);
            ASSERT_TRUE(path.matches(view.frame_plan()));
            auto const ids = view.capture_surface_ids();
            for (unsigned y = 0; y < side; ++y)
                for (unsigned column = 0; column < side; ++column)
                    ASSERT_EQ(ids.pixels.at(y * 2U * side + column), accepted ? front : backing) << column << "," << y;
        }
    }
}

TEST(RendererMaterialCoverageGpu, BlendedCastersHaveIndependentCoverage) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(side, side);
    auto world = coverage_world(1);
    world.lights = test::world().lights;
    world.lights.front().properties.direction = {0, 0, -1};
    world.lights.front().properties.shadows = true;
    world.sections.resize(2);
    for (auto& panel : world.sections) {
        panel.material = {};
        panel.material.alpha_blend = true;
        panel.casts_shadows = true;
    }
    FrameOptions frame{.technique = Technique::Hard, .output = Output::ShadowMap};
    auto         capture = [&](float first, float second) {
        world.sections[0].material.opacity = first;
        world.sections[1].material.opacity = second;
        test::publish(view, world, false);
        view.draw(world.camera, frame);
        return view.capture_linear(frame.output);
    };
    auto clear = capture(0, 0);
    auto blocked = capture(1, 1);
    auto fraction = [&](float second) {
        auto const map = capture(.5F, second);
        unsigned   covered = 0, total = 0;
        for (std::size_t i = 0; i < clear.pixels.size(); i += 4) {
            if (blocked.pixels.at(i) != clear.pixels[i]) {
                ++total;
                covered += map.pixels.at(i) != clear.pixels[i];
            }
        }
        EXPECT_GE(total, 10000U);
        return double(covered) / total;
    };
    // At least 10k texels give a worst-case five-sigma margin of .025.
    EXPECT_NEAR(fraction(0), .5, .025);
    EXPECT_NEAR(fraction(.5F), .75, .025);

    // Both half-opaque placements have the same low 32 entity bits. Moving
    // their physical rows must preserve the independent patterns above, even
    // when a different renderer has to draw the shifted publication from scratch.
    {
        ASSERT_TRUE(view.frame_plan().executes(Stage::Shadow));
        auto const original = view.capture_linear(frame.output);
        auto const check_rows = [&](Renderer& reader, unsigned first) {
            // Read the published rows in a camera pass without touching the map.
            reader.draw(world.camera, {.technique = Technique::Off, .output = Output::SurfaceId, .gpu_frustum_culling = false});
            ASSERT_FALSE(reader.frame_plan().pass(Stage::Shadow).required);
            auto const trace = reader.capture_geometry_trace();
            ASSERT_EQ(trace.rows.size(), first + 2U);
            EXPECT_EQ(trace.rows[first].key.entity, front);
            EXPECT_EQ(trace.rows[first + 1U].key.entity, emitter);
            EXPECT_TRUE(trace.rows[first].logical.readers.caster && trace.rows[first + 1U].logical.readers.caster);
            if (first) {
                EXPECT_FALSE(trace.rows.front().logical.readers.caster);
                EXPECT_GT(trace.rows.front().winning_pixels, 0U);
            }
        };
        ASSERT_NO_FATAL_FAILURE(check_rows(view, 0U));
        auto shifted = world;
        auto camera_only = world.sections.front();
        camera_only.id = paint;
        camera_only.material = {};
        camera_only.readers = {.camera = true, .caster = false, .rays = false};
        shifted.sections.insert(shifted.sections.begin(), camera_only);
        auto const revision = view.world_revision();
        test::publish(view, shifted, false);
        view.draw(world.camera, frame);
        auto const dirty = view.world_changes().since(revision, scene::ChangeConsumer::ShadowCasters);
        EXPECT_FALSE(dirty.full || dirty.count);
        ASSERT_TRUE(view.frame_plan().pass(Stage::Shadow).required);
        EXPECT_FALSE(view.frame_plan().executes(Stage::Shadow));
        EXPECT_TRUE(view.capture_linear(frame.output).pixels == original.pixels);
        ASSERT_NO_FATAL_FAILURE(check_rows(view, 1U));

        Renderer fresh(device, test::shader_assets());
        fresh.resize(side, side);
        test::publish(fresh, shifted, false);
        fresh.draw(world.camera, frame);
        ASSERT_TRUE(fresh.frame_plan().executes(Stage::Shadow));
        auto const redrawn = fresh.capture_linear(frame.output);
        ASSERT_NO_FATAL_FAILURE(check_rows(fresh, 1U));
        ASSERT_EQ(redrawn.pixels.size(), original.pixels.size());
        unsigned changed = 0;
        for (std::size_t i = 0; i < original.pixels.size(); i += 4) {
            changed += redrawn.pixels[i] != original.pixels[i];
        }
        EXPECT_EQ(changed, 0U) << "Camera-only row insertion changed the redrawn shadow texels";
    }

    // Independent primitives or foliage placements can share the same
    // entity and local face numbers. Neither pair may collapse to one mask.
    world.sections[1].id = front;
    world.sections[1].primitive = 1U;
    EXPECT_NEAR(fraction(.5F), .75, .025);
    EXPECT_TRUE(view.frame_plan().executes(Stage::Shadow));
    world.sections[1].primitive = 0U;
    world.sections[0].foliage_owner = 0x100000009ULL;
    world.sections[1].foliage_owner = 0x200000009ULL;
    EXPECT_NEAR(fraction(.5F), .75, .025);
    EXPECT_TRUE(view.frame_plan().executes(Stage::Shadow));
    world.sections[0].foliage_owner = world.sections[1].foliage_owner = 0;
    world.sections[1].id = emitter;

    // Both sides of one box cast into the same texels with the same source row.
    auto& box = world.sections[0];
    box.mesh = assets::primitive_mesh(assets::PrimitiveKind::Box);
    box.bounds = test::bounds(box);
    clear = capture(0, 0);
    blocked = capture(1, 0);
    EXPECT_NEAR(fraction(0), .75, .025);
}

TEST(RendererMaterialCoverageGpu, BlendedFacesHaveIndependentPathCoverage) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(side, side);
    auto world = test::world();
    world.camera.position = {0, 0, -4};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = .8F;
    world.environment.strength = 0;
    world.lights.clear();
    auto& box = world.sections.emplace_back(test::section(1));
    box.material.alpha_blend = true;
    box.material.opacity = .5F;
    box.material.unlit = true;
    box.material.base_color = {1, 1, 1};
    box.bounds = world.bounds = test::bounds(box);
    auto shifted = world;
    auto extra = test::section(2);
    test::set_translation(extra, {3, 0, 0});
    shifted.sections.insert(shifted.sections.begin(), extra);
    Renderer reordered(device, test::shader_assets());
    reordered.resize(side, side);
    test::publish(view, world, true);
    test::publish(reordered, shifted, true);
    for (auto const& primary : test::primary_cases) {
        SCOPED_TRACE(primary.label);
        FrameOptions frame;
        primary.apply(frame);
        frame.path_transport = true;
        frame.reference_samples = frame.reference_bounces = 1;
        frame.ambient_occlusion = false;
        view.draw(world.camera, frame);
        ASSERT_TRUE(primary.matches(view.frame_plan()));
        ASSERT_TRUE(view.frame_plan().executes(Stage::Reference));
        auto const image = view.capture_linear();
        double     sum = 0;
        for (std::size_t i = 0; i < image.pixels.size(); i += 4)
            sum += image.pixels[i];
        // Two independent half-opaque faces over black. Five standard
        // deviations at 256 squared samples are less than .009.
        EXPECT_NEAR(sum / (side * side), .75, .01);

        // A new placement outside the orthographic footprint changes the
        // physical row but cannot change which faces this sample accepts.
        reordered.draw(world.camera, frame);
        ASSERT_TRUE(primary.matches(reordered.frame_plan()));
        ASSERT_TRUE(reordered.frame_plan().executes(Stage::Reference));
        EXPECT_TRUE(reordered.capture_linear().pixels == image.pixels);
    }
}

TEST(RendererMaterialCoverageGpu, BacklitCutoutKeepsHolesOnBothSides) {
    using namespace DirectX;
    graphics::Device   device(test::validation());
    renderer::Renderer view(device, test::shader_assets());
    view.resize(2U * side, side);
    // Eight texels per pixel. The base-level mask alternates between
    // 128 and 127 at pixel centers. An averaged color mip loses the holes.
    constexpr unsigned footprint = 8;
    auto               world = coverage_world(footprint);
    world.lights = test::world().lights;
    auto& light = world.lights.front().properties;
    light.color = {1, 1, 1};
    light.direction = {0, 0, 1};
    light.intensity = std::numbers::pi_v<float>;
    light.shadows = false;
    auto& leaf = world.sections.front();
    // Use imported triangle facing rules. The primitive fixture normally
    // preserves authored outward normals and always admits both sides.
    leaf.authored_outward_normals = false;
    leaf.material.unlit = false;
    leaf.material.specular_factor = 0;
    leaf.material.diffuse_transmission = .5F;
    leaf.material.diffuse_transmission_color = {.25F, .75F, .125F};
    // At normal incidence the transmitted Lambertian term is pi lux
    // times tint times 0.5 / pi. Mask opacity only decides presence.
    constexpr std::array transmitted{.125F, .375F, .0625F};
    for (auto codec : {assets::TextureCompression::None, assets::TextureCompression::BC3}) {
        SCOPED_TRACE(static_cast<int>(codec));
        leaf.material.base_color_texture.compression = codec;
        for (bool reverse : {false, true}) {
            XMStoreFloat4x4(&leaf.transform, XMMatrixScaling(2, 1, 2) * XMMatrixRotationX(reverse ? XM_PIDIV2 : -XM_PIDIV2));
            test::set_translation(leaf, {-1, 0, 0});
            leaf.bounds = test::bounds(leaf);
            for (bool two_sided : {false, true}) {
                SCOPED_TRACE(reverse);
                SCOPED_TRACE(two_sided);
                leaf.material.double_sided = two_sided;
                static_cast<void>(test::publish(view, world, true));
                for (auto const& primary : test::primary_cases) {
                    SCOPED_TRACE(primary.label);
                    renderer::FrameOptions frame{.technique = renderer::Technique::Off, .ambient_occlusion = false};
                    primary.apply(frame);
                    view.draw(world.camera, frame);
                    ASSERT_TRUE(primary.matches(view.frame_plan()));
                    auto const ids = view.capture_surface_ids();
                    auto const image = view.capture_linear();
                    for (unsigned y = 0; y < side; ++y) {
                        for (unsigned x = 0; x < side; ++x) {
                            auto const row = y * 2U * side + x;
                            bool const covered = (!reverse || two_sided) && x % 2 == 0;
                            auto const behind = y % 2 == 0 ? backing : emitter;
                            ASSERT_EQ(ids.pixels[row], covered ? front : behind) << x << "," << y;
                            if (covered)
                                for (unsigned c = 0; c < 3; ++c)
                                    ASSERT_NEAR(image.pixels[row * 4 + c], transmitted[c], .002F) << x << "," << y;
                        }
                    }
                }
            }
        }
    }
    device.wait_idle();
}

TEST(RendererMaterialCoverageGpu, LayeredCutoutsAcrossMipPromotions) {
    graphics::Device device(test::validation());
    for (unsigned const footprint : {1U, 4U, 8U}) {
        SCOPED_TRACE(footprint);
        auto const         world = coverage_world(footprint);
        renderer::Renderer rays(device, test::shader_assets());
        renderer::Renderer raster(device, test::shader_assets());
        rays.resize(2U * side, side);
        raster.resize(2U * side, side);
        renderer::FrameOptions frame{.ambient_occlusion = false};
        frame.material_mip_upload_kib = 1U;
        frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
        rays.set_interactive_world(world, frame);
        auto const full = draw(rays, world.camera, frame, footprint);
        EXPECT_EQ(rays.material_mips().streamed, 0U);
        EXPECT_EQ(rays.material_mips().pinned, 3U);
        EXPECT_EQ(rays.material_mips().resident_bytes, rays.material_mips().product_bytes);

        frame.primary_visibility = tajs::scene::PrimaryVisibility::Raster;
        raster.set_interactive_world(world, frame);
        for (unsigned const mip : {2U, 1U, 0U}) {
            SCOPED_TRACE(mip);
            // Keep the published mip stable until the explicit promotion below.
            frame.material_mip_upload_kib = 1U;
            frame.gpu_frustum_culling = false;
            auto const direct = draw(raster, world.camera, frame, footprint);
            ASSERT_FALSE(raster.frame_plan().executes(renderer::Stage::Culling));
            EXPECT_EQ(raster.material_mips().resident_mip, mip);
            frame.gpu_frustum_culling = true;
            auto const culled = draw(raster, world.camera, frame, footprint);
            ASSERT_TRUE(raster.frame_plan().executes(renderer::Stage::Culling));
            test::require_close_images(culled, direct, 3U, rgb_tolerance, "Culled versus direct raster coverage at the same mip");
            auto const stats = raster.material_mips();
            EXPECT_EQ(stats.streamed, 1U);
            EXPECT_EQ(stats.pinned, 2U);
            EXPECT_EQ(stats.resident_mip, mip);
            EXPECT_EQ(stats.requested_mip, 0U);
            if (mip == 0U) {
                test::require_close_images(direct, full, 3U, rgb_tolerance, "Raster vs software primary");
                continue;
            }

            // Only the right panel may change while its finest mips are absent.
            constexpr auto red = (128U * 2U * side + side + 128U) * 4U;
            EXPECT_GT(std::abs(direct.pixels.at(red) - full.pixels.at(red)), .05F);
            frame.material_mip_upload_kib = mip == 2U ? 64U : 256U;
            raster.prepare(world.camera, frame);
            ASSERT_EQ(raster.material_mips().pending, 1U);
            device.wait_idle();
        }
    }
}

TEST(RendererMaterialCoverageGpu, OffscreenCutoutShadowsDuringMipPromotion) {
    using namespace renderer;
    struct Restore {
        graphics::GraphicsDiagnosticsOptions saved = graphics::graphics_diagnostics_options();
        ~Restore() { graphics::configure_graphics_diagnostics(saved); }
    } restore;
    auto options = restore.saved;
    options.ray_counters = false;
    graphics::configure_graphics_diagnostics(options);
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         view(device, test::shader_assets(), resources);
    view.resize(2U * side, side);
    auto world = coverage_world(1);
    world.sections.erase(world.sections.begin() + 1);
    auto& caster = world.sections.front();
    auto& receiver = world.sections[1];
    // The paint grid's XY and UV are affine. Page simplification can
    // change the winning triangle and Z without changing the paint sample.
    auto& grid = world.sections.back();
    grid.mesh = scene::geometry_fixture("geo-relief").sections.front().mesh;
    grid.transform = {.125F, 0, 0, 0, 0, .25F, 0, 0, 0, 0, .125F, 0, 1, 0, 0, 1};
    grid.bounds = test::bounds(grid);
    grid.material.double_sided = true;
    receiver.casts_shadows = false;
    receiver.material.unlit = false;
    receiver.material.base_color = {1, 1, 1};
    receiver.material.specular_factor = 0;
    // The light maps (x,y,1) to (x,y-3,-2). The entire caster is below
    // the camera, with one mask texel per receiver pixel along X.
    test::set_translation(caster, {-1, -3, -2});
    caster.bounds = test::bounds(caster);
    ASSERT_LT(caster.bounds.max.y, receiver.bounds.min.y);
    world.bounds.min = caster.bounds.min;
    caster.material.double_sided = true;
    auto& mask = caster.material.base_color_texture;
    mask.image = texture(side, [](unsigned x, unsigned) {
        bool const closed = x < 64U || (x >= 128U && x % 2U != 0U);
        return Texel{255, 255, 255, static_cast<std::uint8_t>(closed ? 255 : 0)};
    });
    world.lights = test::world().lights;
    auto& light = world.lights.front().properties;
    light.direction = {0, -.70710678F, -.70710678F};
    light.intensity = std::numbers::pi_v<float> * std::numbers::sqrt2_v<float>;
    light.color = {1, 1, 1};
    light.shadows = true;

    FrameOptions frame{.technique = Technique::Hard, .ambient_occlusion = false, .specular_indirect = scene::SpecularIndirect::Off};
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.direct_specular = frame.environment_lighting = false;
    frame.ray_build.asynchronous = false;
    frame.material_mip_upload_kib = 1U;
    frame.recover_mesh_detail = false;
    auto const pages = [&](bool reduced) {
        frame.gpu_geometry = frame.mesh_cluster_culling = reduced;
        frame.static_mesh_lod_error_pixels = reduced ? .001F : 0.F;
        frame.mesh_page_budget_kib = reduced ? 1U : 0U;
    };
    struct Observation {
        std::vector<Renderer::SourceHit> hits;
        std::vector<std::uint8_t>        depth;
        core::LinearImage                image;
    };
    auto const check = [&](unsigned offset, unsigned mip, Observation* capture = nullptr) {
        SCOPED_TRACE(std::format("shadow={} offset={} mip={}", static_cast<unsigned>(frame.technique), offset, mip));
        view.draw(world.camera, frame);
        auto const& plan = view.frame_plan();
        bool const  traced = frame.technique == Technique::RayTraced;
        ASSERT_EQ(plan.primary.effective, FrameProvider::HardwareRaster);
        ASSERT_EQ(plan.effective.gpu_geometry, frame.gpu_geometry);
        ASSERT_EQ(plan.visibility.effective, traced ? FrameProvider::RayTracedShadows : FrameProvider::HardShadows);
        ASSERT_TRUE(plan.executes(Stage::Visibility));
        ASSERT_EQ(includes(plan.pass(Stage::Visibility).reads, FrameProduct::RayScene), traced);
        for (auto stage : {Stage::Occlusion, Stage::Reflections, Stage::Probes, Stage::Reference}) {
            ASSERT_FALSE(plan.pass(stage).required);
        }
        EXPECT_EQ(plan.effective.material_mip_upload_kib, frame.material_mip_upload_kib);
        bool const streaming = frame.material_mip_upload_kib != 0;
        EXPECT_EQ(view.material_mips().pinned, streaming ? 1U : 2U);
        EXPECT_EQ(view.material_mips().streamed, streaming ? 1U : 0U);
        if (streaming) {
            ASSERT_EQ(view.material_mips().resident_mip, mip);
        }
        auto       hits = view.capture_source_hits();
        auto const hit = hits.at(128U * 2U * side + side + 128U);
        ASSERT_EQ(hit.entity, paint);
        EXPECT_EQ(hit.triangle == ~0U, frame.gpu_geometry);
        if (frame.gpu_geometry) {
            auto const& detail = view.mesh_lods().paging;
            EXPECT_EQ(detail.routing.paged, 1U);
            EXPECT_EQ(detail.routing.recovered, 0U);
            EXPECT_GT(detail.unmet_pages, 0U);
        }
        auto       image = view.capture_linear();
        auto const red = [&](unsigned x) { return image.pixels.at((128U * 2U * side + x) * 4U); };
        // White diffuse response is pi*sqrt(2) * cos(45 degrees) / pi.
        // Test map interiors away from edges. Rays must also resolve
        // alternating texels, which collapse to one value at mip one.
        EXPECT_NEAR(red(32), 0.F, .002F);
        EXPECT_NEAR(red(96), 1.F, .002F);
        if (traced) {
            for (unsigned x = 160U; x < 192U; ++x) {
                EXPECT_NEAR(red(x), (x + offset) % 2U ? 0.F : 1.F, .002F) << x;
            }
        }
        // Paint at (128,127) is sRGB 250. At mip two, equal shares of
        // 82 and 250 average in linear light to sRGB 191. Allow device
        // sRGB conversion and half-float storage error.
        EXPECT_NEAR(red(side + 128U), mip ? .520996F : .955973F, .003F);
        if (capture) {
            ASSERT_TRUE(traced);
            capture->hits = std::move(hits);
            capture->depth = view.capture_visibility().depth;
        }
        if (offset == 0U) {
            // Repeat this exact pose with counters. The left panel alone
            // casts a segment at every pixel and half its mask is opaque.
            // The paint grid can add tests, including projection retries.
            options.ray_counters = true;
            graphics::configure_graphics_diagnostics(options);
            view.draw(world.camera, frame);
            auto const done = view.latest_completed_frame();
            ASSERT_TRUE(done && done->frame_id == view.last_recorded_frame_id());
            EXPECT_EQ(done->plan.ray_counter_stage(), traced ? Stage::Visibility : Stage::Count);
            EXPECT_EQ(done->ray_counters.instrumented, traced);
            if (traced) {
                ASSERT_EQ(done->ray_counters.status, diagnostics::Status::Valid);
                ASSERT_FALSE(done->ray_counters.overflow);
                EXPECT_EQ(done->stage_shader(Stage::Visibility),
                          frame.gpu_geometry ? "RayVisibilityCounters-projected.dxil" : "RayVisibilityCounters.dxil");
                auto const& counts = done->ray_counters.values;
                EXPECT_GE(counts[1], side * side);
                EXPECT_GE(counts[22], side * side / 2);
                ASSERT_LE(counts[22], counts[1]);
                EXPECT_GE(counts[1] - counts[22], side * side / 2);
                if (!frame.gpu_geometry) {
                    EXPECT_EQ(counts[0], 0U);
                }
            }
            EXPECT_TRUE(view.capture_linear().pixels == image.pixels);
            options.ray_counters = false;
            graphics::configure_graphics_diagnostics(options);
        }
        if (capture) {
            capture->image = std::move(image);
        }
    };
    Observation exact, reduced, exact_coarse, reduced_coarse;
    frame.technique = Technique::RayTraced;
    frame.material_mip_upload_kib = 0;
    pages(false);
    view.set_capture_world(world, {&frame, 1});
    ASSERT_NO_FATAL_FAILURE(check(0U, 0U, &exact));
    pages(true);
    view.set_capture_world(world, {&frame, 1});
    ASSERT_NO_FATAL_FAILURE(check(0U, 0U, &reduced));
    pages(false);
    frame.technique = Technique::Hard;
    frame.material_mip_upload_kib = 1U;
    view.set_interactive_world(world, frame);
    ASSERT_NO_FATAL_FAILURE(check(0U, 2U));
    frame.technique = Technique::RayTraced;
    view.set_interactive_world(world, frame);
    ASSERT_NO_FATAL_FAILURE(check(0U, 2U, &exact_coarse));
    pages(true);
    // Cook the grid at the page transition. An intervening exact camera
    // releases the page selection, so warming before that camera is too early.
    view.set_capture_world(world, {&frame, 1});
    view.set_interactive_world(world, frame);
    ASSERT_NO_FATAL_FAILURE(check(0U, 2U, &reduced_coarse));
    // At fixed geometry a texture publication cannot change a winning
    // face. Across cuts the depth changes, but XY and UV remain affine.
    ASSERT_TRUE(exact.hits == exact_coarse.hits && reduced.hits == reduced_coarse.hits);
    ASSERT_TRUE(exact.depth == exact_coarse.depth && reduced.depth == reduced_coarse.depth);
    EXPECT_TRUE(exact.depth != reduced.depth);
    unsigned wrong_coverage = 0, wrong_sample = 0, changed_paint = 0;
    float    interaction = 0;
    for (unsigned y = 0; y < side; ++y) {
        for (unsigned x = 0; x < side * 2U; ++x) {
            unsigned const pixel = y * 2U * side + x;
            bool const     panel = x < side;
            auto const     id = panel ? backing : paint;
            wrong_coverage += exact.hits.at(pixel).entity != id || reduced.hits.at(pixel).entity != id;
            // Independent mask and checkerboard expectations. Y increases
            // down the viewport and up the source UV chart.
            float const visible = x < 64U || (x >= 128U && x % 2U) ? 0.F : 1.F;
            float const texel = ((x ^ (side - 1U - y)) & 2U) ? .955973F : .084376F;
            auto const  red = [&](Observation const& o) { return o.image.pixels.at(4U * pixel); };
            float const a = red(exact), b = red(reduced), c = red(exact_coarse), d = red(reduced_coarse);
            auto const  matches = [&](float value, float expected) {
                return std::abs(value - (panel ? visible : expected)) <= (panel ? .002F : .003F);
            };
            wrong_sample += !matches(a, texel) || !matches(b, texel) || !matches(c, .520996F) || !matches(d, .520996F);
            changed_paint += !panel && std::abs(a - c) > .4F && std::abs(b - d) > .4F;
            interaction = std::max(interaction, std::abs((d - b) - (c - a)));
        }
    }
    EXPECT_EQ(wrong_coverage, 0U);
    EXPECT_EQ(wrong_sample, 0U);
    EXPECT_EQ(changed_paint, side * side);
    EXPECT_LE(interaction, .006F);
    std::cout << "Cutout and paint changed=" << changed_paint << " wrong_coverage=" << wrong_coverage << " wrong_sample=" << wrong_sample
              << " max_interaction=" << interaction << '\n';
    // A one-texel edit reverses every alternating shadow without moving
    // the geometry. A stale binding would keep the preceding pattern.
    mask.transform.offset = {1.F / side, 0.F};
    view.set_interactive_world(world, frame);
    ASSERT_NO_FATAL_FAILURE(check(1U, 2U));
    frame.material_mip_upload_kib = 512U;
    for (unsigned i = 0; i < 2; ++i) {
        view.prepare(world.camera, frame);
        device.wait_idle();
    }
    ASSERT_NO_FATAL_FAILURE(check(1U, 0U));
    pages(false);
    view.set_interactive_world(world, frame);
    ASSERT_NO_FATAL_FAILURE(check(1U, 0U));
    // A ray-only source still inside the frustum cannot demand projected
    // shading detail. Rejoining the camera must restore the request.
    grid.readers.camera = false;
    view.set_interactive_world(world, frame);
    view.prepare(world.camera, frame);
    EXPECT_EQ(view.material_mips().requests, 0U);
    EXPECT_EQ(view.material_mips().resident_mip, 2U);
    grid.readers.camera = true;
    frame.material_mip_upload_kib = 1U;
    view.set_interactive_world(world, frame);
    ASSERT_NO_FATAL_FAILURE(check(1U, 2U));
    EXPECT_EQ(view.material_mips().requests, 1U);
    // Removing the final ray reader must release its acceleration while
    // the same camera texture and coarse sample stay available.
    frame.technique = Technique::Off;
    view.set_interactive_world(world, frame);
    view.draw(world.camera, frame);
    EXPECT_EQ(view.frame_plan().availability.ray_scene, RaySceneStatus::Unavailable);
    EXPECT_EQ(view.trace_shadow_segment({-1, 0, 1}, {-1, -3, -2}).status, ShadowSegmentStatus::Unavailable);
    EXPECT_EQ(view.material_mips().streamed, 1U);
    EXPECT_FALSE(view.frame_plan().executes(Stage::Visibility));
    auto const unshadowed = view.capture_linear();
    for (unsigned y = 0; y < side; ++y) {
        for (unsigned x = 0; x < side * 2U; ++x) {
            ASSERT_NEAR(unshadowed.pixels.at(4U * (y * 2U * side + x)), x < side ? 1.F : .520996F, .003F) << x << "," << y;
        }
    }
    frame.technique = Technique::RayTraced;
    view.set_interactive_world(world, frame);
    ASSERT_NO_FATAL_FAILURE(check(1U, 2U));
    // Aliasing an opaque product into a coverage binding must pin it
    // across the view, even when the mask is off screen.
    auto const cutout = mask.image;
    mask.image = grid.material.base_color_texture.image;
    view.set_interactive_world(world, frame);
    view.draw(world.camera, frame);
    EXPECT_EQ(view.material_mips().pinned, 1U);
    EXPECT_EQ(view.material_mips().streamed, 0U);
    EXPECT_EQ(view.capture_linear().pixels.at((128U * 2U * side + 96U) * 4U), 0.F);

    // Let an exact camera keep an older paint revision. Only one
    // promotion fits next to the reduced camera's required pages.
    mask.image = cutout;
    mask.transform.offset = {};
    frame.material_mip_upload_kib = 512U;
    auto const old_frame = frame;
    pages(true);
    view.set_capture_world(world, {&frame, 1});
    device.wait_idle();
    auto const streaming = [&] { return device.gpu_memory_snapshot().streaming; };
    auto const baseline = streaming();
    auto const compare = [&](unsigned mip, Observation const& expected) {
        Observation actual;
        ASSERT_NO_FATAL_FAILURE(check(0U, mip, &actual));
        EXPECT_TRUE(actual.hits == expected.hits);
        EXPECT_TRUE(actual.depth == expected.depth);
        EXPECT_TRUE(actual.image.pixels == expected.image.pixels);
    };
    std::uint64_t occupied = 0;
    {
        auto prior = world;
        prior.sections.back().material.base_color_texture.image =
            texture(side, [](unsigned x, unsigned y) { return ((x ^ y) & 2U) ? Texel{82, 64, 20, 255} : Texel{250, 64, 20, 255}; });
        Renderer other(device, test::shader_assets(), resources);
        other.resize(2U * side, side);
        other.set_interactive_world(prior, old_frame);
        other.prepare(prior.camera, old_frame);
        device.wait_idle();
        auto const previous = [&] {
            other.draw(prior.camera, old_frame);
            EXPECT_EQ(other.material_mips().resident_mip, 0U);
            EXPECT_EQ(other.material_mips().streamed, 1U);
            EXPECT_NEAR(other.capture_linear().pixels.at((128U * 2U * side + side + 128U) * 4U), .084376F, .003F);
        };
        previous();
        occupied = streaming().allocated_bytes;
        ASSERT_GT(occupied, baseline.allocated_bytes);
        device.set_streaming_allocation_limit(occupied);
        view.set_interactive_world(world, frame);
        ASSERT_NO_FATAL_FAILURE(compare(2U, reduced_coarse));
        EXPECT_EQ(view.material_mips().requested_mip, 0U);
        EXPECT_EQ(view.material_mips().admitted_mip, 2U);
        EXPECT_EQ(view.material_mips().coarser_than_requested, 1U);
        EXPECT_EQ(view.material_mips().gpu_admission_blocked, 1U);
        EXPECT_EQ(view.material_mips().pending, 0U);
        previous();
        EXPECT_EQ(streaming().allocated_bytes, occupied);
    }
    device.wait_idle();
    EXPECT_EQ(streaming().allocated_bytes, baseline.allocated_bytes);
    view.prepare(world.camera, frame);
    ASSERT_EQ(view.material_mips().pending, 1U);
    device.wait_idle();
    ASSERT_NO_FATAL_FAILURE(compare(0U, reduced));
    EXPECT_EQ(view.material_mips().gpu_admission_blocked, 0U);
    EXPECT_EQ(view.material_mips().admitted_mip, 0U);
    EXPECT_EQ(view.material_mips().coarser_than_requested, 0U);
    EXPECT_EQ(streaming().allocated_bytes, occupied);
    std::cout << "Cutout and paint backing baseline=" << baseline.allocated_bytes << " with_promotion=" << occupied << '\n';
    device.set_streaming_allocation_limit(baseline.limit_bytes);
}

namespace {
struct ReliefSignal {
    test::tm1::Vec normal;
    double         roughness, lit;
};

ReliefSignal relief_signal(test::tm1::Vec n, double r) { return {n, r, 16. * test::tm1::specular(n, {0, 0, -1}, {0, -1, -1}, r)}; }

// Intersect the input triangles in the sheet's XY plane, without using GPU
// primitive IDs, depths or interpolants to find the frame being tested.
struct ReliefPoint {
    ReliefSignal signal;
    double       depth;
};

ReliefPoint relief_point(assets::MeshAsset const& mesh, double u, double v, ReliefSignal const& flat) {
    using namespace test::tm1;
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        auto const&  a = mesh.vertices[mesh.indices[i]];
        auto const&  b = mesh.vertices[mesh.indices[i + 1]];
        auto const&  c = mesh.vertices[mesh.indices[i + 2]];
        double const x = 16 * u - 8 - a.position.x, y = 8 * v - 4 - a.position.y;
        double const bx = b.position.x - a.position.x, by = b.position.y - a.position.y;
        double const cx = c.position.x - a.position.x, cy = c.position.y - a.position.y;
        double const det = bx * cy - by * cx;
        if (det == 0) {
            continue;
        }
        double const wb = (x * cy - y * cx) / det, wc = (bx * y - by * x) / det, wa = 1 - wb - wc;
        if (std::min({wa, wb, wc}) < -1e-12) {
            continue;
        }
        // Y is scaled twice as much as X and Z. Apply the inverse transpose
        // per vertex before interpolation. All supplied tangents have Y=0.
        Vec        n{}, t{};
        auto const add = [&](assets::MeshVertex const& p, double weight) {
            auto const normal = unit({p.normal.x, .5 * p.normal.y, p.normal.z});
            for (unsigned j = 0; j < 3; ++j) {
                n[j] += weight * normal[j];
            }
            t[0] += weight * p.tangent.x;
            t[2] += weight * p.tangent.z;
        };
        add(a, wa);
        add(b, wb);
        add(c, wc);
        n = unit(n);
        double const along = n[0] * t[0] + n[2] * t[2];
        t = unit({t[0] - along * n[0], -along * n[1], t[2] - along * n[2]});
        // Negative handedness gives T cross N. Flat +X,+Y,-Z is the
        // reference frame in which the map was decoded.
        Vec mapped{};
        for (unsigned j = 0; j < 3; ++j) {
            unsigned const next = (j + 1) % 3, last = (j + 2) % 3;
            double const   bitangent = t[next] * n[last] - t[last] * n[next];
            mapped[j] = flat.normal[0] * t[j] + flat.normal[1] * bitangent - flat.normal[2] * n[j];
        }
        double const z = wa * a.position.z + wb * b.position.z + wc * c.position.z;
        return {relief_signal(unit(mapped), flat.roughness), (3 + .125 * z) / 32};
    }
    throw std::runtime_error("No relief triangle covers the interior probe.");
}

void verify_relief(bool curved) {
    using namespace renderer;
    SCOPED_TRACE(curved);
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(side, side);
    auto world = test::world();
    world.camera.position = {0, 0, -4};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 2.F;
    world.camera.near_distance_m = 1.F;
    world.camera.far_distance_m = 33.F;
    auto& light = world.lights.front().properties;
    light.direction = {0, -.70710678F, -.70710678F};
    light.intensity = 16.F;
    light.color = {1, 1, 1};
    light.shadows = true;

    auto mesh = std::make_shared<assets::MeshAsset>(*scene::geometry_fixture("geo-relief").sections.front().mesh);
    std::shared_ptr<assets::MeshAsset const> fallback;
    if (curved) {
        // The 32K-triangle fixture allows 32 pages. A 1 KiB budget leaves
        // only pinned roots. Measure their difference from source separately.
        auto const hierarchy = assets::partition_virtual_geometry(mesh, assets::cook_virtual_geometry(mesh), 32);
        ASSERT_FALSE(hierarchy.pages.empty());
        std::vector<std::uint8_t> levels;
        for (auto const& page : hierarchy.pages) {
            levels.push_back(page.fallback_level());
        }
        fallback = assets::assemble_mesh_pages(hierarchy, levels);
        ASSERT_LT(fallback->indices.size(), mesh->indices.size());
    } else {
        // Depth varies across cuts. Hold the authored tangent frame flat so a
        // changed sample or a shadow error cannot hide in changed vertex normals.
        for (auto& vertex : mesh->vertices) {
            vertex.normal = {0, 0, -1};
            vertex.tangent = {1, 0, 0, -1};
        }
    }
    auto& grid = world.sections.emplace_back(test::section(paint));
    grid.mesh = mesh;
    grid.transform = {.125F, 0, 0, 0, 0, .25F, 0, 0, 0, 0, .125F, 0, 0, 0, 0, 1};
    grid.casts_shadows = false;
    world.bounds = grid.bounds = test::bounds(grid);
    auto& surface = grid.material;
    surface.double_sided = true;
    surface.base_color = {0, 0, 0};
    surface.metallic = 0;
    surface.roughness = 1;
    surface.index_of_refraction = 1.5F;
    surface.specular_factor = 1;
    surface.normal_scale = .25F;
    auto& binding = surface.metallic_roughness_texture;
    binding.image = texture(side, [](unsigned x, unsigned) { return (x & 2U) ? Texel{184, 192, 255, 255} : Texel{72, 96, 255, 255}; });
    binding.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    surface.normal_texture = binding;

    // Every light segment keeps X. The extra height covers the changing
    // receiver depth. In each four-column period one column of each
    // material is visible and the adjacent column is in shadow.
    auto& caster = world.sections.emplace_back(test::section(front, assets::PrimitiveKind::Plane));
    caster.transform = {2, 0, 0, 0, 0, 0, -1, 0, 0, 2.25F, 0, 0, 0, -3, -3, 1};
    caster.bounds = test::bounds(caster);
    ASSERT_LT(caster.bounds.max.y, world.bounds.min.y);
    world.bounds.min = caster.bounds.min;
    caster.material.double_sided = true;
    caster.material.alpha_cutoff = .5F;
    caster.material.base_color_texture.image = texture(
        side, [](unsigned x, unsigned) { return Texel{255, 255, 255, static_cast<std::uint8_t>(x % 4 == 1 || x % 4 == 2 ? 0 : 255)}; });
    FrameOptions frame{.technique = Technique::RayTraced, .ambient_occlusion = false, .capture_guides = true};
    frame.ray_build.asynchronous = false;
    frame.direct_diffuse = frame.environment_lighting = frame.surface_emission = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.recover_mesh_detail = false;

    // RGB supplies tangent-space XYZ. The linear green byte is also
    // roughness. The 4x4 box average is exactly (128,144,255).
    auto const reference = [](double red, double green) {
        auto const n = test::tm1::unit({.25 * (2 * red / 255. - 1), .25 * (2 * green / 255. - 1), -1});
        return relief_signal(n, green / 255.);
    };
    auto const low = reference(72, 96), high = reference(184, 192), coarse = reference(128, 144);
    ASSERT_GT(std::min(std::abs(coarse.lit - low.lit), std::abs(coarse.lit - high.lit)), .01);
    auto const draw = [&](float phase, bool reduced, bool streamed) {
        auto camera = world.camera;
        camera.position.x = 2.F * phase / side;
        view.draw(camera, frame);
        auto const& plan = view.frame_plan();
        ASSERT_EQ(plan.effective.gpu_geometry, reduced);
        ASSERT_EQ(plan.visibility.effective, FrameProvider::RayTracedShadows);
        ASSERT_TRUE(plan.executes(Stage::Visibility));
        ASSERT_TRUE(plan.executes(Stage::Lighting));
        ASSERT_EQ(view.material_mips().pinned, streamed ? 1U : 2U);
        ASSERT_EQ(view.material_mips().streamed, streamed ? 1U : 0U);
        if (streamed) {
            ASSERT_EQ(view.material_mips().resident_mip, 2U);
        }
        if (reduced) {
            ASSERT_GT(view.mesh_lods().paging.unmet_pages, 0U);
            ASSERT_EQ(view.mesh_lods().paging.routing.recovered, 0U);
        }
    };
    auto const moving_probes = [&](float phase, bool reduced, bool streamed) {
        SCOPED_TRACE(phase);
        ASSERT_NO_FATAL_FAILURE(draw(phase, reduced, streamed));
        if (reduced) {
            ASSERT_EQ(view.mesh_lods().paging.resident, 0U);
            ASSERT_EQ(view.mesh_lods().paging.routing.paged, 1U);
        }
        auto const hits = view.capture_source_hits();
        auto const guides = view.capture_linear(Output::Normals);
        auto const lighted = view.capture_linear();
        auto const depth = view.capture_visibility().depth;
        ASSERT_EQ(depth.size(), side * side * sizeof(float));
        unsigned approximate = 0, wrong_shadow = 0;
        double   normal_error = 0, light_error = 0, normal_delta = 0, light_delta = 0, flat_gap = 0;
        // A complete four-column material / mask period in each 32x32 tile.
        // The UV chart is affine in XY even on the simplified triangles.
        for (unsigned i = 0; i < side * side; ++i) {
            unsigned const x = i % side, y = i / side;
            if (y % 32 != 16 || x % 32 < 12 || x % 32 >= 16) {
                continue;
            }
            SCOPED_TRACE(std::format("pixel {},{}", x, y));
            ASSERT_EQ(hits.at(i).entity, paint);
            approximate += hits[i].triangle == ~0U;
            double const u = (x + .5 + phase) / side, v = 1 - (y + .5) / side;
            auto const   column = static_cast<unsigned>(u * side) % 4;
            bool const   blocked = column == 0 || column == 3;
            auto const&  flat = streamed ? coarse : (column >= 2 ? high : low);
            auto const   source = relief_point(*mesh, u, v, flat);
            auto const   cut = reduced ? relief_point(*fallback, u, v, flat) : source;
            float        z;
            std::memcpy(&z, depth.data() + sizeof(float) * i, sizeof(float));
            ASSERT_NEAR(z, cut.depth, 2e-7); // 6.4 micrometres across the 32 m depth span.
            ASSERT_NEAR(guides.pixels.at(4U * i + 3), flat.roughness, .001);
            ASSERT_GT(cut.signal.lit, .02);
            wrong_shadow += (lighted.pixels.at(4U * i) < .01F) != blocked;
            double const expected = blocked ? 0. : cut.signal.lit;
            if (!blocked) {
                flat_gap = std::max(flat_gap, std::abs(expected - flat.lit));
                light_delta = std::max(light_delta, std::abs(expected - source.signal.lit));
            }
            for (unsigned c = 0; c < 3; ++c) {
                double const normal = guides.pixels.at(4U * i + c), radiance = lighted.pixels.at(4U * i + c);
                ASSERT_NEAR(normal, cut.signal.normal[c], .0025);
                ASSERT_NEAR(radiance, expected, .0015);
                normal_error = std::max(normal_error, std::abs(normal - cut.signal.normal[c]));
                light_error = std::max(light_error, std::abs(radiance - expected));
                normal_delta = std::max(normal_delta, std::abs(cut.signal.normal[c] - source.signal.normal[c]));
            }
        }
        EXPECT_EQ(approximate > 0, reduced);
        EXPECT_EQ(wrong_shadow, 0U);
        if (!reduced) {
            EXPECT_GT(flat_gap, .01);
        }
        std::cout << "Curved relief reduced=" << reduced << " streamed=" << streamed << " phase=" << phase << " approximate=" << approximate
                  << " wrong_shadow=" << wrong_shadow << " normal_error=" << normal_error << " radiance_error=" << light_error
                  << " normal_vs_source=" << normal_delta << " radiance_vs_source=" << light_delta << " flat_gap=" << flat_gap << '\n';
    };
    std::vector<std::uint8_t> source_depth;
    for (bool reduced : {false, true}) {
        SCOPED_TRACE(reduced);
        frame.gpu_geometry = frame.mesh_cluster_culling = reduced;
        frame.static_mesh_lod_error_pixels = reduced ? .001F : 0.F;
        frame.mesh_page_budget_kib = reduced ? 1U : 0U;
        frame.material_mip_upload_kib = 0;
        view.set_capture_world(world, {&frame, 1});
        std::vector<Renderer::SourceHit> pinned;
        std::vector<std::uint8_t>        depth;
        for (bool streamed : {false, true}) {
            SCOPED_TRACE(streamed);
            if (streamed) {
                frame.material_mip_upload_kib = 1;
                view.set_interactive_world(world, frame);
            }
            if (curved) {
                // First move within the same texel, then cross one boundary.
                for (float phase : {-.25F, .25F, 1.25F}) {
                    ASSERT_NO_FATAL_FAILURE(moving_probes(phase, reduced, streamed));
                }
                continue;
            }
            ASSERT_NO_FATAL_FAILURE(draw(0, reduced, streamed));
            auto const hits = view.capture_source_hits();
            auto const guides = view.capture_linear(Output::Normals);
            auto const lighted = view.capture_linear();
            auto const finite = [](float sample) { return std::isfinite(sample); };
            ASSERT_TRUE(std::ranges::all_of(guides.pixels, finite));
            ASSERT_TRUE(std::ranges::all_of(lighted.pixels, finite));
            if (streamed) {
                EXPECT_TRUE(pinned == hits);
                EXPECT_TRUE(depth == view.capture_visibility().depth);
            } else {
                pinned = hits;
                depth = view.capture_visibility().depth;
                if (reduced) {
                    EXPECT_TRUE(depth != source_depth);
                } else {
                    source_depth = depth;
                }
            }
            unsigned approximate = 0, wrong_shadow = 0;
            double   worst_normal = 0, worst_roughness = 0, worst_light = 0;
            for (unsigned i = 0; i < side * side; ++i) {
                ASSERT_EQ(hits.at(i).entity, paint) << i;
                approximate += hits[i].triangle == ~0U;
                bool const   blocked = i % 4 == 0 || i % 4 == 3;
                auto const&  signal = streamed ? coarse : ((i & 2U) ? high : low);
                double const expected = blocked ? 0. : signal.lit;
                wrong_shadow += (lighted.pixels.at(4U * i) < .01F) != blocked;
                worst_roughness = std::max(worst_roughness, std::abs(guides.pixels.at(4U * i + 3) - signal.roughness));
                for (unsigned c = 0; c < 3; ++c) {
                    worst_normal = std::max(worst_normal, std::abs(guides.pixels.at(4U * i + c) - signal.normal[c]));
                    worst_light = std::max(worst_light, std::abs(lighted.pixels.at(4U * i + c) - expected));
                }
            }
            EXPECT_EQ(approximate > 0, reduced);
            EXPECT_EQ(wrong_shadow, 0U);
            EXPECT_LT(worst_roughness, .001);
            EXPECT_LT(worst_normal, .0025);
            EXPECT_LT(worst_light, .0015);
            std::cout << "Lit relief reduced=" << reduced << " streamed=" << streamed << " approximate=" << approximate
                      << " wrong_shadow=" << wrong_shadow << " normal=" << worst_normal << " roughness=" << worst_roughness
                      << " radiance=" << worst_light << '\n';
        }
    }
}
} // namespace

TEST(RendererMaterialCoverageGpu, FilteredReliefUnderCutoutShadow) {
    ASSERT_NO_FATAL_FAILURE(verify_relief(false));
    verify_relief(true);
}

namespace {
using RGB = std::array<float, 3>;
struct ReferencePaint {
    RGB   base;
    float roughness, metallic;
    RGB   emission;
};
// Authored linear factors are exactly representable. The final patch uses
// the same bytes as both sRGB colour and linear packed roughness/metal.
constexpr std::array paints{ReferencePaint{{.5F, .5F, .5F}, .5F, 0, {}}, ReferencePaint{{.125F, .25F, .75F}, 1, 0, {}},
                            ReferencePaint{{.875F, .625F, .25F}, .125F, 1, {}}, ReferencePaint{{0, 0, 0}, .25F, 0, {4, .5F, .0625F}},
                            ReferencePaint{{.5F, .75F, 1}, .75F, .5F, {2, 1, .25F}}};
constexpr Texel      swatch{10, 128, 224, 255};

scene::RenderWorldSnapshot material_chart() {
    using namespace assets;
    using namespace DirectX;
    AssetDatabase db;
    auto image = db.create("Chart RGB", Texture2DAsset{.image = texture(4, [](unsigned, unsigned) { return swatch; }), .extent = {4, 4}});
    auto world = test::world();
    world.lights.clear();
    world.environment.strength = 0;
    world.camera.position = {0, 0, -4};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = float(paints.size());
    world.camera.orthographic_height_m = 1;
    world.camera.far_distance_m = 10;
    for (unsigned i = 0; i < paints.size(); ++i) {
        auto const&   value = paints[i];
        MaterialAsset asset{};
        asset.surface.base_color = {value.base[0], value.base[1], value.base[2]};
        asset.surface.roughness = value.roughness;
        asset.surface.metallic = value.metallic;
        asset.surface.emission = {value.emission[0], value.emission[1], value.emission[2]};
        if (i + 1 == paints.size()) {
            for (auto property :
                 {MaterialProperty::BaseColorTexture, MaterialProperty::MetallicRoughnessTexture, MaterialProperty::EmissiveTexture})
                asset.textures.at(static_cast<unsigned>(property) - static_cast<unsigned>(MaterialProperty::BaseColorTexture)).texture =
                    image;
        }
        auto  id = db.create(std::format("Chart {}", i), asset);
        auto  saved = encode_native_asset(*db.find(id), {});
        auto  restored = decode_native_asset(saved, {});
        auto& row = world.sections.emplace_back(test::section(i + 1, PrimitiveKind::Plane));
        row.material = db.with_changes(std::span(&restored, 1), {}).resolve_material(id);
        XMStoreFloat4x4(&row.transform, XMMatrixRotationX(-XM_PIDIV2));
        test::set_translation(row, {float(i) - 2, 0, 0});
        row.bounds = test::bounds(row);
    }
    world.bounds = {{-2.5F, -.5F, -.01F}, {2.5F, .5F, .01F}};
    return world;
}

RGB expected_channel(unsigned patch, renderer::Output channel) {
    auto value = paints.at(patch);
    if (patch + 1 == paints.size()) {
        for (unsigned c = 0; c < 3; ++c) {
            double x = swatch[c] / 255.;
            float  linear = static_cast<float>(x <= .04045 ? x / 12.92 : std::pow((x + .055) / 1.055, 2.4));
            value.base[c] *= linear;
            value.emission[c] *= linear;
        }
        value.roughness *= swatch[1] / 255.F;
        value.metallic *= swatch[2] / 255.F;
    }
    using enum renderer::Output;
    if (channel == BaseColor)
        return value.base;
    if (channel == Emission)
        return value.emission;
    float x = channel == Roughness ? value.roughness : value.metallic;
    return {x, x, x};
}
} // namespace

TEST(RendererMaterialCoverageGpu, NativeMaterialChart) {
    using namespace renderer;
    graphics::Device   device(test::validation());
    auto const         world = material_chart();
    constexpr unsigned size = 32, width = size * paints.size();
    for (auto const& path : test::primary_cases) {
        SCOPED_TRACE(path.label);
        Renderer view(device, test::shader_assets());
        view.resize(width, size);
        for (auto channel : {Output::BaseColor, Output::Metallic, Output::Roughness, Output::Emission}) {
            SCOPED_TRACE(static_cast<int>(channel));
            FrameOptions frame{};
            frame.ambient_occlusion = false;
            frame.technique = Technique::Off;
            frame.output = channel;
            frame.surface_emission = true;
            path.apply(frame);
            view.set_capture_world(world, {&frame, 1});
            view.draw(world.camera, frame);
            auto const& plan = view.frame_plan();
            ASSERT_TRUE(plan.available());
            ASSERT_TRUE(path.matches(plan));
            ASSERT_FALSE(plan.executes(Stage::Lighting));
            auto pixels = view.capture_linear(channel);
            for (unsigned patch = 0; patch < paints.size(); ++patch) {
                SCOPED_TRACE(patch);
                auto expected = expected_channel(patch, channel);
                for (unsigned y = 1; y < size - 1; ++y)
                    for (unsigned x = 1; x < size - 1; ++x)
                        for (unsigned c = 0; c < 3; ++c) {
                            auto actual = pixels.pixels.at(4 * (y * width + patch * size + x) + c);
                            ASSERT_NEAR(actual, expected[c], patch + 1 == paints.size() ? .002F : .0001F) << x << " " << y << " " << c;
                        }
            }
        }
    }
}
