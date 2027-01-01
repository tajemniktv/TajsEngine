#include "tests/native/scene/scene_fixture.h"
#include "engine/assets/native_import.h"
#include "engine/assets/material_edit.h"
#include "engine/platform/png.h"
#include "tests/support/environment.h"
#include "tests/support/gpu_gate.h"
#include "engine/scene/scene_instances.h"
#include "tests/support/graphics.h"
#include "engine/platform/image.h"
#include "engine/assets/texture_product.h"
#include "engine/renderer/materials/texture_product_upload.h"
#include "tests/support/render_fixture.h"
#include "tests/support/primary_cases.h"
#include "tests/support/tm1_specular.h"
#include "tests/support/block_palette.h"
#include "engine/renderer/diagnostics/completed_frame.h"
#include "tests/support/required_allocation_fault.h"
#include <numbers>
#include "tools/capture/source_model.h"
#include "engine/renderer/materials/material_textures.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/diagnostics/pipeline_statistics.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <thread>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

using tajs::test::require;

constexpr unsigned width = 360;
constexpr unsigned height = 240;
using Pixels = std::vector<std::uint8_t>;

const std::uint8_t* pixel(const Pixels& image, unsigned x, unsigned y) { return image.data() + (y * width + x) * 4; }

bool half_matches(const Pixels& a, const Pixels& b, bool right) {
    for (unsigned y = 0; y < height; ++y) {
        const auto* first = pixel(a, right ? width / 2 : 0, y);
        if (!std::equal(first, first + 2 * width, pixel(b, right ? width / 2 : 0, y))) {
            return false;
        }
    }
    return true;
}

bool has_sample(const Pixels& image, unsigned from, unsigned to, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = from; x < to; ++x) {
            const auto* p = pixel(image, x, y);
            if (std::abs(int(p[0]) - r) <= 1 && std::abs(int(p[1]) - g) <= 1 && std::abs(int(p[2]) - b) <= 1) {
                return true;
            }
        }
    }
    return false;
}

std::shared_ptr<const assets::ImageAsset> solid_texture(bool visible) {
    // Keep distinct CPU asset identities even when multiple instances use the same tiny PNG.
    static constexpr std::uint8_t blue[]{
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
        0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xde, 0x00, 0x00, 0x00,
        0x0c, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x10, 0x32, 0xbe, 0x0f, 0x00, 0x01, 0x7f, 0x01, 0x25, 0xde,
        0x1d, 0xf0, 0xb2, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
    };
    static constexpr std::uint8_t red[]{
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
        0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xde, 0x00, 0x00, 0x00,
        0x0c, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x78, 0xae, 0x25, 0x09, 0x00, 0x03, 0x26, 0x01, 0x2b, 0x54,
        0xc3, 0x43, 0xd8, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
    };
    const auto bytes = visible ? std::span(red) : std::span(blue);
    return std::make_shared<assets::ImageAsset>(assets::ImageAsset{{bytes.begin(), bytes.end()}});
}

void check_bindless_slots(renderer::Renderer& viewer) {
    auto document = test::world();
    document.camera.position = {0, 0, -6};
    constexpr unsigned texture_count = 260;
    for (unsigned index = 0; index < texture_count; ++index) {
        auto& object = document.sections.emplace_back(test::section(document.sections.size() + 1));
        object.transform._41 = 120;
        object.material.base_color = {1, 1, 1};
        object.material.base_color_texture.image = solid_texture(false);
    }
    auto& visible = document.sections.back();
    visible.transform._41 = 0;
    visible.material.base_color_texture.image = solid_texture(true);

    const auto initial = test::publish(viewer, document, false);
    require(initial.texture_uploads == texture_count, "All 260 distinct material texture views should publish.");
    renderer::FrameOptions frame;
    frame.output = renderer::Output::BaseColor;
    frame.ambient_occlusion = false;
    const auto capture = [&] {
        viewer.draw(document.camera, frame);
        return viewer.capture();
    };
    const auto many = capture();
    require(has_sample(many, width / 2 - 1, width / 2 + 1, 231, 42, 25), "A visible texture above slot 255 must sample its own SRV.");
    viewer.draw(document.camera, frame, renderer::FrameExecution::Queued);
    // Keep the highest binding resident while freeing earlier slots used by a submitted frame.
    document.sections.erase(document.sections.begin(), document.sections.end() - 1);
    require(test::publish(viewer, document, false).texture_uploads == 0,
            "Removing lower texture slots must preserve the retained high binding.");
    require(capture() == many, "Releasing earlier textures must preserve the high binding's pixels.");
    std::cout << "Verified 260 material views and sampling past slot 255.\n";
}

void check_textured_primitives(renderer::Renderer& viewer) {
    // Two red rows above two green rows. A constant UV cannot resolve both colors.
    static constexpr std::uint8_t stripes[]{
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02,
        0x00, 0x00, 0x00, 0x04, 0x08, 0x02, 0x00, 0x00, 0x00, 0x2b, 0x8d, 0x79, 0x6e, 0x00, 0x00, 0x00, 0x15, 0x49, 0x44, 0x41,
        0x54, 0x78, 0x9c, 0x63, 0xfc, 0xcf, 0x00, 0x02, 0x4c, 0x60, 0x92, 0x81, 0x91, 0x01, 0xcc, 0x85, 0xf2, 0x00, 0x27, 0x57,
        0x02, 0x05, 0x89, 0xd8, 0xce, 0x52, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
    };
    const auto preview = platform::decode_texture_image(stripes, 2);
    require(preview.width == 1 && preview.height == 2 && preview.pixels == Pixels{255, 0, 0, 255, 0, 255, 0, 255},
            "Texture thumbnails must retain aspect ratio, RGBA channel order and top-down rows after scaling.");
    constexpr unsigned side = 80;
    viewer.resize(side, side);
    auto document = test::world();
    document.camera.position = {0, 0, -5};
    document.lights.front().properties.intensity = 0;
    auto& object = document.sections.emplace_back(test::section(document.sections.size() + 1));
    object.material.base_color = {0, 0, 0};
    object.material.emission = {4, 4, 4};
    object.material.emissive_texture = {
        std::make_shared<assets::ImageAsset>(assets::ImageAsset{{std::begin(stripes), std::end(stripes)}}),
        0,
        assets::TextureAddress::Clamp,
        assets::TextureAddress::Clamp,
    };
    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    frame.reference_samples = 1;
    frame.reference_bounces = 1;
    for (const auto kind : {assets::PrimitiveKind::Box, assets::PrimitiveKind::Column}) {
        object.mesh = assets::primitive_mesh(kind);
        const bool column = kind == assets::PrimitiveKind::Column;
        test::set_scale(object, column ? DirectX::XMFLOAT3{1, 2, 1} : DirectX::XMFLOAT3{2, 2, 2});
        object.transform._42 = column ? -1.0f : 0.0f;
        test::publish(viewer, document, true);
        for (const auto output : {renderer::Output::Lighting, renderer::Output::PathReference}) {
            frame.output = output;
            viewer.draw(document.camera, frame);
            const auto  image = viewer.capture_linear(output);
            const auto* upper = image.pixels.data() + (30 * side + side / 2) * 4;
            const auto* lower = image.pixels.data() + (50 * side + side / 2) * 4;
            require(upper[0] > 3.5f && upper[1] < 0.2f && lower[0] < 0.2f && lower[1] > 3.5f,
                    "Native primitives must resolve distinct UVs in raster lighting and the path reference.");
        }
    }
}

void check_block_compression(graphics::Device& device, renderer::Renderer& viewer) {
    using assets::TextureCompression;
    using assets::TextureColorSpace;
    constexpr unsigned  side = 80;
    constexpr auto      center = (side / 2 * side + side / 2) * 4;
    platform::RgbaImage pixels{12, 8, std::vector<std::uint8_t>(12 * 8 * 4, 96)};
    const std::array    products{
        assets::build_texture_product(pixels, {TextureColorSpace::SRgb, TextureCompression::BC1, true}),
        assets::build_texture_product(pixels, {TextureColorSpace::SRgb, TextureCompression::BC3, true}),
        assets::build_texture_product(pixels, {TextureColorSpace::Linear, TextureCompression::BC5, true}),
        assets::build_texture_product(pixels, {TextureColorSpace::SRgb, TextureCompression::BC7, false}),
    };
    const std::array requests{
        renderer::texture_product_upload(products[0], L"BC1 test"),
        renderer::texture_product_upload(products[1], L"BC3 test"),
        renderer::texture_product_upload(products[2], L"BC5 test"),
        renderer::texture_product_upload(products[3], L"BC7 test"),
    };
    const auto           textures = graphics::upload_sampled_textures(device, requests);
    constexpr std::array formats{DXGI_FORMAT_BC1_UNORM_SRGB, DXGI_FORMAT_BC3_UNORM_SRGB, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB};
    for (std::size_t i = 0; i < textures.size(); ++i) {
        const auto description = textures[i].resource->GetDesc();
        require(description.Format == formats[i] && textures[i].srv_format == formats[i] && description.Width == 12 &&
                    description.Height == 8 && description.MipLevels == (i == 3 ? 1 : 4),
                "The authored compression or mip policy did not reach the native texture.");
    }

    // Flat 12 x 8 tangent-space normal with an oblique positive-Z orientation.
    static constexpr std::uint8_t normal_image[]{
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x0c, 0x00,
        0x00, 0x00, 0x08, 0x08, 0x06, 0x00, 0x00, 0x00, 0xcd, 0xe4, 0x1e, 0xf1, 0x00, 0x00, 0x00, 0x1a, 0x49, 0x44, 0x41, 0x54, 0x78,
        0x9c, 0x63, 0x3c, 0xd1, 0xf0, 0xe2, 0x3f, 0x03, 0x09, 0x80, 0x89, 0x14, 0xc5, 0x20, 0x30, 0xaa, 0x81, 0x81, 0x08, 0x00, 0x00,
        0xe5, 0x80, 0x03, 0x3f, 0x5e, 0xe9, 0x43, 0x88, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
    };
    // RGB and non-binary alpha for the BC3/BC7 versus BC1 coverage check.
    static constexpr std::uint8_t color_image[]{
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x0c, 0x00,
        0x00, 0x00, 0x08, 0x08, 0x06, 0x00, 0x00, 0x00, 0xcd, 0xe4, 0x1e, 0xf1, 0x00, 0x00, 0x00, 0x1a, 0x49, 0x44, 0x41, 0x54, 0x78,
        0x9c, 0x63, 0xd4, 0x5c, 0xf5, 0x2e, 0x81, 0x81, 0x04, 0xc0, 0x44, 0x8a, 0x62, 0x10, 0x18, 0xd5, 0xc0, 0x40, 0x04, 0x00, 0x00,
        0x4a, 0xb6, 0x02, 0x31, 0x27, 0x76, 0x91, 0xfc, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
    };
    const auto image = [](std::span<const std::uint8_t> bytes) {
        return std::make_shared<assets::ImageAsset>(assets::ImageAsset{{bytes.begin(), bytes.end()}});
    };
    viewer.resize(side, side);
    auto document = test::world();
    document.camera.position = {0, 0, -4};
    document.lights.front().properties.direction = {0, 0, -1};
    document.lights.front().properties.color = {1, 1, 1};
    document.lights.front().properties.intensity = 10;
    auto& object = document.sections.emplace_back(test::section(document.sections.size() + 1));
    test::set_scale(object, {2, 2, 1});
    object.material.base_color = {1, 1, 1};
    object.material.roughness = 1;
    object.material.specular_factor = 0;
    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    frame.reference_samples = 1;
    frame.reference_bounces = 1;
    const auto paint = [&](renderer::Output output) {
        frame.output = output;
        test::publish(viewer, document, output == renderer::Output::PathReference);
        viewer.draw(document.camera, frame);
        return viewer.capture();
    };
    const auto reference = [&] {
        frame.output = renderer::Output::PathReference;
        test::publish(viewer, document, true);
        viewer.draw(document.camera, frame);
        return viewer.capture_linear(frame.output).pixels.at(center);
    };
    const auto center_matches = [&](const Pixels& left, const Pixels& right, int tolerance) {
        for (unsigned i = 0; i < 3; ++i) {
            if (std::abs(int(left[center + i]) - int(right[center + i])) > tolerance)
                return false;
        }
        return true;
    };

    const auto unmapped = paint(renderer::Output::Normals);
    const auto unmapped_trace = reference();
    object.material.normal_texture.image = image(normal_image);
    // The constant PNG encodes (200, 128, 232). The near box face has
    // T = +X, B = -Y and N = -Z. Derive each expectation independently
    // of the other GPU path, before display remapping.
    const auto check_normal = [&](bool reconstruct_z) {
        constexpr double x = 145.0 / 255.0;
        constexpr double y = 1.0 / 255.0;
        const double     z = reconstruct_z ? std::sqrt(1.0 - x * x - y * y) : 209.0 / 255.0;
        const double     length = std::hypot(x, y, z);
        const auto       actual = viewer.capture_linear(renderer::Output::Normals);
        const std::array expected{x / length, -y / length, -z / length};
        for (unsigned i = 0; i < expected.size(); ++i) {
            EXPECT_NEAR(actual.pixels.at(center + i), expected[i], .001) << "component " << i << ", BC5 " << reconstruct_z;
        }
    };
    const auto mapped = paint(renderer::Output::Normals);
    check_normal(false);
    const auto traced = reference();
    require(!center_matches(unmapped, mapped, 12), "A test normal map did not affect the raster shading normal.");
    if (std::abs(unmapped_trace - traced) <= .025f) {
        throw std::runtime_error(std::format("Path reference missed the oblique normal fixture ({} vs {}).", unmapped_trace, traced));
    }
    object.material.normal_texture.compression = TextureCompression::BC5;
    require(center_matches(mapped, paint(renderer::Output::Normals), 2), "BC5 changed the decoded raster normal.");
    check_normal(true);
    require(std::abs(traced - reference()) < .015f, "BC5 changed the decoded path reference normal.");

    object.material.normal_texture = {};
    object.material.metallic = 1.F;
    object.material.metallic_roughness_texture.image = image(color_image);
    const auto roughness = paint(renderer::Output::Roughness);
    const auto metallic = paint(renderer::Output::Metallic);
    require(!center_matches(roughness, metallic, 5), "Metallic and roughness fixture needs distinct channels.");
    object.material.metallic_roughness_texture.compression = TextureCompression::BC5MetallicRoughness;
    require(center_matches(roughness, paint(renderer::Output::Roughness), 2), "BC5 failed to restore roughness in green.");
    require(center_matches(metallic, paint(renderer::Output::Metallic), 2), "BC5 failed to restore metallic in blue.");
    object.material.metallic_roughness_texture = {};
    object.material.metallic = 0.F;
    object.material.base_color_texture.image = image(color_image);
    object.material.alpha_cutoff = .25f;
    const auto rgba = paint(renderer::Output::BaseColor);
    const auto covered = paint(renderer::Output::Depth);
    object.material.base_color_texture.compression = TextureCompression::BC1;
    require(!center_matches(covered, paint(renderer::Output::Depth), 4), "BC1 did not apply its binary alpha mask.");
    for (const auto format : {TextureCompression::BC3, TextureCompression::BC7}) {
        object.material.base_color_texture.compression = format;
        require(center_matches(covered, paint(renderer::Output::Depth), 1), "Compressed RGBA lost continuous alpha coverage.");
        require(center_matches(rgba, paint(renderer::Output::BaseColor), 5), "Compressed RGBA sampled the wrong color or endpoint.");
    }
}

