#include "tests/support/primary_cases.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/assets/native_import.h"
#include "engine/platform/heightmap_image.h"

#include <exr.h>

#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <format>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs;
using tajs::test::require;

std::vector<std::uint8_t> fixture() {
    std::array<float, 32> pixels{};
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        pixels[i] = 2;
        pixels[i + 1] = .5F;
        pixels[i + 2] = 4;
        pixels[i + 3] = 1;
    }
    exr_part part{};
    require(exr_rgba_float_to_part(nullptr, pixels.data(), 4, 2, 4, EXR_PIXEL_FLOAT, &part) == EXR_SUCCESS,
            "Could not create the HDR fixture.");
    exr_image image{};
    image.num_parts = 1;
    image.parts = &part;
    void*       data = nullptr;
    std::size_t bytes = 0;
    auto const  result = exr_save_to_memory(&data, &bytes, nullptr, &image, EXR_COMPRESSION_ZIP);
    exr_part_free(nullptr, &part);
    require(result == EXR_SUCCESS, "Could not encode the HDR fixture.");
    std::vector<std::uint8_t> encoded(static_cast<std::uint8_t const*>(data), static_cast<std::uint8_t const*>(data) + bytes);
    std::free(data);
    return encoded;
}

DirectX::XMFLOAT3 center_rgb(core::LinearImage const& image) {
    auto const pixel = (std::size_t(image.height / 2) * image.width + image.width / 2) * 4;
    return {image.pixels[pixel], image.pixels[pixel + 1], image.pixels[pixel + 2]};
}

void close_rgb(core::LinearImage const& image, DirectX::XMFLOAT3 expected, char const* message, float tolerance = .003F) {
    auto const actual = center_rgb(image);
    if (!std::isfinite(actual.x) || !std::isfinite(actual.y) || !std::isfinite(actual.z) || std::abs(actual.x - expected.x) >= tolerance ||
        std::abs(actual.y - expected.y) >= tolerance || std::abs(actual.z - expected.z) >= tolerance) {
        throw std::runtime_error(std::format("{} Got ({}, {}, {}), expected ({}, {}, {}).", message, actual.x, actual.y, actual.z,
                                             expected.x, expected.y, expected.z));
    }
}

