#include "tests/support/graphics.h"
#include "engine/assets/gltf.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/assets/native_import.h"
#include "engine/graphics/memory/hdr_texture.h"
#include "engine/platform/hdr_image.h"
#include "engine/platform/image.h"
#include "engine/scene/authoring.h"
#include "engine/scene/scene_instances.h"
#include "tests/support/render_fixture.h"
#include "thirdparty/nlohmann/json.hpp"

#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tajs;
using Json = nlohmann::json;
using tajs::test::require;
void near_value(float value, float expected, char const* message) {
    if (std::abs(value - expected) >= .005F || !std::isfinite(value)) {
        throw std::runtime_error(std::string(message) + " Expected " + std::to_string(expected) + ", got " + std::to_string(value) + ".");
    }
}

void native_import(std::filesystem::path const& directory) {
    std::filesystem::create_directories(directory);
    Json document{{"asset", {{"version", "2.0"}}},
                  {"extensionsUsed", {"EXT_lights_image_based"}},
                  {"extensionsRequired", {"EXT_lights_image_based"}},
                  {"scene", 0},
                  {"images", Json::array()}};
    document["scenes"] = Json::array({Json::object()});
    document["scenes"][0]["extensions"]["EXT_lights_image_based"]["light"] = 0;
    Json mips = Json::array();
    for (unsigned mip = 0; mip < 2; ++mip) {
        Json            images = Json::array();
        unsigned const  size = 4U >> mip;
        core::RgbaImage pixels{.width = size, .height = size, .pixels = std::vector<std::uint8_t>(size * size * 4U)};
        for (std::size_t sample = 0; sample < pixels.pixels.size(); sample += 4U) {
            pixels.pixels[sample + (mip == 0 ? 0U : 2U)] = 255;
            pixels.pixels[sample + 3] = 128;
        }
        for (unsigned face = 0; face < 6; ++face) {
            auto const    filename = "mip-" + std::to_string(mip) + "-face-" + std::to_string(face) + ".png";
            auto const    encoded = platform::encode_texture_png(pixels);
            std::ofstream output(directory / filename, std::ios::binary);
            output.write(reinterpret_cast<char const*>(encoded.data()), static_cast<std::streamsize>(encoded.size()));
            images.push_back(document["images"].size());
            document["images"].push_back({{"uri", filename}});
        }
        mips.push_back(std::move(images));
    }
    auto coefficients = Json::array();
    for (unsigned i = 0; i < 9; ++i) {
        coefficients.push_back({i == 0 ? 10.F : 0.F, 0.F, 0.F});
    }
    document["extensions"]["EXT_lights_image_based"]["lights"] = {{{"name", "Authored light"},
                                                                   {"intensity", 2.F},
                                                                   {"rotation", {0.F, .70710678F, 0.F, .70710678F}},
                                                                   {"specularImageSize", 4},
                                                                   {"specularImages", mips},
                                                                   {"irradianceCoefficients", coefficients}}};
    auto const path = directory / "image-based.gltf";
    {
        std::ofstream output(path);
        output << document.dump();
    }
    auto const imported = assets::load_gltf(path);
    require(imported.environments.size() == 1 && imported.environments[0].image_based && imported.images.empty(),
            "An image-based light must retain its source definition without turning cube faces into unrelated material textures.");
    auto const lighting = imported.environments[0].image_based;
    require(lighting->radiance_mips.size() == 2, "Import must retain the supplied roughness-level count.");
    near_value(lighting->radiance_mips[0].pixels[0], 255.F / 128, "Base RGBD radiance must retain HDR range.");
    near_value(lighting->radiance_mips[1].pixels[2], 255.F / 128, "The roughness mip must retain its authored blue radiance.");
    assets::AssetDatabase database;
    auto const            composition = assets::import_model_scene(database, path, imported);
    auto const&           graph = database.find(composition)->get<assets::SceneAsset>()->graph;
    auto const            preview = scene::extract_render_world(graph, database);
    require(preview.environment.image_based == lighting && preview.environment.strength == 2,
            "Composition extraction must publish its authored environment and intensity.");
    scene::SceneDocument level;
    auto const           placement = scene::place_asset(level, database, composition);
    require(level.active_environment == 0 && !scene::extract_render_world(level, database).environment.image_based,
            "A linked Scene must leave the containing Scene's lighting selection untouched.");
    auto const projection = scene::resolve_scene_instances(level, database);
    auto const origin = std::ranges::find_if(projection.origins, [&](auto const& member) {
        return member.instance == placement && projection.graph.has<scene::Environment>(member.entity);
    });
    require(origin != projection.origins.end(), "An imported Scene's environment remains available as an inherited component.");
    auto const active = origin->entity;
    level.active_environment = active;
    scene::place_asset(level, database, composition, {3, 0, 0});
    require(level.active_environment == active, "Placing another scene must preserve an existing active environment.");
    auto const scene_record = assets::AssetRecord{
        .id = assets::new_asset_id(), .name = "IBL", .payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{level})};
    auto const  reopened_scene = assets::decode_native_asset(assets::encode_native_asset(scene_record, directory), directory);
    auto const& reopened_level = reopened_scene.get<assets::SceneAsset>()->graph;
    require(scene::extract_render_world(reopened_level, database).environment.image_based == lighting,
            "Native Level reopen must preserve the inherited active environment reference.");
    auto const texture_id = preview.environment.texture;
    auto const encoded = assets::encode_native_asset(*database.find(texture_id), directory);
    auto const reopened = assets::decode_native_asset(encoded, directory);
    auto const restored = reopened.get<assets::EnvironmentTextureAsset>()->image_based;
    require(restored && restored->radiance_mips[1].pixels == lighting->radiance_mips[1].pixels &&
                restored->irradiance[0].x == lighting->irradiance[0].x,
            "Native environment storage must retain float mips and SH coefficients exactly.");
    document["extensions"]["EXT_lights_image_based"]["lights"][0]["specularImages"][1][0] = 0;
    {
        std::ofstream output(path);
        output << document.dump();
    }
    bool rejected = false;
    try {
        static_cast<void>(assets::load_gltf(path));
    } catch (std::exception const&) {
        rejected = true;
    }
    require(rejected, "An incorrect cube mip size must fail explicitly.");
}