void run(const std::filesystem::path& assets, graphics::ValidationMode validate) {
    auto imported = capture::open_source_model(test::lab_directory / "Sources" / "Textured.gltf");
    auto document = scene::extract_render_world(imported.document, imported.assets);
    require(document.sections.size() == 2 && document.sections[0].mesh && document.sections[0].mesh == document.sections[1].mesh,
            "Two imported nodes should share one source mesh.");
    document.camera = {};
    document.camera.position = {0, 0, -6};

    graphics::Device   device(validate);
    auto const         resources = std::make_shared<renderer::RenderResources>(device);
    renderer::Renderer viewer(device, assets, resources);
    viewer.resize(width, height);
    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    const auto initial = test::publish(viewer, document, true);
    require(initial.meshes_in_use == 1 && initial.mesh_uploads == 1 && initial.texture_uploads == 4 && initial.ray_tlas_rebuilt,
            "The imported instances must share mesh and typed texture GPU allocations.");
    const auto capture = [&](renderer::Output output) {
        frame.output = output;
        viewer.draw(document.camera, frame);
        return viewer.capture();
    };

    const auto base_color = capture(renderer::Output::BaseColor);
    {
        renderer::Renderer second(device, assets, resources);
        second.resize(width, height);
        auto const shared = test::publish(second, document, true);
        require(shared.meshes_in_use == 1 && shared.mesh_uploads == 0 && shared.texture_uploads == 0,
                "Independent views should reuse immutable geometry and texture uploads through the shared owner.");
        second.draw(document.camera, frame);
        require(second.capture() == base_color, "A second view should render the same inputs with its own descriptors and targets.");
        auto reference = frame;
        reference.output = renderer::Output::PathReference;
        reference.reference_samples = reference.reference_bounces = 1U;
        viewer.draw(document.camera, reference);
        second.draw(document.camera, reference);
        require(second.capture_linear(renderer::Output::PathReference).pixels ==
                    viewer.capture_linear(renderer::Output::PathReference).pixels,
                "Independent views must preserve the same textured path radiance.");
        viewer.draw(document.camera, frame);
        second.resize(width / 2U, height / 2U);
        require(viewer.capture() == base_color, "Resizing another view must preserve the first view's rendering products.");
    }
    frame.gpu_frustum_culling = false;
    require(capture(renderer::Output::BaseColor) == base_color, "GPU indirect draws should preserve the raster material output.");
    frame.gpu_frustum_culling = true;
    require(base_color.size() == 4 * width * height, "Unexpected viewport image format.");
    for (unsigned from : {0U, width / 2}) {
        require(has_sample(base_color, from, from + width / 2, 224, 42, 33), "The sRGB red texture color changed.");
        require(has_sample(base_color, from, from + width / 2, 24, 165, 102), "The sRGB green texture color changed.");
    }
    const auto roughness = capture(renderer::Output::Roughness);
    const auto metallic = capture(renderer::Output::Metallic);
    require(has_sample(roughness, 0, width / 2, 52, 52, 52) && has_sample(roughness, 0, width / 2, 202, 202, 202),
            "Roughness must read the linear green channel.");
    require(has_sample(metallic, 0, width / 2, 35, 35, 35) && has_sample(metallic, 0, width / 2, 183, 183, 183),
            "Metallic must read the linear blue channel.");

    const auto masked_depth = capture(renderer::Output::Depth);
    const auto original_cutoff = document.sections.front().material.alpha_cutoff;
    document.sections[0].material.alpha_cutoff = 0.0f;
    const auto alpha_edit = test::publish(viewer, document, true);
    require(!alpha_edit.ray_tlas_rebuilt && !alpha_edit.ray_blas_uploaded && !alpha_edit.ray_tlas_refitted,
            "Material coverage should update without rebuilding ray geometry.");
    require(!half_matches(masked_depth, capture(renderer::Output::Depth), false), "Opening the cutout should change camera coverage.");
    document.sections[0].material.alpha_cutoff = original_cutoff;

    // Angle the light so the left panel's hole projects onto a visible area of the receiver,
    // outside both panels' camera footprints. The receiver stays visible in both cases.
    const auto original_direction = document.lights.front().properties.direction;
    document.lights.front().properties.direction = {-0.8f, 0, -1};
    auto receiver = test::section(imported.document.next_entity_id);
    test::set_translation(receiver, {0, 0, 2});
    test::set_scale(receiver, {8, 4, 0.2f});
    document.sections.push_back(receiver);
    test::publish(viewer, document, true);
    constexpr unsigned sample_x = 186;
    constexpr unsigned sample_y = 120;
    frame.technique = renderer::Technique::RayTraced;
    const auto ray_hole = capture(renderer::Output::Visibility);
    frame.technique = renderer::Technique::Hard;
    const auto raster_hole = capture(renderer::Output::Visibility);

    document.sections[0].material.alpha_cutoff = 0.0f;
    test::publish(viewer, document, true);
    const auto raster_blocked = capture(renderer::Output::Visibility);
    frame.technique = renderer::Technique::RayTraced;
    const auto ray_blocked = capture(renderer::Output::Visibility);
    require(pixel(ray_hole, sample_x, sample_y)[0] > 240 && pixel(ray_blocked, sample_x, sample_y)[0] < 15,
            "Software shadows must pass through masked texels and stop at opaque texels.");
    require(pixel(raster_hole, sample_x, sample_y)[0] > 240 && pixel(raster_blocked, sample_x, sample_y)[0] < 15,
            "The raster shadow map must preserve the same hole as software rays.");
    frame.technique = renderer::Technique::Hard;
    document.sections.pop_back();
    document.lights.front().properties.direction = original_direction;
    document.sections[0].material.alpha_cutoff = original_cutoff;
    document.sections[0].material.roughness = 0.25f;
    test::publish(viewer, document, true);
    const auto after = capture(renderer::Output::Roughness);
    require(!half_matches(roughness, after, false) && half_matches(roughness, after, true),
            "An authored roughness override must only change its own instance.");
    const auto unchanged = test::publish(viewer, document, true);
    require(unchanged.mesh_uploads == 0 && unchanged.texture_uploads == 0 && unchanged.instance_bytes == 0 && !unchanged.ray_tlas_rebuilt,
            "Unchanged material instances should reuse their GPU resources.");

    const auto  first_entity = document.sections.front().id;
    auto const  projection = scene::resolve_scene_instances(imported.document, imported.assets);
    auto const* placement = projection.graph.try_get<scene::StaticMeshComponent>(first_entity);
    require(placement != nullptr, "The first evaluated surface must reference its authored placement.");
    const auto                    mesh = imported.assets.find(placement->mesh)->get<assets::StaticMeshAsset>();
    const auto&                   slot = mesh->slots.at(mesh->primitives.front().slot);
    assets::MaterialInstanceAsset painted;
    painted.parent = slot.material;
    painted.overrides.surface.roughness = .25f;
    painted.overridden.set(static_cast<unsigned>(assets::MaterialProperty::Roughness));
    const auto painted_id = imported.assets.create("Rough panel", painted);
    auto       edited = projection.graph;
    scene::set_material_slot(edited, first_entity, slot.identifier(), painted_id);
    require(scene::store_scene_edits(imported.document, projection, edited), "The painted slot must create an instance override.");
    const auto saved = tajs::test::scene_bytes(assets::new_asset_id(), "Textured", imported.document);
    const auto reopened = tajs::assets::decode_native_asset(saved, {});
    auto       restored = scene::extract_render_world(reopened.get<tajs::assets::SceneAsset>()->graph, imported.assets);
    require(restored.sections.size() == 2 && restored.sections.front().id == document.sections.front().id &&
                restored.sections[0].mesh == restored.sections[1].mesh && restored.sections.front().material.base_color_texture.image &&
                restored.sections.front().material.roughness == 0.25f,
            "Saving must preserve imported asset sharing, stable IDs, and material overrides.");
    test::publish(viewer, restored, true);
    require(after == capture(renderer::Output::Roughness), "Reopening must produce matching material output.");
    check_bindless_slots(viewer);
    check_textured_primitives(viewer);
    check_block_compression(device, viewer);
}
} // namespace

TEST(RendererTexturedSceneGpu, TangentChart) {
    using namespace tajs;
    using namespace renderer;
    graphics::Device   device(test::validation());
    Renderer           viewer(device, test::shader_assets());
    constexpr unsigned side = 17;
    viewer.resize(side, side);
    auto world = test::world();
    world.camera.position = {0, 0, -4};
    auto& row = world.sections.emplace_back(test::section(1));
    auto  mesh = std::make_shared<assets::MeshAsset>(*row.mesh);
    mesh->texcoord_mask = 3;
    mesh->tangent_texcoord = 1;
    // The supplied smooth tangent belongs to UV1 and differs deliberately
    // from both flat triangle derivatives. UV0 follows +X, UV1 follows +Y.
    for (auto& v : mesh->vertices) {
        v.uv1 = {v.position.y + .5F, v.position.x + .5F};
        if (v.normal.z < -.9F)
            v.tangent = {.6F, .8F, 0, 1};
    }
    row.mesh = mesh;
    assets::AssetDatabase database;
    auto const            image =
        std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png({1, 1, {204, 128, 230, 255}})});
    auto const                  texture = database.create("Tilt", assets::Texture2DAsset{.image = image});
    auto const                  material = database.create("Two charts", assets::MaterialAsset{});
    assets::AssetTextureBinding binding{.texture = texture};
    for (auto const& provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        auto frame = geometry_fixture_options(Output::Normals);
        provider.apply(frame);
        for (unsigned mode : {0U, 1U, 2U, 3U}) {
            SCOPED_TRACE(mode);
            binding.texcoord = mode == 0 ? 0 : 1;
            binding.transform.scale = {mode == 2 ? -1.F : mode == 3 ? 2.F : 1.F, 1.F};
            binding.transform.offset = {mode == 3 ? .125F : 0.F, 0.F};
            database.set_material_texture(material, "normal_texture", binding);
            auto const authored = database.resolve_authored_material(material);
            database.validate_authored_material_geometry(*mesh, authored);
            row.material = database.resolve_material(material);
            assets::validate_material_geometry(*mesh, row.material);
            auto missing = *mesh;
            missing.texcoord_mask &= ~(1U << binding.texcoord);
            EXPECT_THROW(database.validate_authored_material_geometry(missing, authored), std::runtime_error);
            EXPECT_THROW(assets::validate_material_geometry(missing, row.material), std::runtime_error);
            test::publish(viewer, world, frame.software_primary());
            viewer.draw(world.camera, frame);
            ASSERT_TRUE(viewer.frame_plan().available());
            ASSERT_TRUE(provider.matches(viewer.frame_plan()));
            auto const   normal = viewer.capture_linear(Output::Normals);
            double const len = std::hypot(153., 1., 205.);
            // +X/-Y, authored tangent and cross(-Z,T), or mirrored -Y/+X.
            double const     x = mode == 0 ? 153. : mode != 2 ? 153 * .6 + .8 : 1.;
            double const     y = mode == 0 ? -1. : mode != 2 ? 153 * .8 - .6 : -153.;
            std::array const expected{x / len, y / len, -205. / len};
            for (unsigned c = 0; c < 3; ++c)
                EXPECT_NEAR(normal.pixels.at((side * side / 2) * 4 + c), expected[c], .001);
        }
    }
    device.wait_idle();
}

TEST(RendererTexturedSceneGpu, NormalHemisphereSpecularBoundary) {
    using namespace tajs;
    using namespace renderer;
    using enum assets::TextureCompression;
    graphics::Device   device(test::validation());
    Renderer           viewer(device, test::shader_assets());
    constexpr unsigned side = 17, center = side * side / 2 * 4;
    viewer.resize(side, side);
    auto world = test::world();
    world.camera.position = {0, 0, -4};
    auto& material = world.sections.emplace_back(test::section(1)).material;
    material.roughness = .5F;
    material.metallic = 1;
    material.base_color = {1, 1, 1};
    auto& light = world.lights.front();
    light.entity = 2;
    light.kind = scene::LightKind::Directional;
    light.properties.direction = {0, 0, -1};
    light.properties.color = {1, 1, 1};
    light.properties.intensity = 1;
    light.properties.shadows = false;
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
    frame.transmission = frame.participating_media = false;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;

    // One code straddles the tangent plane. The second pair also
    // exercises out-of-disk XY, which clamps reconstructed Z to zero.
    for (auto const& provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        provider.apply(frame);
        for (unsigned x : {204U, 255U}) {
            for (auto codec : {None, BC5, BC7}) {
                std::array<float, 2> radiance{};
                for (unsigned z : {127U, 128U}) {
                    SCOPED_TRACE(std::format("x={} z={} codec={}", x, z, int(codec)));
                    std::vector<std::uint8_t> bytes(16 * 16 * 4, 255);
                    for (unsigned i = 0; i < bytes.size(); i += 4) {
                        bytes[i] = static_cast<std::uint8_t>(x);
                        bytes[i + 1] = 128;
                        bytes[i + 2] = static_cast<std::uint8_t>(z);
                    }
                    core::RgbaImage const source{16, 16, std::move(bytes)};
                    auto const            product =
                        assets::build_texture_product(source, {assets::TextureColorSpace::Linear, codec}, {.enabled = false});
                    auto const component = [&](unsigned channel) {
                        auto const code = codec == BC7   ? test::mode6_channel(product, 0, 0, 0, channel)
                                          : codec == BC5 ? test::block_channel(product, 0, 0, 0, channel)
                                                         : source.pixels[channel] / 255.;
                        return 2 * code - 1;
                    };
                    material.normal_texture.image =
                        std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png(source)});
                    material.normal_texture.compression = codec;
                    test::publish(viewer, world, frame.software_primary());
                    double const     nx = component(0), ny = component(1);
                    double const     nz = codec == BC5 ? std::sqrt(std::max(0., 1 - nx * nx - ny * ny)) : component(2);
                    double const     len = std::hypot(nx, ny, nz);
                    bool const       fallback = nz <= 0;
                    std::array const expected = fallback ? std::array{0., 0., -1.} : std::array{nx / len, -ny / len, -nz / len};
                    for (auto output : {Output::Normals, Output::DirectSpecular}) {
                        select_frame_output(frame, output);
                        viewer.draw(world.camera, frame);
                        ASSERT_TRUE(viewer.frame_plan().available());
                        ASSERT_TRUE(provider.matches(viewer.frame_plan()));
                        auto const image = viewer.capture_linear(output);
                        if (output == Output::Normals) {
                            for (unsigned c = 0; c < 3; ++c)
                                EXPECT_NEAR(image.pixels.at(center + c), expected[c], .001);
                        } else {
                            radiance[z - 127] = image.pixels.at(center);
                            // Unit white metal, V=L=N, alpha=1/4: D/4=4/pi.
                            if (fallback)
                                EXPECT_NEAR(radiance[z - 127], 4. / std::numbers::pi, .003);
                        }
                    }
                }
                std::cout << std::format("TM1 {} x={} codec={} specular Z127={} Z128={}\n", provider.label, x, int(codec), radiance[0],
                                         radiance[1]);
                if (codec == BC5)
                    EXPECT_EQ(radiance[0], radiance[1]);
                else if (codec == None)
                    EXPECT_LT(radiance[1], radiance[0] * .1F);
            }
        }
    }
    // At the center of the box the geometric normal is -Z and
    // the mapped azimuth is (1,-1/255). Cross the view horizon
    // while holding the triangle plane and the light fixed.
    using namespace test::tm1;
    using enum HemisphereCorrection;
    constexpr Vec face{0, 0, -1};
    auto const    tangent = unit({1, -1. / 255, 0});
    frame.capture_guides = true;
    select_frame_output(frame, Output::DirectSpecular);
    enum class Layer { Base, Paint, Coat };
    for (auto layer : {Layer::Base, Layer::Paint, Layer::Coat}) {
        for (auto codec : {None, BC5}) {
            assets::TextureBinding map;
            core::RgbaImage        ramp{4, 4, {}};
            for (unsigned i = 0; i < 16; ++i) {
                ramp.pixels.insert(ramp.pixels.end(), {255, 128, 128, 255});
            }
            map.image = std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png(ramp)});
            map.compression = codec;
            material = {};
            material.base_color = {0, 0, 0};
            material.specular_factor = layer == Layer::Coat ? 0.F : 1.F;
            material.index_of_refraction = 1.5F;
            material.roughness = .5F;
            if (layer == Layer::Paint) {
                auto& paint = material.masked_layer.emplace();
                paint.mask.image = test::texel({255, 0, 0, 255});
                paint.normal_map = map;
                paint.color = {0, 0, 0};
            } else if (layer == Layer::Coat) {
                material.coat = 1;
                material.coat_roughness = .5F;
                material.coat_normal_texture = map;
            } else {
                material.normal_texture = map;
            }
            for (auto const& provider : test::primary_cases) {
                provider.apply(frame);
                test::publish(viewer, world, frame.software_primary());
                auto const uploaded = viewer.material_mips().uploaded_bytes;
                for (double yaw : {-.04, 0., .04, .14}) {
                    world.camera.yaw = float(yaw);
                    world.camera.position.x = -3.5F * std::tan(float(yaw));
                    Vec const view{-std::sin(yaw), 0, -std::cos(yaw)};
                    for (auto mode : {Current, LimitXY, Tilt, Both, ViewIndependent, Current}) {
                        SCOPED_TRACE(
                            std::format("{} layer={} BC5={} yaw={} mode={}", provider.label, int(layer), codec == BC5, yaw, int(mode)));
                        // Solve the boundary in angles, independently of the
                        // shader's projection. Elevation is above the plane.
                        bool const   limit = codec == BC5 && (mode == LimitXY || mode == Both);
                        double const elevation = codec == None ? std::atan2(1., std::hypot(255., 1.)) : limit ? std::acos(254. / 255.) : 0.;
                        auto const   direction = [&](double angle) -> Vec {
                            return {tangent[0] * std::cos(angle), tangent[1] * std::cos(angle), -std::sin(angle)};
                        };
                        double const horizon = std::max(0., std::atan(tangent[0] * std::tan(yaw)));
                        bool const   rejected = elevation <= (mode == ViewIndependent ? 0. : horizon);
                        Vec const    tilted = unit({direction(horizon)[0], direction(horizon)[1], direction(horizon)[2] - 1. / 255});
                        Vec const    expected = !rejected ? direction(elevation) : mode == Tilt || mode == Both ? tilted : face;
                        frame.normal_comparison = {.hemisphere = mode};
                        viewer.draw(world.camera, frame);
                        auto const done = viewer.latest_completed_frame();
                        ASSERT_TRUE(done && done->plan.available() && provider.matches(done->plan));
                        ASSERT_EQ(done->plan.effective.normal_comparison, frame.normal_comparison);
                        EXPECT_EQ(done->stage_shader(Stage::Surface).contains("-normal-filter"), mode != Current);
                        EXPECT_EQ(done->stage_shader(Stage::Lighting).contains("-normal-filter"), mode != Current);
                        if (mode != Current) {
                            EXPECT_TRUE(done->plan.lighting_history_invalidated);
                        }
                        EXPECT_EQ(viewer.material_mips().uploaded_bytes, uploaded);
                        ASSERT_EQ(viewer.capture_surface_ids().pixels.at(center / 4), 1U);
                        auto const guide = viewer.capture_linear(Output::Normals);
                        auto const value = viewer.capture_linear(Output::DirectSpecular).pixels.at(center);
                        for (unsigned c = 0; c < 3; ++c) {
                            EXPECT_NEAR(guide.pixels.at(center + c), layer == Layer::Coat ? face[c] : expected[c], .001);
                        }
                        double const prediction = specular(expected, view, face, .5);
                        EXPECT_NEAR(value, prediction, .005 * prediction + 1e-6);
                        if (layer == Layer::Base && (mode == ViewIndependent || mode == Tilt || mode == Current)) {
                            auto lighting = frame;
                            select_frame_output(lighting, Output::Lighting);
                            viewer.draw(world.camera, lighting);
                            ASSERT_TRUE(provider.matches(viewer.frame_plan()));
                            ASSERT_EQ(viewer.frame_plan().effective.normal_comparison, frame.normal_comparison);
                            auto const combined = viewer.capture_linear(Output::Lighting).pixels.at(center);
                            EXPECT_NEAR(combined, prediction, .005 * prediction + 1e-6);
                            std::cout << std::format("Primary {} BC5={} yaw={} mode={} nz={} specular={} lighting={}\n", provider.label,
                                                     codec == BC5, yaw, hemisphere_names.at(unsigned(mode)), -guide.pixels.at(center + 2),
                                                     value, combined);
                        }
                        if (layer == Layer::Base && codec == BC5 && (mode == LimitXY || mode == Both)) {
                            std::cout << std::format("Horizon {} yaw={} mode={} nz={} light={} expected={}\n", provider.label, yaw,
                                                     hemisphere_names.at(unsigned(mode)), -guide.pixels.at(center + 2), value, prediction);
                        }
                    }
                }
            }
        }
    }
    // A mapped normal can face this light, but the geometric surface
    // cannot. No adjustment may turn it into a reflected path.
    world.camera.position.x = world.camera.yaw = 0;
    light.properties.direction = {.8F, 0, .6F};
    material.normal_texture = material.coat_normal_texture;
    material.specular_factor = 1;
    for (auto const& provider : test::primary_cases) {
        provider.apply(frame);
        test::publish(viewer, world, frame.software_primary());
        for (auto mode : {Current, LimitXY, Tilt, Both, ViewIndependent}) {
            frame.normal_comparison.hemisphere = mode;
            viewer.draw(world.camera, frame);
            ASSERT_TRUE(provider.matches(viewer.frame_plan()));
            EXPECT_NEAR(viewer.capture_linear(Output::DirectSpecular).pixels.at(center), 0., 1e-6);
        }
    }
    device.wait_idle();
}