void verify(graphics::Device& device, std::filesystem::path const& shaders, std::filesystem::path const& directory) {
    std::filesystem::create_directories(directory);
    auto const source = directory / "hdr-fixture.exr";
    auto const bytes = fixture();
    {
        std::ofstream out(source, std::ios::binary);
        out.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        require(static_cast<bool>(out), "Could not write the isolated EXR source.");
    }
    assets::AssetDatabase database;
    auto const texture = assets::import_texture_asset(database, source, assets::read_texture_source(source, assets::AssetKind::Texture2D));
    // Separate source keys keep a color texture and environment authored as
    // different assets even when their underlying encoded image is shared.
    auto const environment = database.create("HDR environment", assets::read_texture_source(source, assets::AssetKind::EnvironmentTexture));
    std::vector<assets::AssetRecord> records;
    for (auto const& record : database.records()) {
        records.push_back(assets::decode_native_asset(assets::encode_native_asset(record, directory), directory));
    }
    std::filesystem::remove(source);
    auto        reopened = assets::AssetDatabase::from_records(records);
    auto const* texture_asset = reopened.find(texture)->get<assets::Texture2DAsset>();
    auto const* environment_asset = reopened.find(environment)->get<assets::EnvironmentTextureAsset>();
    require(texture_asset && environment_asset && texture_asset->image->encoded == bytes && environment_asset->encoded == bytes,
            "Native HDR assets must preserve encoded source bytes and reopen without the source file.");
    auto const heights = platform::decode_heightmap_image(bytes);
    close_rgb(heights, {2, .5F, 4}, "EXR numeric height samples were normalized or clipped.");

    renderer::Renderer renderer(device, shaders);
    renderer.resize(48, 32);
    auto world = test::world();
    world.environment.strength = 0;
    world.lights.front().properties.intensity = 0;
    world.camera.position = {0, 0, -3};
    world.camera.yaw = 0;
    world.camera.pitch = 0;
    auto section = test::section(37);
    section.material.base_color = {0, 0, 0};
    section.material.emission = {1, 1, 1};
    section.material.emissive_texture.image = texture_asset->image;
    // Automatic color interpretation must still respect the scene-linear EXR
    // container instead of applying the usual sRGB emissive-map fallback.
    world.sections.push_back(section);
    static_cast<void>(test::publish(renderer, world, true));
    renderer::FrameOptions options;
    options.output = renderer::Output::Lighting;
    options.ambient_occlusion = false;
    renderer.draw(world.camera, options);
    close_rgb(renderer.capture_linear(options.output), {2, .5F, 4},
              "EXR material upload lost floating-point range or applied an sRGB transfer function.");

    // The fallback hemisphere is an environment source, just like an HDR map.
    // Its strength scales reflected illumination but must never scale emission.
    // Exercise all material producers so a hidden/zero-strength environment
    // cannot leave residual raster light while reference transport is dark.
    for (auto const& primary : test::primary_cases) {
        auto provider = options;
        primary.apply(provider);
        world.environment.strength = 1;
        static_cast<void>(test::publish(renderer, world, true));
        renderer.draw(world.camera, provider);
        auto const unit = center_rgb(renderer.capture_linear(provider.output));
        require(unit.x > 2.001F && unit.y > .501F && unit.z > 4.001F,
                "The environment-strength fixture must expose measurable reflected illumination.");
        for (float strength : {0.F, .25F, 2.F}) {
            world.environment.strength = strength;
            static_cast<void>(test::publish(renderer, world, true));
            renderer.draw(world.camera, provider);
            close_rgb(renderer.capture_linear(provider.output),
                      {2 + strength * (unit.x - 2), .5F + strength * (unit.y - .5F), 4 + strength * (unit.z - 4)},
                      "Fallback environment strength must scale reflected light independently of HDR emission.", .00004F);
        }
    }
    world.environment.strength = 0;
    auto& emitter = world.sections.front().material;
    emitter.emission = {.5F, 4, .125F};
    for (float gain : {0.F, 8.F}) {
        emitter.emission_strength = gain;
        static_cast<void>(test::publish(renderer, world, true));
        // EXR (2, .5, 4) times the emitter gives (1, 2, .5) before gain.
        auto check = [&](renderer::FrameOptions frame) {
            frame.exposure_ev = 3;
            renderer.draw(world.camera, frame);
            auto const image = renderer.capture_linear(frame.output);
            close_rgb(image, {gain, 2 * gain, .5F * gain}, "Emission must combine EXR, RGB amplitude and gain once before exposure.");
            EXPECT_NEAR(scene::rec709_luminance(center_rgb(image)), 1.6791 * gain, .0001);
        };
        for (auto const& primary : test::primary_cases) {
            SCOPED_TRACE(primary.label);
            auto frame = options;
            primary.apply(frame);
            check(frame);
            EXPECT_TRUE(primary.matches(renderer.frame_plan()));
        }
        auto path = options;
        path.output = renderer::Output::PathReference;
        path.reference_samples = path.reference_bounces = 1;
        check(path);
        EXPECT_TRUE(renderer.frame_plan().executes(renderer::Stage::Reference));
    }

    world.sections.clear();
    world.environment.strength = .5F;
    world.environment.encoded = std::make_shared<std::vector<std::uint8_t> const>(environment_asset->encoded);
    static_cast<void>(test::publish(renderer, world, false));
    options.output = renderer::Output::Lighting;
    renderer.draw(world.camera, options);
    close_rgb(renderer.capture_linear(options.output), {1, .25F, 2}, "Imported EXR environment radiance or intensity changed.");
    device.wait_idle();
}
} // namespace

TEST(RendererHdrAssetsGpu, Contracts) {
    tajs::test::TestDirectory temp;
    auto                      validation = tajs::test::validation(graphics::ValidationMode::Api);
    graphics::Device          device(validation);
    verify(device, tajs::test::shader_assets(), temp.path());
    std::cout
        << "HDR texture/environment import, offline native reopen, numeric heightmaps, float raster/path uploads, and fallback environment strength passed.\n";
}