core::LinearImage constant(unsigned width, unsigned height, DirectX::XMFLOAT3 color) {
    core::LinearImage image{.width = width, .height = height, .pixels = std::vector<float>(std::size_t(width) * height * 4U)};
    for (std::size_t i = 0; i < image.pixels.size(); i += 4U) {
        image.pixels[i] = color.x;
        image.pixels[i + 1] = color.y;
        image.pixels[i + 2] = color.z;
        image.pixels[i + 3] = 1;
    }
    return image;
}

void gpu(std::filesystem::path const& shaders, graphics::ValidationMode validation) {
    std::cout << "[IBL] Creating hardware device with "
              << (validation == graphics::ValidationMode::Gpu ? "GPU validation" : "API debug layer") << std::endl;
    graphics::Device device(validation);
    std::cout << "[IBL] Uploading exact authored mip chain" << std::endl;
    std::array mips{constant(16, 8, {2, 0, 0}), constant(8, 4, {0, 0, 70000})};
    auto       exact = graphics::upload_hdr_texture_mips(device, mips, L"Authored roughness validation");
    require(exact.mip_levels == 2 && exact.srv_format == DXGI_FORMAT_R32G32B32A32_FLOAT,
            "Authored mip upload must preserve count and choose precision from every level.");
    auto read = graphics::read_hdr_texture(device, *exact.resource.Get(), graphics::SampledTexture::read_state, 1);
    near_value(read.pixels[2], 70000, "The authored mip must not be replaced by an average of mip zero.");
    std::cout << "[IBL] Float32 roughness mip readback passed; creating renderer" << std::endl;
    auto environment = std::make_shared<assets::ImageBasedEnvironment>();
    environment->source_face_size = 4;
    environment->radiance_mips = {constant(16, 8, {1, 0, 0}), constant(8, 4, {0, 0, 3})};
    float const factor = std::sqrt(4 * std::numbers::pi_v<float>) * std::numbers::pi_v<float>;
    environment->irradiance[0] = {2 * factor, 3 * factor, 4 * factor};
    auto world = test::world();
    world.lights.front().properties.intensity = 0;
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 2;
    world.environment.encoded =
        std::make_shared<std::vector<std::uint8_t> const>(platform::encode_radiance_hdr(environment->radiance_mips[0]));
    world.environment.image_based = environment;
    world.environment.strength = 2;
    world.sections = {test::section(1)};
    auto& material = world.sections[0].material;
    material.base_color = {.5F, .25F, .125F};
    material.index_of_refraction = 1;
    material.specular_factor = 0;
    renderer::Renderer viewer(device, shaders);
    viewer.resize(33, 25);
    for (unsigned mode = 0; mode < 3; ++mode) {
        auto const name = mode == 0 ? "raster" : mode == 1 ? "visibility buffer" : "software primary";
        std::cout << "[IBL] Publishing diffuse SH fixture: " << name << std::endl;
        renderer::FrameOptions options;
        options.ambient_occlusion = false;
        options.primary_visibility = mode == 2   ? tajs::scene::PrimaryVisibility::SoftwareRay
                                     : mode == 1 ? tajs::scene::PrimaryVisibility::VisibilityBuffer
                                                 : tajs::scene::PrimaryVisibility::Raster;
        static_cast<void>(test::publish(viewer, world, true));
        std::cout << "[IBL] Drawing diffuse SH fixture: " << name << std::endl;
        viewer.draw(world.camera, options);
        std::cout << "[IBL] Reading diffuse SH fixture: " << name << std::endl;
        auto       image = viewer.capture_linear();
        auto const pixel = (std::size_t(12) * 33 + 16) * 4U;
        near_value(image.pixels[pixel], 2, "Diffuse SH must reach every primary shading provider.");
        near_value(image.pixels[pixel + 1], 1.5F, "Diffuse irradiance must include albedo and strength exactly once.");
        near_value(image.pixels[pixel + 2], 1, "Diffuse irradiance must preserve independent color channels.");
        std::cout << "[IBL] Diffuse SH passed: " << name << std::endl;
    }
    material.metallic = 1;
    material.base_color = {1, 1, 1};
    material.roughness = 1;
    material.index_of_refraction = 1.5F;
    material.specular_factor = 1;
    std::cout << "[IBL] Publishing fully rough metal fixture" << std::endl;
    static_cast<void>(test::publish(viewer, world, true));
    renderer::FrameOptions options;
    options.ambient_occlusion = false;
    std::cout << "[IBL] Drawing fully rough metal fixture" << std::endl;
    viewer.draw(world.camera, options);
    auto       specular = viewer.capture_linear();
    auto const pixel = (std::size_t(12) * 33 + 16) * 4U;
    near_value(specular.pixels[pixel], 0, "A fully rough metal must sample the authored final roughness mip.");
    near_value(specular.pixels[pixel + 2], 6, "The supplied roughness range must span only the supplied levels.");
    device.wait_idle();
    std::cout << "[IBL] Authored final roughness mip passed" << std::endl;
}
} // namespace

TEST(RendererImageBasedEnvironment, NativeRoundtrip) {
    tajs::test::TestDirectory temp;
    native_import(temp.path());
}

TEST(RendererImageBasedEnvironmentGpu, MipUploadAndDiffuseLighting) {
    gpu(tajs::test::shader_assets(), tajs::test::validation(graphics::ValidationMode::Api));
}