TEST(RendererTexturedSceneGpu, PackedStaticGeometry) {
    using namespace tajs;
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    struct RestoreOptions {
        graphics::GraphicsDiagnosticsOptions saved = graphics::graphics_diagnostics_options();
        ~RestoreOptions() { graphics::configure_graphics_diagnostics(saved); }
    } restore;
    auto collection = restore.saved;
    collection.submission_counters = true;
    graphics::configure_graphics_diagnostics(collection);
    Renderer packed(device, test::shader_assets(), resources);
    Renderer control(device, test::shader_assets());
    packed.resize(width, height);
    control.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    // Publishing one new mesh at a time gives the control independent buffers.
    // The clipped middle row tests compaction across unequal primitive counts.
    for (auto kind :
         {assets::PrimitiveKind::Box, assets::PrimitiveKind::Cone, assets::PrimitiveKind::Sphere, assets::PrimitiveKind::Cylinder}) {
        auto&       row = world.sections.emplace_back(test::section(world.sections.size() + 1U, kind));
        float const positions[] = {-1.25F, 80.F, 0.F, 1.25F};
        test::set_translation(row, {positions[world.sections.size() - 1U], 0, 0});
        ASSERT_EQ(test::publish(control, world, false).mesh_uploads, 1U);
    }
    ASSERT_EQ(test::publish(packed, world, false).mesh_uploads, 4U);
    auto const                first = world.sections.front().mesh;
    auto const                last = world.sections.back().mesh;
    D3D12_GPU_VIRTUAL_ADDRESS pool = 0;
    {
        auto const a = resources->find_mesh(*first);
        auto const b = resources->find_mesh(*last);
        ASSERT_TRUE(a && b && a->pooled && b->pooled);
        EXPECT_EQ(a->vertices.Get(), b->vertices.Get());
        EXPECT_EQ(a->indices.Get(), b->indices.Get());
        EXPECT_GT(b->first_index, 0U);
        EXPECT_GT(b->base_vertex, 0);
        pool = a->vertex_view.BufferLocation;
        EXPECT_EQ(b->previous_vertex_view.BufferLocation, pool);
    }
    auto compare = [&](bool indirect) {
        FrameOptions frame{.technique = Technique::Hard, .ambient_occlusion = false};
        frame.gpu_frustum_culling = frame.gpu_shadow_culling = false;
        control.draw(world.camera, frame);
        frame.gpu_frustum_culling = frame.gpu_shadow_culling = frame.gpu_occlusion_culling = indirect;
        packed.draw(world.camera, frame);
        auto const finished = packed.latest_completed_frame();
        ASSERT_TRUE(finished);
        if (world.sections.size() == 4) {
            auto const& stats = finished->workload.submissions;
            auto const& depth = stats[static_cast<unsigned>(Stage::DepthPrepass)];
            auto const& intervals = finished->geometry_intervals;
            auto const  primary = std::ranges::find(intervals, Stage::DepthPrepass, &GeometryInterval::stage);
            ASSERT_NE(primary, intervals.end());
            std::uint64_t expected = 0;
            for (unsigned i = 0; i < world.sections.size(); ++i)
                if (!indirect || i != 1)
                    expected += world.sections[i].mesh->indices.size() / 3;
            EXPECT_EQ(primary->primitives, expected);
            EXPECT_GT(primary->passing_samples, 0U);
            EXPECT_GT(primary->vertex_invocations, 0U);
            EXPECT_EQ(depth.batches, 4U);
            EXPECT_EQ(depth.bindings, 1U);
            EXPECT_EQ(depth.indirect, indirect ? 1U : 0U);
            EXPECT_EQ(depth.direct, indirect ? 0U : 4U);
            auto const& cull = stats[static_cast<unsigned>(Stage::Culling)];
            ASSERT_EQ(cull.gpu_counts_valid, indirect);
            if (indirect) {
                EXPECT_EQ(cull.gpu_commands, 3U);
                EXPECT_EQ(cull.rejected, 1U);
            }
        }
        auto const truth = control.capture_visibility();
        auto const actual = packed.capture_visibility();
        EXPECT_EQ(actual.depth, truth.depth);
        EXPECT_EQ(actual.identities, truth.identities);
        test::require_close_images(
            packed.capture_linear(), control.capture_linear(), 3, [](float, float) { return .00001F; },
            "Packed mesh draw and shadow offsets");
    };
    compare(false);
    compare(true);
    // The last mesh retains its original suballocation when the first is
    // removed and its own material moves to the independent layer draw.
    world.sections.erase(world.sections.begin());
    world.sections.back().material.alpha_blend = true;
    world.sections.back().material.opacity = .5F;
    test::publish(control, world, false);
    EXPECT_EQ(test::publish(packed, world, false).mesh_uploads, 0U);
    EXPECT_FALSE(resources->find_mesh(*first));
    auto const retained = resources->find_mesh(*last);
    ASSERT_TRUE(retained);
    EXPECT_EQ(retained->vertex_view.BufferLocation, pool);
    compare(true);
}

TEST(RendererTexturedSceneGpu, OcclusionQueryCostAndCoverage) {
    using namespace tajs;
    using namespace renderer;
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency() || !graphics::graphics_diagnostics_options().gpu_timestamps)
        GTEST_SKIP() << "Direct queue GPU timestamps unavailable.";
    struct RestoreOptions {
        graphics::GraphicsDiagnosticsOptions saved = graphics::graphics_diagnostics_options();
        ~RestoreOptions() { graphics::configure_graphics_diagnostics(saved); }
    } restore;
    auto collection = restore.saved;
    collection.submission_counters = collection.detailed_gpu = collection.ray_counters = false;
    graphics::configure_graphics_diagnostics(collection);
    constexpr unsigned         samples = 21;
    graphics::GpuTimestamps    timer(device, 1);
    graphics::OcclusionQueries queries(device, 256);
    auto                       finish = [&](ID3D12GraphicsCommandList& list) {
        timer.stamp(list, 1);
        timer.resolve(list);
        device.submit(true);
        std::array<double, 1> elapsed{};
        std::array<bool, 1>   valid{};
        timer.read(elapsed, valid);
        require(valid[0], "GPU query qualification requires valid timestamps");
        return elapsed[0];
    };
    // Empty intervals isolate begin/end and batched resolution. They exclude
    // proxy rasterization, traversal, indirect compaction and CPU readback.
    for (unsigned count : {0U, 1U, 16U, 256U}) {
        std::array<double, samples> times{};
        std::vector<std::uint64_t>  results(count);
        for (unsigned i = 0; i < samples + 4; ++i) {
            auto& list = device.begin();
            timer.stamp(list, 0);
            for (unsigned q = 0; q < count; ++q) {
                queries.begin(list, q);
                queries.close(list, q);
            }
            queries.resolve(list, count);
            auto const elapsed = finish(list);
            if (count) {
                ASSERT_TRUE(queries.read(results));
                ASSERT_TRUE(std::ranges::all_of(results, [](auto n) { return n == 0; }));
            }
            if (i >= 4)
                times[i - 4] = elapsed;
        }
        std::ranges::sort(times);
        std::cout << "Empty occlusion intervals=" << count << " gpu_median_ms=" << times[10] << " p95_ms=" << times[19] << '\n';
    }
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 12.F;
    world.camera.orthographic_height_m = 8.F;
    auto wall = test::section(1);
    test::set_scale(wall, {14.F, 10.F, .2F});
    world.sections = {wall};
    auto sphere = test::section(2, assets::PrimitiveKind::Sphere);
    for (unsigned i = 0; i < 60; ++i) {
        sphere.id = i + 2;
        test::set_translation(sphere, {float(i % 10) - 4.5F, float(i / 10) - 2.5F, 2.F});
        world.sections.push_back(sphere);
    }
    Renderer view(device, test::shader_assets());
    view.resize(768, 512);
    for (bool covered : {false, true}) {
        test::set_translation(world.sections.front(), {covered ? 0.F : 30.F, 0, 0});
        test::publish(view, world, false);
        FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
        frame.gpu_frustum_culling = true;
        frame.gpu_occlusion_culling = false;
        view.draw(world.camera, frame);
        auto const reference = view.capture_visibility();
        for (auto method : {DepthPrediction::Off, DepthPrediction::Enabled, DepthPrediction::OrderedPrefix}) {
            frame.depth_prediction = method;
            frame.gpu_occlusion_culling = method != DepthPrediction::Off;
            // Keep the measured renderer identical. Only the outer query
            // and its resolve differ between adjacent alternating samples.
            std::array<std::array<double, samples>, 2> times{};
            std::uint64_t                              passed = 0;
            for (unsigned i = 0; i < samples + 4; ++i) {
                for (unsigned j = 0; j < 2; ++j) {
                    unsigned const q = (i + j) % 2;
                    view.prepare(world.camera, frame);
                    auto& list = device.begin();
                    timer.stamp(list, 0);
                    if (q)
                        queries.begin(list);
                    view.record(world.camera, frame);
                    if (q)
                        queries.end(list);
                    auto const elapsed = finish(list);
                    view.collect_diagnostics();
                    if (q)
                        passed = queries.result();
                    if (i >= 4) {
                        ASSERT_EQ(view.frame_plan().effective.depth_prediction, method);
                        times[q][i - 4] = elapsed;
                    }
                }
            }
            EXPECT_GT(passed, 0U);
            auto const actual = view.capture_visibility();
            EXPECT_EQ(reference.depth, actual.depth);
            EXPECT_EQ(reference.identities, actual.identities);
            for (auto& series : times)
                std::ranges::sort(series);
            // Collect individual depth pass queries outside the timing runs.
            collection.submission_counters = true;
            graphics::configure_graphics_diagnostics(collection);
            view.draw(world.camera, frame);
            auto const completed = view.latest_completed_frame();
            ASSERT_TRUE(completed);
            std::uint64_t primary = 0, recovered = 0;
            for (auto const& interval : completed->geometry_intervals) {
                if (interval.stage == Stage::DepthPrepass)
                    primary += interval.passing_samples;
                if (interval.stage == Stage::OcclusionCulling)
                    recovered += interval.passing_samples;
            }
            ASSERT_GT(primary + recovered, 0U);
            collection.submission_counters = false;
            graphics::configure_graphics_diagnostics(collection);
            std::cout << "Camera occlusion covered=" << covered << " method="
                      << (method == DepthPrediction::Off       ? "frustum"
                          : method == DepthPrediction::Enabled ? "previous"
                                                               : "prefix")
                      << " gpu_median_ms=" << times[0][10] << " p95_ms=" << times[0][19] << " queried_median_ms=" << times[1][10]
                      << " queried_p95_ms=" << times[1][19] << " frame_samples=" << passed << " primary_samples=" << primary
                      << " recovery_samples=" << recovered << '\n';
        }
    }
}

