#include "engine/assets/native_asset_codec.h"
#include "tests/native/renderer/material_trial_fixture.h"
#include "tests/support/graphics.h"

#include <array>
#include <cmath>
#include <format>
#include <stdexcept>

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
    world.camera.far_distance_m = 30.F;
    auto const panel = [&](scene::EntityId id, float x, float z) -> assets::SurfaceMaterial& {
        auto& section = world.sections.emplace_back(test::section(id, assets::PrimitiveKind::Plane));
        XMStoreFloat4x4(&section.transform, XMMatrixScaling(2, 1, 2) * XMMatrixRotationX(-XM_PIDIV2));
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
            // Hold each published state for both controls, then promote exactly one level.
            frame.material_mip_upload_kib = 1U;
            frame.opaque_shading = tajs::scene::OpaqueShading::ForwardControl;
            auto const direct = draw(raster, world.camera, frame, footprint);
            EXPECT_EQ(raster.material_mips().resident_mip, mip);
            frame.opaque_shading = tajs::scene::OpaqueShading::VisibilityBuffer;
            auto const visible = draw(raster, world.camera, frame, footprint);
            auto const stats = raster.material_mips();
            EXPECT_EQ(stats.streamed, 1U);
            EXPECT_EQ(stats.pinned, 2U);
            EXPECT_EQ(stats.resident_mip, mip);
            EXPECT_EQ(stats.requested_mip, 0U);
            test::require_close_images(visible, direct, 3U, rgb_tolerance, "Visibility vs raster");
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
    for (unsigned path = 0; path < 3; ++path) {
        SCOPED_TRACE(path);
        Renderer view(device, test::shader_assets());
        view.resize(width, size);
        for (auto channel : {Output::BaseColor, Output::Metallic, Output::Roughness, Output::Emission}) {
            SCOPED_TRACE(static_cast<int>(channel));
            FrameOptions frame{};
            frame.ambient_occlusion = false;
            frame.technique = Technique::Off;
            frame.output = channel;
            frame.surface_emission = true;
            frame.opaque_shading = path == 0 ? scene::OpaqueShading::ForwardControl : scene::OpaqueShading::VisibilityBuffer;
            if (path == 2)
                frame.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
            view.set_capture_world(world, {&frame, 1});
            view.draw(world.camera, frame);
            auto const& plan = view.frame_plan();
            ASSERT_TRUE(plan.available());
            ASSERT_EQ(plan.primary.effective, path == 2 ? FrameProvider::SoftwarePrimary : FrameProvider::HardwareRaster);
            if (path != 2)
                ASSERT_EQ(plan.effective.opaque_shading, frame.opaque_shading);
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