TEST(RendererTexturedSceneGpu, FragmentedMaterialDemand) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         view(device, test::shader_assets(), resources);
    view.resize(width, height);
    auto  world = test::world();
    auto& box = world.sections.emplace_back(test::section(1));
    auto  mesh = std::make_shared<assets::MeshAsset>();
    for (unsigned i = 0; i < 4096; ++i) {
        float x = (i % 64) / 64.F - .5F, y = (i / 64) / 64.F - .5F;
        mesh->vertices.push_back({.position = {x, y, 0}, .normal = {0, 0, -1}, .uv = {0, 0}});
        mesh->vertices.push_back({.position = {x + 1.F / 64, y, 0}, .normal = {0, 0, -1}, .uv = {1, 0}});
        mesh->vertices.push_back({.position = {x, y + 1.F / 64, 0}, .normal = {0, 0, -1}, .uv = {0, 1}});
        mesh->indices.insert(mesh->indices.end(), {3 * i, 3 * i + 2, 3 * i + 1});
    }
    // Neither repeated references nor unused vertices add work to the
    // chart bounds pass. A raw vertex sweep would include this outlier.
    mesh->vertices.push_back({.position = {0, 0, 0}, .normal = {0, 0, -1}, .uv = {90, 90}});
    mesh->indices.insert(mesh->indices.end(), {0, 2, 1});
    mesh->texcoord_mask = 1;
    mesh->min = {-.5F, -.5F, 0};
    mesh->max = {.5F, .5F, 0};
    box.mesh = mesh;
    world.bounds = box.bounds = test::bounds(box);
    auto& camera = world.camera;
    camera.position = {0, 0, -6};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = camera.orthographic_height_m = 2;
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.material_mip_upload_kib = 512;
    unsigned count = 0;
    bool     first_use = true;
    for (auto* binding : {&box.material.normal_texture, &box.material.metallic_roughness_texture, &box.material.metallic_texture,
                          &box.material.occlusion_texture}) {
        ++count;
        binding->image = std::make_shared<assets::ImageAsset const>(assets::ImageAsset{
            platform::encode_texture_png({256, 256, std::vector<std::uint8_t>(256U * 256U * 4U, static_cast<std::uint8_t>(120 + count))})});
        if (count != 1 && count != 4)
            continue;
        view.set_interactive_world(world, frame);
        // A full chart covers 360 / (2 * 64) pixels at first. After the
        // camera cut it covers 180, beyond mip one's 128 texels.
        for (float extent : {2.F, 1.F / 32.F, 2.F}) {
            camera.orthographic_width_m = camera.orthographic_height_m = extent;
            view.prepare(camera, frame);
            EXPECT_EQ(view.material_mips().requests, count);
            EXPECT_EQ(view.material_mips().requested_mip, extent == 2.F ? 2U : 0U);
            EXPECT_EQ(view.material_mips().chart_builds, first_use ? 1U : 0U);
            EXPECT_EQ(view.material_mips().chart_vertices, first_use ? 3U * 4096 : 0U);
            EXPECT_EQ(view.material_mips().chart_cache_hits, first_use ? 0U : 1U);
            first_use = false;
        }
    }
    // Share mesh-local data. A second viewport with different projection
    // must compute its own demand without partitioning these triangles again.
    {
        Renderer peer(device, test::shader_assets(), resources);
        peer.resize(width, height);
        auto close = camera;
        close.orthographic_width_m = close.orthographic_height_m = 1.F / 32.F;
        peer.set_interactive_world(world, frame);
        peer.prepare(close, frame);
        EXPECT_EQ(peer.material_mips().chart_builds, 0U);
        EXPECT_EQ(peer.material_mips().chart_cache_hits, 1U);
        EXPECT_EQ(peer.material_mips().requested_mip, 0U);
        view.prepare(camera, frame);
        EXPECT_EQ(view.material_mips().requested_mip, 2U);
        EXPECT_EQ(view.material_mips().merged_mip, 0U);
    }
    view.prepare(camera, frame);
    EXPECT_EQ(view.material_mips().merged_mip, 2U);
    // A material edit changes projection demand without changing mesh-local
    // islands. Each chart now spans one texel over nearly three pixels.
    auto& scale = box.material.normal_texture.transform.scale;
    scale = {1.F / 256, 1.F / 256};
    view.set_interactive_world(world, frame);
    view.prepare(camera, frame);
    EXPECT_EQ(view.material_mips().chart_builds, 0U);
    EXPECT_EQ(view.material_mips().requested_mip, 0U);
    // Replace the mesh with the same entity, counts and topology. Retain the
    // previous mesh in the caller to distinguish retirement from expiration.
    scale = {1, 1};
    auto replacement = std::make_shared<assets::MeshAsset>(*mesh);
    for (auto& vertex : replacement->vertices) {
        vertex.uv.x /= 256;
        vertex.uv.y /= 256;
    }
    std::weak_ptr<RenderMesh> previous = resources->find_mesh(*mesh);
    ASSERT_FALSE(previous.expired());
    box.mesh = replacement;
    view.set_interactive_world(world, frame);
    view.prepare(camera, frame);
    EXPECT_EQ(view.material_mips().chart_builds, 1U);
    EXPECT_EQ(view.material_mips().chart_cache_hits, 0U);
    EXPECT_TRUE(previous.expired());
    EXPECT_EQ(view.material_mips().requested_mip, 0U);
    box.mesh = mesh;
    view.set_interactive_world(world, frame);
    view.prepare(camera, frame);
    EXPECT_EQ(view.material_mips().chart_builds, 1U);
    EXPECT_EQ(view.material_mips().chart_cache_hits, 0U);
    EXPECT_EQ(view.material_mips().requested_mip, 2U);
    // Exactly one of 4097 islands spans a texel across almost three
    // pixels. Its request must survive every other island, including
    // when it is the uneven tail of the work.
    for (unsigned narrow : {0U, 1024U, 2048U, 4096U}) {
        SCOPED_TRACE(narrow);
        auto       islands = std::make_shared<assets::MeshAsset>(*mesh);
        auto const first = static_cast<unsigned>(islands->vertices.size());
        islands->vertices.insert(islands->vertices.end(), mesh->vertices.begin(), mesh->vertices.begin() + 3);
        islands->indices.insert(islands->indices.end(), {first, first + 2, first + 1});
        auto const start = narrow == 4096U ? first : 3 * narrow;
        islands->vertices[start + 1].uv.x = 1.F / 256;
        islands->vertices[start + 2].uv.y = 1.F / 256;
        box.mesh = islands;
        view.set_interactive_world(world, frame);
        view.prepare(camera, frame);
        EXPECT_EQ(view.material_mips().chart_vertices, 3U * 4097);
        EXPECT_EQ(view.material_mips().requested_mip, 0U);
        if (narrow == 4096) {
            // A second, uncached mesh uses the already saturated products.
            // Resolve the first placement's tail before building its charts.
            auto  repeated = world;
            auto& second = repeated.sections.emplace_back(test::section(2));
            second.mesh = mesh;
            second.material = box.material;
            second.bounds = test::bounds(second);
            view.set_interactive_world(repeated, frame);
            view.prepare(camera, frame);
            EXPECT_EQ(view.material_mips().requests, 8U);
            EXPECT_EQ(view.material_mips().chart_cache_hits, 1U);
            EXPECT_EQ(view.material_mips().chart_builds, 0U);
            EXPECT_EQ(view.material_mips().requested_mip, 0U);
        }
    }
    // Points and lines use one chart. A stray first vertex must not
    // turn the two referenced texels into a full-width UV range.
    for (auto topology : {assets::MeshTopology::Lines, assets::MeshTopology::Points}) {
        auto short_mesh = std::make_shared<assets::MeshAsset>();
        short_mesh->topology = topology;
        short_mesh->shading = assets::MeshShading::Unlit;
        short_mesh->texcoord_mask = 1;
        short_mesh->min = {-.125F, 0, 0};
        short_mesh->max = {.125F, 0, 0};
        short_mesh->vertices = {{.position = {0, 0, 0}, .normal = {0, 0, -1}, .uv = {90, 90}},
                                {.position = short_mesh->min, .normal = {0, 0, -1}, .uv = {0, 0}},
                                {.position = short_mesh->max, .normal = {0, 0, -1}, .uv = {2.F / 256, 0}}};
        short_mesh->indices = {2, 1};
        box.mesh = short_mesh;
        world.bounds = box.bounds = test::bounds(box);
        view.set_interactive_world(world, frame);
        view.prepare(camera, frame);
        EXPECT_EQ(view.material_mips().chart_builds, 1U);
        EXPECT_EQ(view.material_mips().chart_vertices, 2U);
        EXPECT_EQ(view.material_mips().requested_mip, 0U);
    }
    device.wait_idle();
}

TEST(RendererTexturedSceneGpu, LinearMipDemandUsesEachBindingAndProtectsSharedPins) {
    using namespace tajs;
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         view(device, test::shader_assets(), resources);
    view.resize(width, height);
    auto world = test::world();
    world.lights.clear();
    auto box = test::section(1);
    auto image = [](std::uint8_t value) {
        return std::make_shared<assets::ImageAsset const>(
            assets::ImageAsset{platform::encode_texture_png({256, 256, std::vector<std::uint8_t>(256U * 256U * 4U, value)})});
    };
    auto& material = box.material;
    material.normal_texture.image = image(128);
    material.metallic_roughness_texture.image = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png({1024, 1024, std::vector<std::uint8_t>(1024U * 1024U * 4U, 127)})});
    material.occlusion_texture.image = material.metallic_roughness_texture.image;
    material.occlusion_texture.transform.scale = {.03125F, .03125F};
    box.bounds = test::bounds(box);
    world.bounds = box.bounds;
    world.sections = {box};
    auto& camera = world.camera;
    camera.position = {0, 0, -6};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = (box.bounds.max.x - box.bounds.min.x) * width / 32.F;
    camera.orthographic_height_m = (box.bounds.max.y - box.bounds.min.y) * height / 32.F;
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.material_mip_upload_kib = 32U;
    view.set_interactive_world(world, frame);
    view.prepare(camera, frame);
    auto const initial = view.material_mips();
    EXPECT_EQ(initial.streamed, 2U);
    EXPECT_EQ(initial.requests, 3U);
    EXPECT_EQ(initial.requested_mip, 0U);
    EXPECT_GT(initial.requested_bytes, initial.resident_bytes);
    EXPECT_EQ(initial.pending, 1U);
    EXPECT_GT(initial.cpu_chain_bytes, initial.resident_bytes);
    EXPECT_EQ(initial.product_bytes, initial.cpu_chain_bytes);
    // Both resources start at level zero and hold 64² tails. Only the
    // 1024² product shared by roughness and occlusion needs an upload.
    auto const partial = view.footprints().textures;
    ASSERT_EQ(partial.size(), 2U);
    auto const shared_bytes = material.occlusion_texture.image->bytes().size();
    ASSERT_NE(shared_bytes, material.normal_texture.image->bytes().size());
    for (auto const& texture : partial) {
        SCOPED_TRACE(texture.slot);
        bool const shared = texture.encoded_bytes == shared_bytes;
        EXPECT_EQ(texture.first_mip, 0U);
        ASSERT_TRUE(texture.stream);
        EXPECT_EQ(texture.stream->requested, shared ? 0U : 2U);
        EXPECT_EQ(texture.stream->admitted, shared ? 3U : 2U);
        EXPECT_EQ(texture.stream->resident, shared ? 4U : 2U);
    }
    // Even the first 128-square mip needs two updates. Do not expose
    // partially initialized levels or borrow future upload allowances.
    device.wait_idle();
    view.prepare(camera, frame);
    EXPECT_EQ(view.material_mips().resident_mip, 2U);
    EXPECT_EQ(view.material_mips().uploaded_bytes - initial.uploaded_bytes, 32768U);
    frame.material_mip_upload_kib = 512U;
    for (unsigned i = 0; i < 20 && view.material_mips().resident_mip; ++i) {
        auto const before = view.material_mips().uploaded_bytes;
        device.wait_idle();
        view.prepare(camera, frame);
        EXPECT_LE(view.material_mips().uploaded_bytes - before, 512U * 1024U);
    }
    EXPECT_EQ(view.material_mips().resident_mip, 0U);
    EXPECT_EQ(view.material_mips().gpu_budget_blocked, 0U);
    world.sections.front().material.specular_texture.image = material.occlusion_texture.image;
    view.set_interactive_world(world, frame);
    EXPECT_EQ(view.material_mips().streamed, 1U);
    EXPECT_EQ(view.material_mips().pinned, 1U);
    EXPECT_GT(view.material_mips().pinned_bytes, 256U * 256U * 4U);
    auto const mixed = view.footprints().textures;
    ASSERT_EQ(mixed.size(), 2U);
    for (auto const& texture : mixed) {
        EXPECT_EQ(texture.stream.has_value(), texture.encoded_bytes != shared_bytes) << texture.slot;
        EXPECT_EQ(texture.pin, texture.encoded_bytes == shared_bytes ? MaterialMipPin::Binding : MaterialMipPin::None);
    }
    // The independent metallic input must contribute its own footprint.
    // The 32-pixel receiver minifies the full charts. A 1/8-scale metallic
    // chart covers just 32 of 256 texels and needs mip zero.
    auto& split = world.sections.front().material;
    split.specular_texture = {};
    split.occlusion_texture = {};
    split.metallic_texture.image = image(204);
    view.set_interactive_world(world, frame);
    view.prepare(camera, frame);
    ASSERT_EQ(view.material_mips().streamed, 3U);
    EXPECT_EQ(view.material_mips().requests, 3U);
    EXPECT_GT(view.material_mips().requested_mip, 0U);
    split.metallic_texture.transform.scale = {.125F, .125F};
    view.set_interactive_world(world, frame);
    view.prepare(camera, frame);
    EXPECT_EQ(view.material_mips().requested_mip, 0U);
    split.metallic_texture = {};
    // A block-compressed source must stream through identical promotion
    // and publication rules, including budgets smaller than one mip.
    auto& normal = world.sections.front().material.normal_texture;
    normal.compression = assets::TextureCompression::BC5;
    normal.transform.scale = {.125F, .125F};
    world.sections.front().material.metallic_roughness_texture = {};
    frame.material_mip_upload_kib = 1U;
    view.set_interactive_world(world, frame);
    ASSERT_EQ(view.material_mips().streamed, 1U);
    auto const cold = view.material_mips().uploaded_bytes;
    for (unsigned i = 0; i < 81; ++i) {
        device.wait_idle();
        view.prepare(camera, frame);
        if (i < 80)
            EXPECT_NE(view.material_mips().resident_mip, 0U);
    }
    EXPECT_EQ(view.material_mips().resident_mip, 0U);
    EXPECT_EQ(view.material_mips().uploaded_bytes - cold, 256U * 256U + 128U * 128U);
    device.wait_idle();

    // A pin belongs to one interpreted product, even through different
    // samplers. A later alias cannot obscure a coverage dependency.
    auto const pinned = [&](Renderer& reader, MaterialMipPin reason) {
        reader.set_interactive_world(world, frame);
        auto const stats = reader.material_mips();
        ASSERT_EQ(stats.pinned, 1U);
        ASSERT_EQ(stats.streamed, 0U);
        EXPECT_EQ(stats.pin_counts.at(static_cast<unsigned>(reason)), 1U);
        unsigned total = 0;
        for (auto n : stats.pin_counts) {
            total += n;
        }
        EXPECT_EQ(total, 1U);
        auto const textures = reader.footprints().textures;
        ASSERT_EQ(textures.size(), 1U);
        EXPECT_FALSE(textures.front().stream);
        EXPECT_EQ(textures.front().pin, reason);
    };
    auto mask = test::section(1);
    mask.material.base_color_texture.image = image(168);
    mask.material.alpha_cutoff = .5F;
    mask.bounds = test::bounds(mask);
    auto alias = test::section(2);
    alias.material.base_color_texture.image = mask.material.base_color_texture.image;
    alias.material.base_color_texture.sampling.mipmaps = assets::TextureMipFilter::None;
    alias.bounds = test::bounds(alias);
    world.sections = {mask, alias};
    ASSERT_NO_FATAL_FAILURE(pinned(view, MaterialMipPin::Coverage));
    std::ranges::reverse(world.sections);
    ASSERT_NO_FATAL_FAILURE(pinned(view, MaterialMipPin::Coverage));
    world.sections.pop_back();
    ASSERT_NO_FATAL_FAILURE(pinned(view, MaterialMipPin::BaseSampler));
    auto& color = world.sections.front().material.base_color_texture;
    color.generate_mips = false;
    ASSERT_NO_FATAL_FAILURE(pinned(view, MaterialMipPin::NoMipmaps));
    color = mask.material.base_color_texture;
    color.color_space = assets::TextureColorSpace::Linear;
    ASSERT_NO_FATAL_FAILURE(pinned(view, MaterialMipPin::LinearColor));
    color = mask.material.base_color_texture;
    color.max_dimension = 64;
    ASSERT_NO_FATAL_FAILURE(pinned(view, MaterialMipPin::CompleteTail));
    Renderer peer(device, test::shader_assets(), resources);
    peer.resize(width, height);
    ASSERT_NO_FATAL_FAILURE(pinned(peer, MaterialMipPin::CompleteTail));
    EXPECT_EQ(peer.material_mips().uploaded_bytes, 0U);
    color.max_dimension = 0;
    view.set_interactive_world(world, frame);
    EXPECT_EQ(view.material_mips().streamed, 1U);
    EXPECT_EQ(view.material_mips().pinned, 0U);
    EXPECT_EQ(view.footprints().textures.at(0).pin, MaterialMipPin::None);
    frame.material_mip_upload_kib = 0;
    ASSERT_NO_FATAL_FAILURE(pinned(view, MaterialMipPin::ViewPolicy));
}

TEST(RendererTexturedSceneGpu, PartialChartRetainsVisibleNormalStripes) {
    using namespace tajs;
    using namespace renderer;
    graphics::Device device(test::validation());
    if (device.capabilities().tiled_resources < D3D12_TILED_RESOURCES_TIER_2)
        GTEST_SKIP() << "Requires tiled texture promotion";
    constexpr unsigned size = 129;
    auto               world = test::world();
    auto&              box = world.sections.emplace_back(test::section(1));
    auto               mesh = std::make_shared<assets::MeshAsset>(*box.mesh);
    mesh->texcoord_mask = 3;
    // UV0 covers the image. UV1 covers 16 texels across a 32-pixel face.
    for (auto& vertex : mesh->vertices)
        vertex.uv1 = {vertex.uv.x / 32, vertex.uv.y / 32};
    box.mesh = mesh;
    world.bounds = box.bounds = test::bounds(box);
    auto& camera = world.camera;
    camera.position = {0, 0, -6};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = camera.orthographic_height_m = size / 32.F;
    auto& binding = box.material.normal_texture;
    binding.texcoord = 1;
    binding.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    binding.transform.offset = {.5F / 512, .5F / 512};
    std::vector<std::uint8_t> bytes;
    for (unsigned i = 0; i < 512 * 512; ++i)
        bytes.insert(bytes.end(), {static_cast<std::uint8_t>(i % 2 ? 64 : 192), 128, 238, 255});
    binding.image =
        std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png({512, 512, std::move(bytes)})});
    auto frame = geometry_fixture_options(Output::Normals);
    frame.output = Output::Lighting;
    frame.capture_guides = true;
    frame.direct_specular = true;
    frame.material_mip_upload_kib = 1024;
    auto capture = [&](bool streamed) {
        Renderer view(device, test::shader_assets());
        view.resize(size, size);
        if (streamed) {
            view.set_interactive_world(world, frame);
            for (unsigned i = 0; i < 8; ++i) {
                view.prepare(camera, frame);
                device.wait_idle();
            }
        } else {
            test::publish(view, world, false);
        }
        view.draw(camera, frame);
        if (streamed) {
            auto const& stats = view.material_mips();
            EXPECT_EQ(stats.streamed, 1U);
            EXPECT_EQ(stats.merged_mip, stats.requested_mip);
            if (binding.texcoord == 1) {
                EXPECT_EQ(stats.requested_mip, 0U);
                EXPECT_EQ(stats.resident_mip, 0U);
            } else {
                EXPECT_GT(stats.requested_mip, 0U);
            }
        }
        return view.capture_linear(Output::Normals);
    };
    auto const full = capture(false);
    auto const settled = capture(true);
    // Two pixels span one texel. Averaging at mip one gives nearly zero X.
    unsigned const center = 4 * (size * size / 2);
    EXPECT_NEAR(std::abs(full.pixels.at(center)), 129. / std::hypot(129., 1., 221.), .002);
    EXPECT_LT(full.pixels.at(center) * full.pixels.at(center + 8), -.2F);
    for (unsigned x = 0; x < 12; ++x)
        EXPECT_NEAR(settled.pixels.at(center + x * 4), full.pixels.at(center + x * 4), .002);
    // A second visible cube fills UV1. The first still needs mip zero:
    // 16 texels over 32 pixels, regardless of the other island's UV bounds.
    auto islands = std::make_shared<assets::MeshAsset>(*mesh);
    for (auto vertex : mesh->vertices) {
        vertex.position.x += 1.25F;
        vertex.uv1 = vertex.uv;
        islands->vertices.push_back(vertex);
    }
    for (auto index : mesh->indices)
        islands->indices.push_back(index + static_cast<unsigned>(mesh->vertices.size()));
    islands->max.x += 1.25F;
    box.mesh = islands;
    world.bounds = box.bounds = test::bounds(box);
    auto const mixed = capture(true);
    for (unsigned x = 0; x < 12; ++x)
        EXPECT_NEAR(mixed.pixels.at(center + x * 4), full.pixels.at(center + x * 4), .002);
    EXPECT_NEAR(std::abs(mixed.pixels.at(center + 40 * 4)), 1. / std::hypot(1., 1., 221.), .002);
    box.mesh = mesh;
    world.bounds = box.bounds = test::bounds(box);
    // The full chart on the same mesh really is minified. Its alternating
    // codes average to 128 and must not force a base-level upload.
    binding.texcoord = 0;
    auto const minified = capture(true);
    EXPECT_NEAR(std::abs(minified.pixels.at(center)), 1. / std::hypot(1., 1., 221.), .002);

    // At 90 degrees the narrow U axis advances half a texel per pixel
    // along the long image dimension. V advances only 0.032 texels.
    auto narrow = std::make_shared<assets::MeshAsset>(*mesh);
    for (auto& vertex : narrow->vertices)
        vertex.uv1 = {vertex.uv.x * (20.F / 8192), vertex.uv.y};
    box.mesh = narrow;
    camera.orthographic_width_m = camera.orthographic_height_m = size / 20.F;
    binding.texcoord = 1;
    binding.transform.scale = {1.F, .01F};
    binding.transform.rotation = std::numbers::pi_v<float> / 2;
    binding.transform.offset = {.5F, .5F / 4096};
    bytes.clear();
    for (unsigned y = 0; y < 4096; ++y)
        for (unsigned x = 0; x < 64; ++x)
            bytes.insert(bytes.end(), {static_cast<std::uint8_t>(y % 2 ? 64 : 192), 128, 238, 255});
    binding.image =
        std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png({64, 4096, std::move(bytes)})});
    auto const rotated = capture(false);
    auto const promoted = capture(true);
    EXPECT_NEAR(std::abs(rotated.pixels.at(center + 1)), 127. / std::hypot(127., 1., 221.), .002);
    EXPECT_LT(rotated.pixels.at(center + 1) * rotated.pixels.at(center + 9), -.2F);
    for (unsigned x = 0; x < 8; ++x)
        EXPECT_NEAR(promoted.pixels.at(center + x * 4 + 1), rotated.pixels.at(center + x * 4 + 1), .002);
}

TEST(RendererTexturedSceneGpu, SparseNormalFootprint) {
    using namespace tajs;
    using namespace renderer;
    graphics::Device device(test::validation());
    if (device.capabilities().tiled_resources < D3D12_TILED_RESOURCES_TIER_2)
        GTEST_SKIP() << "Requires tiled texture promotion";
    Renderer           view(device, test::shader_assets());
    constexpr unsigned size = 257;
    view.resize(size, size);
    auto world = test::world();
    world.lights.front().properties.direction = {0, 0, -1};
    world.lights.front().properties.intensity = 1;
    world.lights.front().properties.color = {1, 1, 1};
    world.lights.front().properties.shadows = false;
    auto& box = world.sections.emplace_back(test::section(1));
    box.bounds = test::bounds(box);
    world.bounds = box.bounds;
    // The four-texel period averages to red 136 at mip two.
    // At mip one the center hits the first pair and retains red 80.
    std::vector<std::uint8_t> bytes;
    bytes.reserve(512 * 512 * 4);
    for (unsigned i = 0; i < 512 * 512; ++i)
        bytes.insert(bytes.end(), {static_cast<std::uint8_t>(i & 2 ? 192 : 80), 128, 242, 255});
    auto& binding = box.material.normal_texture;
    binding.image =
        std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png({512, 512, std::move(bytes)})});
    binding.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    binding.transform.offset = {1.F / 512, 1.F / 512};
    auto& camera = world.camera;
    camera.position = {0, 0, -6};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    auto frame = geometry_fixture_options(Output::Normals);
    // Only interactive lighting admits sparse mips. Read its guides
    // without switching to a diagnostic that pins the full texture.
    frame.output = Output::Lighting;
    frame.capture_guides = true;
    frame.direct_specular = true;
    frame.material_mip_upload_kib = 256;
    bool initial = true;
    for (float width_px : {100.F, 200.F, 100.F}) {
        SCOPED_TRACE(width_px);
        camera.orthographic_width_m = camera.orthographic_height_m = size / width_px;
        if (initial)
            view.set_interactive_world(world, frame);
        initial = false;
        for (unsigned step = 0; step < 4; ++step) {
            view.prepare(camera, frame);
            device.wait_idle();
        }
        view.draw(camera, frame);
        ASSERT_TRUE(view.frame_plan().available());
        auto const& stats = view.material_mips();
        std::cout << "Footprint stream=" << stats.streamed << " pinned=" << stats.pinned << " requests=" << stats.requests
                  << " resident=" << stats.resident_mip << " requested=" << stats.requested_mip << " mapped=" << stats.mapped_tiles
                  << " pending=" << stats.pending << '\n';
        ASSERT_EQ(stats.streamed, 1U);
        ASSERT_GT(stats.mapped_tiles, 0U);
        ASSERT_LE(view.material_mips().resident_mip, width_px == 100 ? 2U : 1U);
        auto const       image = view.capture_linear(Output::Normals);
        double const     x = width_px == 100 ? 17. : -95.;
        double const     length = std::hypot(x, 1., 229.);
        std::array const expected{x / length, -1. / length, -229. / length};
        for (unsigned c = 0; c < 3; ++c)
            ASSERT_NEAR(image.pixels.at((size * size / 2) * 4 + c), expected[c], .001);
        std::cout << "Footprint width=" << width_px << " mip=" << view.material_mips().resident_mip
                  << " tiles=" << view.material_mips().mapped_tiles << '\n';
    }
    device.wait_idle();
}

TEST(RendererTexturedSceneGpu, StaleSparsePrefixRetiresExpandedMapping) {
    using namespace tajs;
    using namespace renderer;
    graphics::Device device(test::validation());
    if (device.capabilities().tiled_resources < D3D12_TILED_RESOURCES_TIER_2)
        GTEST_SKIP() << "Sparse suffix promotion requires tier 2";
    auto     resources = std::make_shared<RenderResources>(device);
    Renderer view(device, test::shader_assets(), resources);
    view.resize(width, height);
    auto world = test::world();
    world.lights.clear();
    auto box = test::section(1);
    box.material.base_color_texture.image = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png({512, 512, std::vector<std::uint8_t>(512U * 512U * 4U, 255)})});
    box.bounds = test::bounds(box);
    world.bounds = box.bounds;
    world.sections = {box};
    auto camera = world.camera;
    camera.position = {0, 0, -6};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    auto project = [&](float pixels) {
        camera.orthographic_width_m = (box.bounds.max.x - box.bounds.min.x) * width / pixels;
        camera.orthographic_height_m = (box.bounds.max.y - box.bounds.min.y) * height / pixels;
    };
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.material_mip_upload_kib = 256U;
    project(100.F);
    world.camera = camera;
    view.set_interactive_world(world, frame);
    auto const coarse = view.material_mips().resident_bytes;
    view.prepare(camera, frame);
    device.wait_idle();
    view.prepare(camera, frame);
    ASSERT_EQ(view.material_mips().resident_mip, 2U);
    ASSERT_GT(view.material_mips().mapped_tiles, 0U);
    project(200.F);
    view.prepare(camera, frame);
    ASSERT_EQ(view.material_mips().pending, 1U);
    ASSERT_GT(view.material_mips().reused_bytes, 0U);
    device.wait_idle();
    // Return to the *previous resident* mip, not the coarse floor. Without
    // retirement, this leaves a hidden prefix attached to the old SRV.
    project(100.F);
    device.set_optional_resources_enabled(false);
    view.prepare(camera, frame);
    EXPECT_EQ(view.material_mips().stale, 1U);
    EXPECT_EQ(view.material_mips().mapped_tiles, 0U);
    EXPECT_EQ(view.material_mips().resident_bytes, coarse);
    device.set_optional_resources_enabled(true);
    view.prepare(camera, frame);
    device.wait_idle();
    view.prepare(camera, frame);
    EXPECT_EQ(view.material_mips().resident_mip, 2U);
    EXPECT_GT(view.material_mips().mapped_tiles, 0U);

    // Pause with mip 2 still bound after extending that same sparse resource.
    // The measured limit fits the new suffix once, without a duplicate.
    auto const streaming = [&] { return device.gpu_memory_snapshot().streaming; };
    auto const initial = streaming().allocated_bytes;
    auto const reused = view.material_mips().reused_bytes;
    project(200.F);
    view.prepare(camera, frame);
    ASSERT_EQ(view.material_mips().requested_mip, 1U);
    ASSERT_EQ(view.material_mips().pending, 1U);
    ASSERT_GT(view.material_mips().reused_bytes, reused);
    auto const expanded = streaming().allocated_bytes;
    ASSERT_GT(expanded, initial);
    device.set_streaming_allocation_limit(expanded);
    view.withdraw_residency_demand();
    device.wait_idle();
    auto const paused = view.footprints().textures;
    ASSERT_EQ(paused.size(), 1U);
    ASSERT_TRUE(paused.front().stream);
    EXPECT_EQ(paused.front().stream->resident, 2U);
    EXPECT_EQ(paused.front().levels, 8U);

    // Allow a rebind, two bounded uploads from coarse and final publication.
    for (unsigned update = 0; update < 4; ++update) {
        view.prepare(camera, frame);
        device.wait_idle();
        EXPECT_LE(streaming().allocated_bytes, expanded);
    }
    EXPECT_EQ(view.material_mips().resident_mip, 1U);
    EXPECT_EQ(view.material_mips().pending, 0U);
    EXPECT_EQ(view.material_mips().gpu_admission_blocked, 0U);
}

static tajs::assets::Texture2DAsset roughness_ramp(std::uint8_t base) {
    using namespace tajs;
    constexpr unsigned        extent = 512;
    std::vector<std::uint8_t> bytes;
    bytes.reserve(extent * extent * 4);
    for (unsigned y = 0; y < extent; ++y) {
        for (unsigned x = 0; x < extent; ++x) {
            bytes.insert(bytes.end(), {255, static_cast<std::uint8_t>(base + 8 * (x % 8)), 0, 255});
        }
    }
    auto image =
        std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png({extent, extent, std::move(bytes)})});
    return {.image = std::move(image), .color_space = assets::TextureColorSpace::Linear};
}

static void check_roughness_replacement(bool constrain_backing) {
    using namespace tajs;
    using namespace renderer;
    using namespace assets;
    constexpr unsigned size = 257, center = size * size / 2;
    constexpr unsigned extent = 512;

    AssetDatabase assets;
    auto const    original = roughness_ramp(16), superseded = roughness_ramp(80), edited = roughness_ramp(160);
    auto const    texture_id = assets.create("Roughness", original);
    MaterialAsset paint{};
    paint.surface.roughness = 1.F;
    auto const material_id = assets.create("Paint", paint);
    assets.set_material_texture(
        material_id, "metallic_roughness_texture",
        AssetTextureBinding{.texture = texture_id,
                            .transform = {.offset = {1.F / extent, 1.F / extent}},
                            .sampling = {TextureFilter::Nearest, TextureFilter::Nearest, TextureMipFilter::Nearest}});

    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         view(device, test::shader_assets(), resources);
    Renderer         old_reader(device, test::shader_assets(), resources);
    auto             closing = std::make_unique<Renderer>(device, test::shader_assets(), resources, RendererLifetime::SubmissionOwned);
    view.resize(size, size);
    old_reader.resize(size, size);
    closing->resize(size, size);
    auto world = test::world();
    world.lights.front().properties.shadows = false;
    world.lights.front().properties.direction = {0, 0, -1};
    auto& box = world.sections.emplace_back(test::section(1));
    box.bounds = test::bounds(box);
    world.bounds = box.bounds;
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = size / 60.F;
    auto close = world.camera;
    close.orthographic_width_m = close.orthographic_height_m = size / 200.F;
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.capture_guides = true;
    frame.material_mip_upload_kib = 512U;
    box.material = assets.resolve_material(material_id);
    view.set_interactive_world(world, frame);
    EXPECT_EQ(old_reader.set_interactive_world(world, frame).texture_uploads, 0U);
    EXPECT_EQ(closing->set_interactive_world(world, frame).texture_uploads, 0U);

    auto read = [&](Renderer& renderer, scene::Camera const& camera, unsigned mip, unsigned green) {
        renderer.draw(camera, frame);
        ASSERT_TRUE(renderer.frame_plan().available());
        ASSERT_TRUE(test::visibility_buffer.matches(renderer.frame_plan()));
        auto const& stats = renderer.material_mips();
        ASSERT_EQ(stats.streamed, 1U);
        ASSERT_EQ(stats.resident_mip, mip);
        ASSERT_EQ(stats.pending, 0U);
        auto const image = renderer.capture_linear(Output::Normals);
        EXPECT_NEAR(image.pixels.at(4 * center + 3), green / 255., .001);
    };
    auto replace = [&](Texture2DAsset const& texture) {
        assets.replace(texture_id, texture);
        box.material = assets.resolve_material(material_id);
        auto const stats = view.set_interactive_world(world, frame);
        EXPECT_EQ(stats.mesh_uploads, 0U);
        EXPECT_FALSE(stats.ray_blas_uploaded);
        return stats.texture_uploads;
    };

    read(view, world.camera, 3, 16 + 28);
    read(*closing, world.camera, 3, 16 + 28);
    read(old_reader, world.camera, 3, 16 + 28);
    auto const original_hits = view.capture_source_hits();
    ASSERT_EQ(original_hits.at(center).entity, 1U);
    EXPECT_EQ(replace(superseded), 1U);
    read(view, world.camera, 3, 80 + 28);
    EXPECT_EQ(closing->set_interactive_world(world, frame).texture_uploads, 0U);
    read(*closing, world.camera, 3, 80 + 28);
    device.wait_idle();

    auto const attached = [&](Texture2DAsset const& texture) {
        return resources->find_stream({texture.image.get(), TextureColorSpace::Linear, TextureCompression::None, true}) != nullptr;
    };
    auto const allocated = [&] { return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::Materials).allocated_bytes; };
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> fillers;
    if (constrain_backing) {
        // Make room for one pooled suffix even if the existing blocks are full.
        // Zero optional growth forces B and C to compete for actual aligned ranges.
        auto seed =
            graphics::create_texture_2d(device.native(), 256, 256, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE,
                                        D3D12_RESOURCE_STATE_COMMON, nullptr, L"Seed mip range", graphics::MemorySubsystem::General, 9);
        ASSERT_TRUE(seed);
        device.set_optional_growth_limit(0);
    }
    std::uint64_t held = 0;
    test::run_with_gpu_held(device, [&] {
        view.prepare(close, frame);
        ASSERT_EQ(view.material_mips().pending, 1U);
        ASSERT_GT(view.material_mips().pending_bytes, 0U);
        auto const promotion = device.last_submission();
        if (constrain_backing) {
            // A live reader of B must actually fund the arriving suffix.
            // A coarse descriptor alone only protects its own allocation.
            closing->prepare(close, frame);
            ASSERT_EQ(closing->material_mips().admitted_mip, 1U);
            ASSERT_EQ(closing->material_mips().pending, 1U);
            EXPECT_EQ(device.last_submission(), promotion);
        }
        EXPECT_EQ(replace(edited), 1U);
        EXPECT_TRUE(attached(superseded));
        if (!constrain_backing) {
            closing.reset();
            EXPECT_FALSE(attached(superseded));
        }
        EXPECT_TRUE(attached(original));
        EXPECT_TRUE(attached(edited));
        EXPECT_FALSE(device.submission_complete(promotion));
        if (constrain_backing) {
            // Exhaust only compatible free ranges. Keep all fillers live through
            // retry so B's retirement, not a budget increase, makes C possible.
            D3D12_RESOURCE_DESC const suffix{D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                             0,
                                             256,
                                             256,
                                             1,
                                             9,
                                             DXGI_FORMAT_R8G8B8A8_UNORM,
                                             {1, 0},
                                             D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                             D3D12_RESOURCE_FLAG_NONE};
            auto const                backing = device.gpu_memory_snapshot().backing_bytes;
            while (auto range = graphics::create_optional_resource(device, suffix, D3D12_RESOURCE_STATE_COMMON, L"Occupied mip range",
                                                                   graphics::MemorySubsystem::General)) {
                fillers.push_back(std::move(range));
                ASSERT_LE(fillers.size(), 512U);
            }
            auto const before = device.gpu_memory_snapshot();
            ASSERT_EQ(before.backing_bytes, backing);
            auto const submitted = device.last_submission();
            auto const uploaded = view.material_mips().uploaded_bytes;
            view.prepare(close, frame);
            auto const& denied = view.material_mips();
            EXPECT_EQ(denied.requested_mip, 1U);
            EXPECT_EQ(denied.resident_mip, 3U);
            EXPECT_EQ(denied.pending, 0U);
            EXPECT_EQ(denied.pending_bytes, 0U);
            EXPECT_EQ(denied.deferred, 1U);
            EXPECT_EQ(denied.gpu_budget_blocked, 0U);
            EXPECT_EQ(denied.gpu_admission_blocked, 1U);
            EXPECT_EQ(denied.uploaded_bytes, uploaded);
            EXPECT_EQ(device.last_submission(), submitted);
            auto const after = device.gpu_memory_snapshot();
            EXPECT_GT(after.admission.denials, before.admission.denials);
            EXPECT_EQ(after.backing_bytes, backing);
            EXPECT_EQ(after.subsystem(graphics::MemorySubsystem::Materials).allocated_bytes,
                      before.subsystem(graphics::MemorySubsystem::Materials).allocated_bytes);
        }
        held = allocated();
    });
    // The control closes B before completion. Under pressure keep its last
    // reader through completion to separate fence lifetime from reader lifetime.
    device.wait_idle();
    if (constrain_backing) {
        read(*closing, close, 1, 80 + 4);
        read(view, close, 3, 160 + 28);
        EXPECT_EQ(view.material_mips().gpu_admission_blocked, 1U);
        EXPECT_EQ(view.capture_source_hits().at(center).entity, 1U);
        held = allocated();
        closing.reset();
        EXPECT_FALSE(attached(superseded));
    }
    // At least the 256 and 128 square RGBA8 prefix must retire.
    EXPECT_GE(held, allocated() + 4U * (256U * 256U + 128U * 128U));
    read(view, world.camera, 3, 160 + 28);
    EXPECT_TRUE(view.capture_source_hits() == original_hits);
    read(old_reader, world.camera, 3, 16 + 28);
    EXPECT_TRUE(old_reader.capture_source_hits() == original_hits);

    auto const prior = device.gpu_memory_snapshot().admission.reuses;
    view.prepare(close, frame);
    ASSERT_EQ(view.material_mips().pending, 1U);
    EXPECT_EQ(view.material_mips().gpu_admission_blocked, 0U);
    if (constrain_backing) {
        EXPECT_EQ(device.optional_growth_limit(), 0U);
        EXPECT_GT(device.gpu_memory_snapshot().admission.reuses, prior);
    }
    device.wait_idle();
    read(view, close, 1, 160 + 4);
    EXPECT_EQ(view.capture_source_hits().at(center).entity, 1U);

    // Rebind the original immutable bytes under the same ID, then replay
    // the edit. The original view proves the old SRV remains usable.
    EXPECT_EQ(replace(original), 0U);
    read(view, world.camera, 3, 16 + 28);
    static_cast<void>(replace(edited));
    read(view, world.camera, 3, 160 + 28);
    read(old_reader, world.camera, 3, 16 + 28);
}

TEST(RendererTexturedSceneGpu, ReplacedRoughnessRejectsPendingMipPublication) { check_roughness_replacement(false); }

TEST(RendererTexturedSceneGpu, ReplacedRoughnessRetriesAfterBackingRetires) { check_roughness_replacement(true); }

TEST(RendererTexturedSceneGpu, SharedPromotionSurvivesClosingUploaderAndRepeatedReplacement) {
    using namespace tajs;
    using namespace renderer;
    graphics::Device device(test::validation());
    if (auto const budget = device.video_memory_budget();
        budget && budget->budget_bytes && budget->budget_bytes - std::min(budget->budget_bytes, budget->usage_bytes) < (128ULL << 20)) {
        GTEST_SKIP() << "Requires device headroom to isolate the streaming allocation limit";
    }
    auto               resources = std::make_shared<RenderResources>(device);
    Renderer           left(device, test::shader_assets(), resources);
    Renderer           right(device, test::shader_assets(), resources);
    auto               preview = std::make_unique<Renderer>(device, test::shader_assets(), resources, RendererLifetime::SubmissionOwned);
    constexpr unsigned size = 129, center = size * size / 2;
    auto               world = test::world();
    world.lights.front().properties.shadows = false;
    auto& box = world.sections.emplace_back(test::section(1));
    world.bounds = box.bounds = test::bounds(box);
    box.material.roughness = 1.F;
    auto& binding = box.material.metallic_roughness_texture;
    binding.transform.offset = {1.5F / 512, 1.5F / 512};
    binding.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    constexpr std::array bases{16U, 80U, 160U};
    auto const           revisions = std::array{roughness_ramp(16), roughness_ramp(80), roughness_ramp(160)};
    binding.image = revisions.front().image;
    auto& far_view = world.camera;
    far_view.position = {0, 0, -6};
    far_view.projection_kind = scene::CameraProjection::Orthographic;
    far_view.orthographic_width_m = far_view.orthographic_height_m = size / 60.F;
    auto near_view = far_view;
    near_view.orthographic_width_m = near_view.orthographic_height_m = size / 800.F;
    FrameOptions funded{.technique = Technique::Off,
                        .ambient_occlusion = false,
                        .material_mip_upload_kib = 2048U,
                        .material_gpu_budget_mib = 4U,
                        .capture_guides = true};
    auto         tight = funded;
    tight.material_gpu_budget_mib = 1U;
    auto read = [&](Renderer& view, FrameOptions const& frame, std::size_t revision, bool full) {
        view.draw(near_view, frame);
        ASSERT_TRUE(test::visibility_buffer.matches(view.frame_plan()));
        ASSERT_EQ(view.capture_source_hits().at(center).entity, 1U);
        auto const& stats = view.material_mips();
        EXPECT_EQ(stats.streamed, 1U);
        EXPECT_EQ(stats.requested_mip, 0U);
        EXPECT_EQ(stats.resident_mip, full ? 0U : 3U);
        EXPECT_EQ(stats.pending, 0U);
        // The same pixel samples texel 257 at full resolution (+8) and the
        // mean of eight columns (+28) at mip 3. Allow half-float rounding.
        auto const green = bases[revision] + (full ? 8U : 28U);
        EXPECT_NEAR(view.capture_linear(Output::Normals).pixels.at(4 * center + 3), green / 255., .001);
    };
    auto const streaming = [&] { return device.gpu_memory_snapshot().streaming; };
    for (auto* view : {&left, &right, preview.get()}) {
        view->resize(size, size);
        view->set_interactive_world(world, funded);
        view->prepare(far_view, funded);
        ASSERT_EQ(view->material_mips().resident_mip, 3U);
    }
    device.wait_idle();
    auto const    cold = streaming();
    std::uint64_t full_charge = 0;
    test::run_with_gpu_held(device, [&] {
        preview->prepare(near_view, funded);
        ASSERT_EQ(preview->material_mips().pending, 1U);
        auto const upload = device.last_submission();
        full_charge = streaming().allocated_bytes;
        ASSERT_GT(full_charge, cold.allocated_bytes);
        left.prepare(near_view, funded);
        right.prepare(near_view, tight);
        EXPECT_EQ(left.material_mips().pending, 1U);
        EXPECT_EQ(right.material_mips().resident_mip, 3U);
        EXPECT_GT(right.material_mips().gpu_over_budget_bytes, 0U);
        preview.reset();
        EXPECT_EQ(streaming().allocated_bytes, full_charge);
        EXPECT_EQ(device.last_submission(), upload);
        EXPECT_FALSE(device.submission_complete(upload));
    });
    device.wait_idle();
    // The tight view polls first. Left can fund the transferred level, so
    // losing the original uploader must not discard the shared promotion.
    read(right, tight, 0, true);
    read(left, funded, 0, true);
    ASSERT_EQ(streaming().allocated_bytes, full_charge);

    device.set_streaming_allocation_limit(full_charge);
    for (unsigned turn = 0; turn < 6; ++turn) {
        SCOPED_TRACE(turn);
        auto&      next = turn % 2 ? right : left;
        auto&      previous = turn % 2 ? left : right;
        auto const revision = (turn + 1U) % bases.size();
        binding.image = revisions[revision].image;
        auto const old_world = previous.world_revision();
        next.set_interactive_world(world, funded);
        read(next, funded, revision, false);
        EXPECT_EQ(next.material_mips().gpu_admission_blocked, 1U);
        EXPECT_EQ(previous.world_revision(), old_world);
        read(previous, funded, turn % bases.size(), true);
        ASSERT_EQ(streaming().allocated_bytes, full_charge);
        ASSERT_EQ(previous.set_interactive_world(world, tight).texture_uploads, 0U);
        device.wait_idle();
        ASSERT_EQ(streaming().allocated_bytes, cold.allocated_bytes);
        next.prepare(near_view, funded);
        ASSERT_EQ(next.material_mips().pending, 1U);
        device.wait_idle();
        if (turn % 2) {
            read(next, funded, revision, true);
            read(previous, tight, revision, true);
        } else {
            read(previous, tight, revision, true);
            read(next, funded, revision, true);
        }
        EXPECT_EQ(streaming().allocated_bytes, full_charge);
        EXPECT_EQ(streaming().peak_allocated_bytes, full_charge);
    }
    left.prepare(far_view, tight);
    right.prepare(far_view, funded);
    left.prepare(far_view, tight);
    device.wait_idle();
    EXPECT_EQ(streaming().allocated_bytes, cold.allocated_bytes);
    EXPECT_EQ(streaming().pending_retirement_bytes, 0U);

    // Left keeps revision A at mip 3. Only right ever binds the next
    // promotion of A, then needs that capacity for revision B.
    left.withdraw_residency_demand();
    right.prepare(near_view, funded);
    ASSERT_EQ(right.material_mips().pending, 1U);
    device.wait_idle();
    read(right, funded, 0, true);
    ASSERT_EQ(streaming().allocated_bytes, full_charge);
    auto const paused = left.footprints().textures;
    ASSERT_EQ(paused.size(), 1U);
    ASSERT_TRUE(paused.front().stream);
    ASSERT_EQ(paused.front().stream->resident, 3U);
    binding.image = revisions[1].image;
    right.set_interactive_world(world, funded);
    device.wait_idle();
    EXPECT_EQ(streaming().allocated_bytes, cold.allocated_bytes);
    right.prepare(near_view, funded);
    ASSERT_EQ(right.material_mips().pending, 1U);
    device.wait_idle();
    read(right, funded, 1, true);
    read(left, tight, 0, false);

    // Right pauses with B fully bound. Left now needs that exact suffix.
    // A second allocation cannot fit, and no new upload should be needed.
    right.withdraw_residency_demand();
    auto const retained = right.footprints().textures;
    ASSERT_EQ(retained.size(), 1U);
    ASSERT_TRUE(retained.front().stream);
    ASSERT_EQ(retained.front().stream->resident, 0U);
    ASSERT_EQ(streaming().allocated_bytes, full_charge);
    auto const uploaded = left.material_mips().uploaded_bytes;
    ASSERT_EQ(left.set_interactive_world(world, funded).texture_uploads, 0U);
    // The active camera can leave and return repeatedly. The paused
    // descriptor is still the sole owner of mip 0 between those visits.
    for (unsigned visit = 0; visit < 3; ++visit) {
        SCOPED_TRACE(visit);
        read(left, funded, 1, true);
        EXPECT_EQ(left.material_mips().gpu_admission_blocked, 0U);
        EXPECT_EQ(left.material_mips().uploaded_bytes, uploaded);
        EXPECT_EQ(streaming().allocated_bytes, full_charge);
        left.prepare(far_view, funded);
        device.wait_idle();
        ASSERT_EQ(left.material_mips().resident_mip, 3U);
        auto const paused_right = right.footprints().textures;
        ASSERT_EQ(paused_right.size(), 1U);
        ASSERT_TRUE(paused_right.front().stream);
        EXPECT_EQ(paused_right.front().stream->resident, 0U);
        EXPECT_EQ(streaming().allocated_bytes, full_charge);
    }
    right.prepare(far_view, funded);
    device.wait_idle();
    EXPECT_EQ(streaming().allocated_bytes, cold.allocated_bytes);

    // This time left requests B while the upload is pending, but its
    // budget only covers the tail. Only right ever binds the promotion.
    test::run_with_gpu_held(device, [&] {
        right.prepare(near_view, funded);
        ASSERT_EQ(right.material_mips().pending, 1U);
        auto const upload = device.last_submission();
        left.prepare(near_view, tight);
        EXPECT_EQ(left.material_mips().pending, 1U);
        EXPECT_GT(left.material_mips().gpu_over_budget_bytes, 0U);
        EXPECT_FALSE(device.submission_complete(upload));
    });
    device.wait_idle();
    read(right, funded, 1, true);
    ASSERT_EQ(streaming().allocated_bytes, full_charge);
    auto const unfunded = left.footprints().textures;
    ASSERT_EQ(unfunded.size(), 1U);
    ASSERT_TRUE(unfunded.front().stream);
    EXPECT_EQ(unfunded.front().stream->requested, 0U);
    EXPECT_EQ(unfunded.front().stream->admitted, 3U);
    EXPECT_EQ(unfunded.front().stream->resident, 3U);

    // An unfunded request cannot keep the unbound suffix alive. C needs
    // the same capacity before left has another chance to prepare.
    binding.image = revisions[2].image;
    right.set_interactive_world(world, funded);
    device.wait_idle();
    EXPECT_EQ(streaming().allocated_bytes, cold.allocated_bytes);
    right.prepare(near_view, funded);
    EXPECT_EQ(right.material_mips().gpu_admission_blocked, 0U);
    ASSERT_EQ(right.material_mips().pending, 1U);
    device.wait_idle();
    read(right, funded, 2, true);
    read(left, tight, 1, false);
}

enum class RequiredMaterialAllocation { Destination, CopyStaging, DirectStaging };

static void check_required_material_allocation(RequiredMaterialAllocation failure) {
    using namespace tajs;
    using namespace assets;
    using namespace renderer;
    constexpr unsigned size = 97, center = size * size / 2, extent = 512;
    auto const         texture = [](std::uint8_t roughness) {
        std::vector<std::uint8_t> pixels(extent * extent * 4U, 255);
        for (std::size_t channel = 1; channel < pixels.size(); channel += 4) {
            pixels[channel] = roughness;
        }
        auto image = std::make_shared<ImageAsset const>(ImageAsset{platform::encode_texture_png({extent, extent, std::move(pixels)})});
        return Texture2DAsset{.image = std::move(image), .color_space = TextureColorSpace::Linear};
    };

    AssetDatabase assets;
    auto const    original = texture(32), superseded = texture(96), newest = texture(160);
    auto const    texture_id = assets.create("Roughness", original);
    auto const    emission_id = assets.create("Emission", texture(224));
    MaterialAsset paint{};
    paint.surface.roughness = 1.F;
    auto const material_id = assets.create("Paint", paint);
    assets.set_material_texture(material_id, "metallic_roughness_texture", AssetTextureBinding{.texture = texture_id});

    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         view(device, test::shader_assets(), resources);
    Renderer         pinned(device, test::shader_assets(), resources);
    auto             closing = std::make_unique<Renderer>(device, test::shader_assets(), resources, RendererLifetime::SubmissionOwned);
    view.resize(size, size);
    pinned.resize(size, size);
    closing->resize(size, size);
    auto world = test::world();
    world.lights.front().properties.shadows = false;
    world.lights.front().properties.direction = {0, 0, -1};
    auto& box = world.sections.emplace_back(test::section(1));
    box.bounds = test::bounds(box);
    world.bounds = box.bounds;
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = size / 60.F;
    auto close = world.camera;
    close.orthographic_width_m = close.orthographic_height_m = size / 200.F;
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false, .material_mip_upload_kib = 512U, .capture_guides = true};
    auto const   publish_edit = [&](Texture2DAsset const& replacement) {
        assets.replace(texture_id, replacement);
        box.material = assets.resolve_material(material_id);
        return view.set_interactive_world(world, frame);
    };
    auto const read = [&](Renderer& renderer, std::uint8_t roughness) {
        renderer.draw(world.camera, frame);
        ASSERT_TRUE(test::visibility_buffer.matches(renderer.frame_plan()));
        ASSERT_EQ(renderer.capture_source_hits().at(center).entity, 1U);
        EXPECT_NEAR(renderer.capture_linear(Output::Normals).pixels.at(4 * center + 3), roughness / 255., .001);
    };

    box.material = assets.resolve_material(material_id);
    ASSERT_EQ(view.set_interactive_world(world, frame).texture_uploads, 1U);
    ASSERT_EQ(pinned.set_interactive_world(world, frame).texture_uploads, 0U);
    ASSERT_EQ(publish_edit(superseded).texture_uploads, 1U);
    ASSERT_EQ(closing->set_interactive_world(world, frame).texture_uploads, 0U);
    read(view, 96);
    read(pinned, 32);
    device.wait_idle();
    test::run_with_gpu_held(device, [&] {
        view.prepare(close, frame);
        ASSERT_EQ(view.material_mips().pending, 1U);
        auto const promotion = device.last_submission();
        auto const revision = view.world_revision();
        bool const direct = failure == RequiredMaterialAllocation::DirectStaging;
        struct CopyGate {
            Microsoft::WRL::ComPtr<ID3D12Fence> fence;
            ~CopyGate() {
                if (fence) {
                    EXPECT_EQ(fence->Signal(1), S_OK);
                }
            }
        } copy_gate;
        if (direct) {
            // Occupy every copy slot to route the large required upload to direct staging.
            device.copy_queue().wait_idle();
            graphics::check(device.native().CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&copy_gate.fence)),
                            "Create copy slot test gate");
            auto const record = [&](graphics::CommandQueue& queue, ID3D12GraphicsCommandList&, ID3D12Resource&) {
                graphics::check(queue.native().Wait(copy_gate.fence.Get(), 1), "Hold copy slot");
            };
            for (unsigned slot = 0; slot < graphics::CommandQueue::slot_count; ++slot) {
                ASSERT_TRUE(device.copy_queue().try_copy(device, [](ID3D12Resource&) {}, {}, 1, record));
            }
        }
        auto const fallbacks = device.upload_staging_stats().copy_fallbacks;
        auto const materials = [&] { return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::Materials).allocated_bytes; };
        auto const before = materials();
        // A pinned emission map forces the mandatory batch beyond inline staging.
        assets.set_material_texture(material_id, "emissive_texture", AssetTextureBinding{.texture = emission_id});
        bool const destination = failure == RequiredMaterialAllocation::Destination;
        auto const stage = destination ? MaterialTextureAllocationStage::Destination : MaterialTextureAllocationStage::Staging;
        graphics::test_hooks::fail_required_allocation(
            device.native(), destination ? graphics::MemorySubsystem::Materials : graphics::MemorySubsystem::Upload, destination ? 1U : 0U);
        try {
            static_cast<void>(publish_edit(newest));
            ADD_FAILURE() << "Published despite a required allocation failure.";
        } catch (MaterialTextureAllocationError const& error) {
            EXPECT_EQ(error.stage(), stage);
            EXPECT_NE(std::string_view(error.what()).find("0x8007000E"), std::string_view::npos);
        } catch (std::runtime_error const& error) {
            ADD_FAILURE() << "Required material allocation failure lost its stage: " << error.what();
        }
        EXPECT_FALSE(graphics::test_hooks::clear_required_allocation_fault());
        EXPECT_EQ(device.upload_staging_stats().copy_fallbacks, fallbacks + (direct ? 1U : 0U));
        EXPECT_EQ(view.world_revision(), revision);
        EXPECT_EQ(device.last_submission(), promotion);
        EXPECT_FALSE(device.submission_complete(promotion));
        EXPECT_EQ(materials(), before);
        EXPECT_FALSE(resources->find_stream({newest.image.get(), TextureColorSpace::Linear, TextureCompression::None, true}));
        closing.reset();
    });
    device.wait_idle();
    read(view, 96);
    read(pinned, 32);
    auto const prior = view.world_revision();
    auto const staging = device.upload_staging_stats();
    ASSERT_EQ(view.set_interactive_world(world, frame).texture_uploads, 2U);
    EXPECT_NE(view.world_revision(), prior);
    EXPECT_GT(device.upload_staging_stats().copy_submissions, staging.copy_submissions);
    read(view, 160);
    read(pinned, 32);
}

TEST(RendererTexturedSceneGpu, MaterialReplacementRetainsReadersWhenDestinationAllocationFails) {
    check_required_material_allocation(RequiredMaterialAllocation::Destination);
}

TEST(RendererTexturedSceneGpu, MaterialReplacementRetainsReadersWhenStagingAllocationFails) {
    check_required_material_allocation(RequiredMaterialAllocation::CopyStaging);
}

TEST(RendererTexturedSceneGpu, MaterialReplacementRetainsReadersWhenDirectStagingAllocationFails) {
    check_required_material_allocation(RequiredMaterialAllocation::DirectStaging);
}

TEST(RendererTexturedSceneGpu, SharedMaterialMipRanges) {
    using namespace tajs;
    using namespace renderer;
    test::TestDirectory temp;
    auto const          source = temp.path() / "Paint.png";
    auto const          project = temp.path() / "Project";
    std::filesystem::create_directory(project);
    auto imported = capture::open_source_model(test::lab_directory / "Sources" / "Textured.gltf");
    auto panels = scene::extract_render_world(imported.document, imported.assets);
    ASSERT_EQ(panels.sections.size(), 2U);
    auto caster = panels.sections.front();
    caster.id = imported.document.next_entity_id;
    test::set_translation(caster, {-3.6F, 0, -2.6F});
    caster.bounds = test::bounds(caster);
    ASSERT_GT(caster.material.alpha_cutoff, 0.F);
    ASSERT_LT(caster.bounds.max.x, -2.4F);
    auto const paint = [&](bool blue, assets::AssetId previous) {
        std::vector<std::uint8_t> pixels;
        for (unsigned y = 0; y < 256; ++y) {
            for (unsigned x = 0; x < 256; ++x) {
                auto const stripe = static_cast<std::uint8_t>(((x ^ y) & 2U) ? 250 : 82);
                pixels.insert(pixels.end(), {blue ? std::uint8_t{20} : stripe, 64, blue ? stripe : std::uint8_t{20}, 255});
            }
        }
        platform::write_png(source, 256, 256, std::move(pixels));
        return assets::apply_native_import(imported.assets, assets::read_native_import(source, assets::AssetKind::Texture2D),
                                           {.project_root = project, .existing = previous})
            .asset;
    };
    auto const            texture = paint(false, {});
    assets::MaterialAsset material;
    material.surface.base_color = {1, 1, 1};
    material.surface.specular_factor = 0.F;
    auto const panel_material = imported.assets.create("Shared paint", material);
    imported.assets.set_material_texture(panel_material, "base_color_texture", assets::AssetTextureBinding{texture});
    auto const projection = scene::resolve_scene_instances(imported.document, imported.assets);
    auto       edited = projection.graph;
    for (auto const& panel : panels.sections) {
        auto const* placement = projection.graph.try_get<scene::StaticMeshComponent>(panel.id);
        ASSERT_NE(placement, nullptr);
        auto const  mesh = imported.assets.find(placement->mesh)->get<assets::StaticMeshAsset>();
        auto const& slot = mesh->slots.at(mesh->primitives.front().slot);
        scene::set_material_slot(edited, panel.id, slot.identifier(), panel_material);
    }
    ASSERT_TRUE(scene::store_scene_edits(imported.document, projection, edited));
    auto const resolve = [&] {
        auto world = scene::extract_render_world(imported.document, imported.assets);
        world.camera = {};
        world.camera.position = {0, 0, -6};
        world.camera.projection_kind = scene::CameraProjection::Orthographic;
        world.camera.orthographic_width_m = 4.8F;
        world.camera.orthographic_height_m = 3.2F;
        world.camera.far_distance_m = 30.F;
        world.environment.strength = 0.F;
        world.lights = test::world().lights;
        auto& light = world.lights.front().properties;
        light.direction = {-.70710678F, 0, -.70710678F};
        light.color = {1, 1, 1};
        light.intensity = 4.F;
        world.sections.push_back(caster);
        world.bounds.min.x = caster.bounds.min.x;
        world.bounds.min.z = caster.bounds.min.z;
        return world;
    };
    auto const  world = resolve();
    auto const& image = world.sections[0].material.base_color_texture.image;
    ASSERT_TRUE(image && image == world.sections[1].material.base_color_texture.image);
    auto distant = world.camera;
    distant.orthographic_width_m *= 5.F;
    distant.orthographic_height_m *= 5.F;
    graphics::Device device(test::validation());
    auto const       resources = std::make_shared<RenderResources>(device);
    Renderer         close(device, test::shader_assets(), resources);
    Renderer         overview(device, test::shader_assets(), resources);
    Renderer         reference(device, test::shader_assets(), resources);
    for (auto* view : {&close, &overview, &reference})
        view->resize(width, height);
    FrameOptions frame{.technique = Technique::Hard, .ambient_occlusion = false};
    frame.material_mip_upload_kib = 64U;
    auto const initial = close.set_interactive_world(world, frame);
    EXPECT_EQ(overview.set_interactive_world(world, frame).texture_uploads, 0U);
    EXPECT_GT(initial.texture_uploads, 1U);
    auto const cold = close.material_mips();
    EXPECT_EQ(cold.streamed, 1U);
    EXPECT_GT(cold.pinned, 0U);
    EXPECT_GT(cold.source_bytes, image->encoded.size());
    constexpr std::uint64_t prefix = 256U * 256U * 4U + 128U * 128U * 4U;
    EXPECT_EQ(cold.product_bytes - cold.uploaded_bytes, prefix);
    EXPECT_EQ(overview.material_mips().source_bytes, 0U);
    EXPECT_EQ(overview.material_mips().uploaded_bytes, 0U);

    auto animated = world;
    animated.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{world.sections.size() - 1}});
    reference.set_world(animated, false);
    reference.draw(world.camera, frame);
    auto const full = reference.capture_linear();
    EXPECT_EQ(reference.material_mips().streamed, 0U);
    auto  moved = animated;
    auto& caster_row = moved.sections.back();
    caster_row.transform._41 -= .5F;
    caster_row.bounds.min.x -= .5F;
    caster_row.bounds.max.x -= .5F;
    moved.bounds.min.x -= .5F;
    auto const pose = reference.set_world(moved, false);
    EXPECT_EQ(pose.texture_uploads, 0U);
    EXPECT_GT(pose.instance_bytes, 0U);
    reference.draw(world.camera, frame);
    auto const incremental = reference.capture_linear();
    moved.animation_layout.reset();
    reference.set_world(animated, false);
    reference.set_world(moved, false);
    reference.draw(world.camera, frame);
    test::require_close_images(
        incremental, reference.capture_linear(), 3, [](float, float) { return .00001F; }, "Animated caster must match a full publication");
    reference.set_world(animated, false);
    auto blocked = animated;
    blocked.sections.back().material.alpha_cutoff = 0.F;
    reference.set_world(blocked, false);
    reference.draw(world.camera, frame);
    auto const opaque = reference.capture_linear();
    unsigned   holes = 0;
    for (std::size_t i = 0; i < full.pixels.size(); i += 4U)
        holes += full.pixels[i] > opaque.pixels[i] + .02F;
    ASSERT_GT(holes, 8U) << "The off-screen cutout must cast a measurable shadow on the panels";

    device.set_optional_resources_enabled(false);
    close.draw(world.camera, frame);
    EXPECT_EQ(close.material_mips().requests, 2U);
    EXPECT_EQ(close.material_mips().requested_mip, 0U);
    EXPECT_EQ(close.material_mips().resident_mip, 2U);
    EXPECT_EQ(close.material_mips().deferred, 1U);
    EXPECT_EQ(close.material_mips().uploaded_bytes, cold.uploaded_bytes);
    EXPECT_EQ(close.material_mips().gpu_admission_blocked, 1U);
    auto const coarse = close.capture_linear();
    EXPECT_NE(coarse.pixels, full.pixels);
    // Even the first strip of a large mip needs the entire destination.
    auto strip = frame;
    strip.material_mip_upload_kib = 1U;
    close.prepare(world.camera, strip);
    EXPECT_EQ(close.material_mips().gpu_admission_blocked, 1U);
    EXPECT_EQ(close.material_mips().pending, 0U);
    EXPECT_EQ(close.material_mips().uploaded_bytes, cold.uploaded_bytes);
    overview.draw(distant, frame);
    EXPECT_EQ(overview.material_mips().gpu_admission_blocked, 0U);
    EXPECT_EQ(overview.material_mips().shared, 1U);
    EXPECT_EQ(overview.material_mips().requested_mip, 2U);
    EXPECT_EQ(overview.material_mips().merged_mip, 0U);
    device.set_optional_resources_enabled(true);
    device.wait_idle();
    test::run_with_gpu_held(device, [&] {
        close.prepare(world.camera, frame);
        EXPECT_EQ(close.material_mips().pending, 1U);
        EXPECT_EQ(close.material_mips().gpu_admission_blocked, 0U);
        EXPECT_EQ(close.material_mips().resident_mip, 2U);
        EXPECT_EQ(close.material_mips().uploaded_bytes - cold.uploaded_bytes, 64U * 1024U);
        overview.prepare(distant, frame);
        EXPECT_EQ(overview.material_mips().pending, 1U);
        EXPECT_EQ(overview.material_mips().resident_mip, 2U);
        EXPECT_EQ(overview.material_mips().uploaded_bytes, 0U);
        close.camera_moved();
        close.prepare(distant, frame);
    });
    device.wait_idle();
    close.prepare(distant, frame);
    EXPECT_EQ(close.material_mips().stale, 1U) << "A cut made the queued promotion obsolete";
    EXPECT_EQ(close.material_mips().resident_mip, 2U);
    auto const before = close.material_mips();
    close.prepare(world.camera, frame);
    device.wait_idle();
    overview.prepare(distant, frame);
    EXPECT_EQ(overview.material_mips().resident_mip, 1U);
    frame.material_mip_upload_kib = 256U;
    close.prepare(world.camera, frame);
    device.wait_idle();
    close.draw(world.camera, frame);
    auto const settled = close.material_mips();
    EXPECT_EQ(settled.resident_mip, 0U);
    EXPECT_EQ(settled.pending, 0U);
    EXPECT_EQ(settled.uploaded_bytes - before.uploaded_bytes, prefix);
    EXPECT_EQ(settled.product_bytes, before.product_bytes);
    EXPECT_GT(settled.copied_bytes, before.copied_bytes);
    std::cout << "Material mip bytes: encoded input " << settled.source_bytes << ", CPU product " << settled.product_bytes
              << ", cold uploaded " << cold.uploaded_bytes << ", selective upload " << settled.uploaded_bytes - before.uploaded_bytes
              << ", reused GPU suffix " << settled.copied_bytes - before.copied_bytes << ", retained " << settled.resident_bytes << '\n';
    test::require_close_images(
        close.capture_linear(), full, 3, [](float, float) { return .00001F; },
        "Promoted material and pinned caster differ from full residency");

    close.prepare(distant, frame);
    ASSERT_EQ(close.material_mips().resident_mip, 2U);
    ASSERT_EQ(paint(true, texture), texture);
    auto const replacement = resolve();
    ASSERT_NE(replacement.sections[0].material.base_color_texture.image, image);
    device.wait_idle();
    test::run_with_gpu_held(device, [&] {
        close.prepare(world.camera, frame);
        EXPECT_EQ(close.material_mips().pending, 1U);
        close.set_interactive_world(replacement, frame);
        EXPECT_EQ(close.material_mips().pending, 0U);
    });
    device.wait_idle();
    // The second view retains the previous immutable image. Polling its old
    // upload after reimport must never publish over the replacement.
    overview.prepare(world.camera, frame);
    frame.material_mip_upload_kib = 1U;
    close.draw(world.camera, frame);
    EXPECT_EQ(close.material_mips().resident_mip, 2U);
    EXPECT_EQ(close.material_mips().deferred, 1U);
    auto const refreshed = close.capture_linear();
    double     red = 0, blue = 0;
    for (std::size_t i = 0; i < refreshed.pixels.size(); i += 4U) {
        red += refreshed.pixels[i];
        blue += refreshed.pixels[i + 2U];
    }
    EXPECT_GT(blue, red * 2.);
    frame.technique = Technique::RayTraced;
    // A shadow consumes the off-screen mask but never shades the blocker.
    // Switching the primary forces full products even with the same rays
    // available. The shading control uses an independent full publication.
    close.set_interactive_world(replacement, frame);
    close.draw(world.camera, frame);
    ASSERT_EQ(close.frame_plan().visibility.effective, FrameProvider::RayTracedShadows);
    EXPECT_EQ(close.material_mips().streamed, 1U);
    EXPECT_EQ(close.material_mips().resident_mip, 2U);
    frame.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    // Both passes have a ray scene. A low-level caller must not record
    // shaded hits against the previous pass's coarse material bindings.
    static_cast<void>(device.begin());
    EXPECT_THROW(close.record(world.camera, frame), std::logic_error);
    device.cancel_recording();
    close.draw(world.camera, frame);
    EXPECT_EQ(close.material_mips().streamed, 0U);
    ASSERT_EQ(close.frame_plan().primary.effective, FrameProvider::SoftwarePrimary);
    reference.set_world(replacement, true);
    reference.draw(world.camera, frame);
    test::require_close_images(
        close.capture_linear(), reference.capture_linear(), 3, [](float, float) { return .00001F; },
        "Shaded primary hits need complete material products");
}

TEST(RendererTexturedSceneGpu, Contracts) {
    auto const validate = tajs::test::validation();
    run(tajs::test::shader_assets(), validate);
}

TEST(RendererTexturedSceneGpu, TextureBudgetsEvictAndRecoverIndependently) {
    using namespace tajs;
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         view(device, test::shader_assets(), resources);
    view.resize(width, height);
    auto world = test::world();
    world.lights.clear();
    auto  box = test::section(1);
    auto& binding = box.material.normal_texture;
    binding.image = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png({512, 512, std::vector<std::uint8_t>(512 * 512 * 4, 128)})});
    binding.transform.scale = {.01F, .01F};
    world.bounds = box.bounds = test::bounds(box);
    world.sections = {box};
    auto& camera = world.camera;
    camera.position = {0, 0, -6};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = camera.orthographic_height_m = 4.F;
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.material_mip_upload_kib = 1024;
    frame.material_cpu_budget_mib = 1;
    frame.material_gpu_budget_mib = 4;
    view.set_interactive_world(world, frame);
    auto settle = [&] {
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do {
            view.prepare(camera, frame);
            device.wait_idle();
            auto const& stats = view.material_mips();
            if ((!stats.resident_mip || stats.gpu_budget_blocked) && !stats.pending)
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        FAIL() << "Texture budget failed to settle";
    };
    settle();
    EXPECT_EQ(view.material_mips().resident_mip, 0U);
    EXPECT_GT(view.material_mips().cpu_evictions, 0U);
    EXPECT_GT(view.material_mips().cpu_reloads, 0U);
    EXPECT_EQ(view.material_mips().cpu_chain_bytes, 0U);
    frame.material_gpu_budget_mib = 1;
    settle();
    EXPECT_GT(view.material_mips().gpu_evictions, 0U);
    EXPECT_EQ(view.material_mips().gpu_budget_blocked, 1U);
    EXPECT_EQ(view.material_mips().gpu_admission_blocked, 0U);
    EXPECT_LE(view.material_mips().resident_bytes, 1U << 20);
    frame.material_gpu_budget_mib = frame.material_cpu_budget_mib = 4;
    settle();
    EXPECT_EQ(view.material_mips().resident_mip, 0U);
    EXPECT_GT(view.material_mips().cpu_chain_bytes, 1U << 20);
}

TEST(RendererTexturedSceneGpu, LocalTextureBudgetPreservesSharedDetail) {
    using namespace tajs;
    using namespace renderer;
    graphics::Device device(test::validation());
    auto const       resources = std::make_shared<RenderResources>(device);
    auto             close = std::make_unique<Renderer>(device, test::shader_assets(), resources);
    Renderer         overview(device, test::shader_assets(), resources);
    close->resize(width, height);
    overview.resize(width, height);

    scene::RenderWorldSnapshot world;
    auto                       box = test::section(1);
    auto&                      binding = box.material.normal_texture;
    binding.image = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png({512, 512, std::vector<std::uint8_t>(512 * 512 * 4, 128)})});
    binding.transform.scale = {.01F, .01F};
    world.bounds = box.bounds = test::bounds(box);
    world.sections = {box};
    auto& camera = world.camera;
    camera.position = {0, 0, -6};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = camera.orthographic_height_m = 4.F;
    auto distant = camera;
    distant.orthographic_width_m = distant.orthographic_height_m = 1024.F;
    FrameOptions funded{.technique = Technique::Off, .ambient_occlusion = false};
    funded.material_mip_upload_kib = 2048U;
    funded.material_gpu_budget_mib = funded.material_cpu_budget_mib = 4U;
    auto tight = funded;
    tight.material_gpu_budget_mib = 1U;
    close->set_interactive_world(world, funded);
    ASSERT_EQ(overview.set_interactive_world(world, tight).texture_uploads, 0U);
    overview.prepare(distant, tight);
    ASSERT_EQ(overview.material_mips().requested_mip, 3U);
    auto const cold = overview.footprints().textures;
    ASSERT_EQ(cold.size(), 1U);
    ASSERT_EQ(cold.front().levels, 7U);

    if (auto const budget = device.video_memory_budget();
        budget && budget->budget_bytes && budget->budget_bytes - std::min(budget->budget_bytes, budget->usage_bytes) < (128ULL << 20))
        GTEST_SKIP() << "Requires device headroom to isolate the view budget";

    // Fit mips 2 and 1 in one upload, then begin a bounded upload of mip 0.
    auto strips = funded;
    strips.material_mip_upload_kib = 320U;
    close->prepare(camera, strips);
    device.wait_idle();
    close->prepare(camera, strips);
    ASSERT_EQ(close->material_mips().resident_mip, 1U);
    ASSERT_EQ(close->material_mips().pending, 1U);
    auto const in_progress = close->material_mips();
    overview.prepare(distant, tight);
    EXPECT_EQ(overview.material_mips().stale, 0U);
    EXPECT_EQ(overview.material_mips().pending_bytes, in_progress.pending_bytes);
    EXPECT_GT(overview.material_mips().gpu_over_budget_bytes, 0U);
    EXPECT_EQ(overview.material_mips().resident_mip, 1U);

    close->prepare(camera, funded);
    device.wait_idle();
    close->prepare(camera, funded);
    ASSERT_EQ(close->material_mips().requested_mip, 0U);
    ASSERT_EQ(close->material_mips().resident_mip, 0U);
    ASSERT_EQ(close->material_mips().pending, 0U);
    auto const full = close->footprints().textures;
    ASSERT_EQ(full.size(), 1U);
    ASSERT_EQ(full.front().levels, 10U);
    ASSERT_GT(full.front().payload_bytes, 1U << 20);
    auto const uploaded = close->material_mips().uploaded_bytes;
    auto const memory = [&] { return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::Materials); };
    auto const peak = memory().peak_allocated_bytes;

    for (unsigned order = 0; order < 2; ++order) {
        SCOPED_TRACE(order);
        if (order == 0)
            close->prepare(camera, funded);
        overview.prepare(distant, tight);
        auto const& far_stats = overview.material_mips();
        ASSERT_FALSE(far_stats.memory_pressure);
        EXPECT_EQ(far_stats.shared, 1U);
        EXPECT_EQ(far_stats.merged_mip, 0U);
        EXPECT_EQ(far_stats.resident_mip, 0U);
        EXPECT_GT(far_stats.gpu_over_budget_bytes, 0U);
        EXPECT_EQ(far_stats.gpu_evictions, 0U);
        EXPECT_EQ(far_stats.uploaded_bytes, 0U);
        EXPECT_EQ(overview.footprints().textures.front().payload_bytes, full.front().payload_bytes);
        if (order == 1)
            close->prepare(camera, funded);
        device.wait_idle();
        EXPECT_EQ(close->material_mips().resident_mip, 0U);
        EXPECT_EQ(close->material_mips().pending_bytes, 0U);
        EXPECT_EQ(close->material_mips().uploaded_bytes, uploaded);
        EXPECT_EQ(memory().peak_allocated_bytes, peak);
    }

    // The only reader that needs mip 0 also lowers its cap. No reader funds
    // that residency now, so the shared backing can return to the coarse range.
    close->prepare(camera, tight);
    EXPECT_EQ(close->material_mips().gpu_evictions, 1U);
    EXPECT_EQ(close->material_mips().resident_mip, 3U);
    overview.prepare(distant, tight);
    EXPECT_EQ(overview.footprints().textures.front().payload_bytes, cold.front().payload_bytes);
    close->prepare(camera, funded);
    device.wait_idle();
    close->prepare(camera, funded);
    ASSERT_EQ(close->material_mips().resident_mip, 0U);
    overview.prepare(distant, tight);
    device.wait_idle();

    auto const live = memory().allocated_bytes;
    close.reset();
    overview.prepare(distant, tight);
    device.wait_idle();
    EXPECT_EQ(overview.material_mips().shared, 0U);
    EXPECT_EQ(overview.material_mips().merged_mip, 3U);
    EXPECT_EQ(overview.material_mips().resident_mip, 3U);
    EXPECT_EQ(overview.material_mips().gpu_over_budget_bytes, 0U);
    EXPECT_EQ(overview.footprints().textures.front().payload_bytes, cold.front().payload_bytes);
    EXPECT_LE(memory().allocated_bytes + (1U << 20), live);
}

TEST(RendererTexturedSceneGpu, SharedMipProgressUsesTheFundingView) {
    using namespace tajs;
    using namespace renderer;
    graphics::Device device(test::validation());
    if (auto const budget = device.video_memory_budget();
        budget && budget->budget_bytes && budget->budget_bytes - std::min(budget->budget_bytes, budget->usage_bytes) < (128ULL << 20))
        GTEST_SKIP() << "Requires device headroom to isolate the view budget";
    auto               resources = std::make_shared<RenderResources>(device);
    Renderer           close(device, test::shader_assets(), resources);
    auto               middle = std::make_unique<Renderer>(device, test::shader_assets(), resources);
    constexpr unsigned size = 257;
    close.resize(size, size);
    middle->resize(size, size);
    auto  world = test::world();
    auto& box = world.sections.emplace_back(test::section(1));
    box.material.normal_texture.image = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png({1024, 1024, std::vector<std::uint8_t>(1024 * 1024 * 4, 128)})});
    world.bounds = box.bounds = test::bounds(box);
    auto& near_view = world.camera;
    near_view.position = {0, 0, -6};
    near_view.projection_kind = scene::CameraProjection::Orthographic;
    near_view.orthographic_width_m = near_view.orthographic_height_m = size / 800.F;
    auto mid_view = near_view;
    mid_view.orthographic_width_m = mid_view.orthographic_height_m = size / 400.F;
    FrameOptions tight{.technique = Technique::Off, .ambient_occlusion = false};
    tight.material_mip_upload_kib = 8192U;
    tight.material_cpu_budget_mib = 8U;
    tight.material_gpu_budget_mib = 1U;
    auto funded = tight;
    funded.material_gpu_budget_mib = 8U;
    auto const check = [](Renderer const& reader, MaterialTextures::TextureFootprint::Stream expected) {
        auto const textures = reader.footprints().textures;
        ASSERT_EQ(textures.size(), 1U);
        auto const& texture = textures.front();
        ASSERT_TRUE(texture.stream);
        EXPECT_EQ(texture.stream->requested, expected.requested);
        EXPECT_EQ(texture.stream->admitted, expected.admitted);
        EXPECT_EQ(texture.stream->resident, expected.resident);
        EXPECT_EQ(texture.levels, 11U - expected.resident);
        EXPECT_EQ(reader.material_mips().admitted_mip, expected.admitted);
        EXPECT_EQ(reader.material_mips().coarser_than_requested, expected.requested < expected.resident ? 1U : 0U);
    };
    close.set_interactive_world(world, tight);
    EXPECT_EQ(middle->set_interactive_world(world, funded).texture_uploads, 0U);
    close.prepare(near_view, tight);
    device.wait_idle();
    close.prepare(near_view, tight);
    ASSERT_EQ(close.material_mips().requested_mip, 0U);
    ASSERT_EQ(close.material_mips().resident_mip, 2U);
    ASSERT_EQ(close.material_mips().gpu_budget_blocked, 1U);
    check(close, {.requested = 0, .admitted = 2, .resident = 2});

    // The finer request cannot pay for the 512² mip. The middle reader can.
    // Its budget must never be spent on the other reader's 1024² request.
    auto const before = middle->material_mips().uploaded_bytes;
    middle->prepare(mid_view, funded);
    ASSERT_EQ(middle->material_mips().requested_mip, 1U);
    EXPECT_EQ(middle->material_mips().merged_mip, 0U);
    EXPECT_EQ(middle->material_mips().pending, 1U);
    EXPECT_EQ(middle->material_mips().uploaded_bytes - before, 512U * 512U * 4U);
    check(*middle, {.requested = 1, .admitted = 1, .resident = 2});
    device.wait_idle();
    close.prepare(near_view, tight);
    // The tight view publishes the peer-funded level first. The uploader
    // still has its previous descriptor, even for an in-place sparse copy.
    check(close, {.requested = 0, .admitted = 4, .resident = 1});
    check(*middle, {.requested = 1, .admitted = 1, .resident = 2});
    middle->prepare(mid_view, funded);
    check(*middle, {.requested = 1, .admitted = 1, .resident = 1});
    EXPECT_EQ(middle->material_mips().resident_mip, 1U);
    EXPECT_EQ(middle->material_mips().pending, 0U);
    EXPECT_EQ(close.material_mips().resident_mip, 1U);
    EXPECT_GT(close.material_mips().gpu_over_budget_bytes, 0U);

    // Return to coarse, then close the funding reader between upload and
    // publication. The remaining view must not adopt a now-unfunded suffix.
    auto distant = near_view;
    distant.orthographic_width_m = distant.orthographic_height_m = 100.F;
    middle->prepare(distant, funded);
    close.prepare(distant, tight);
    device.wait_idle();
    close.prepare(near_view, tight);
    device.wait_idle();
    close.prepare(near_view, tight);
    ASSERT_EQ(close.material_mips().resident_mip, 2U);
    middle->prepare(mid_view, funded);
    ASSERT_EQ(middle->material_mips().pending, 1U);
    device.wait_idle();
    middle.reset();
    close.prepare(near_view, tight);
    EXPECT_GE(close.material_mips().resident_mip, 2U);
    EXPECT_EQ(close.material_mips().gpu_over_budget_bytes, 0U);
    EXPECT_EQ(close.material_mips().pending, 0U);
}
