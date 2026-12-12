#include "tests/native/scene/scene_fixture.h"
#include "engine/scene/scene_instances.h"
#include "tests/support/graphics.h"
#include "engine/platform/image.h"
#include "engine/assets/texture_product.h"
#include "engine/renderer/materials/texture_product_upload.h"
#include "tests/support/render_fixture.h"
#include "tools/capture/source_model.h"
#include "engine/renderer/materials/material_textures.h"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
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

void check_extended_bindings(graphics::Device& device, renderer::Renderer& viewer) {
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

    if (renderer::MaterialTextures::capacity_for(device) == renderer::MaterialTextures::tier1_capacity) {
        bool reported_limit = false;
        try {
            test::publish(viewer, document, false);
        } catch (const std::length_error&) {
            reported_limit = true;
        }
        require(reported_limit, "Tier 1 should report when a scene exceeds its texture binding limit.");
        std::cout << "Verified the Tier 1 material binding limit.\n";
        return;
    }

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
    const auto mapped = paint(renderer::Output::Normals);
    const auto traced = reference();
    require(!center_matches(unmapped, mapped, 12), "A test normal map did not affect the raster shading normal.");
    if (std::abs(unmapped_trace - traced) <= .025f) {
        throw std::runtime_error(std::format("Path reference missed the oblique normal fixture ({} vs {}).", unmapped_trace, traced));
    }
    object.material.normal_texture.compression = TextureCompression::BC5;
    require(center_matches(mapped, paint(renderer::Output::Normals), 2), "BC5 changed the decoded raster normal.");
    require(std::abs(traced - reference()) < .015f, "BC5 changed the decoded path reference normal.");

    object.material.normal_texture = {};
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

void run(const std::filesystem::path& assets, bool warp, bool validate) {
    auto imported = capture::open_source_model(test::lab_directory / "Sources" / "Textured.gltf");
    auto document = scene::extract_render_world(imported.document, imported.assets);
    require(document.sections.size() == 2 && document.sections[0].mesh && document.sections[0].mesh == document.sections[1].mesh,
            "Two imported nodes should share one source mesh.");
    document.camera = {};
    document.camera.position = {0, 0, -6};

    graphics::Device   device(warp, validate);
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
        renderer::Renderer second(device, assets, resources, scene::DescriptorBinding::Bounded);
        second.resize(width, height);
        require(second.descriptor_binding() == scene::DescriptorBinding::Bounded &&
                    second.material_capacity() == renderer::MaterialTextures::tier1_capacity,
                "Forcing bounded descriptors must select the bounded material table on a capable adapter.");
        auto const shared = test::publish(second, document, true);
        require(shared.meshes_in_use == 1 && shared.mesh_uploads == 0 && shared.texture_uploads == 0,
                "Independent views should reuse immutable geometry and texture uploads through the shared owner.");
        auto bounded_frame = frame;
        bounded_frame.descriptor_binding = scene::DescriptorBinding::Bounded;
        second.draw(document.camera, bounded_frame);
        require(second.capture() == base_color, "A second view should render the same inputs with its own descriptors and targets.");
        bool mismatched_policy = false;
        try {
            second.prepare(document.camera, frame);
        } catch (std::invalid_argument const&) {
            mismatched_policy = true;
        }
        require(mismatched_policy, "A frame must not silently use a descriptor policy different from the renderer's publication.");
        auto reference = frame;
        reference.output = renderer::Output::PathReference;
        reference.reference_samples = reference.reference_bounces = 1U;
        viewer.draw(document.camera, reference);
        reference.descriptor_binding = scene::DescriptorBinding::Bounded;
        second.draw(document.camera, reference);
        require(second.capture_linear(renderer::Output::PathReference).pixels ==
                    viewer.capture_linear(renderer::Output::PathReference).pixels,
                "Bounded and automatic material shader variants must preserve the same textured path radiance.");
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
    check_extended_bindings(device, viewer);
    check_textured_primitives(viewer);
    check_block_compression(device, viewer);
}
} // namespace

TEST(RendererTexturedSceneGpu, Contracts) {
    bool warp = tajs::test::use_warp();
    bool validate = tajs::test::validation() == graphics::ValidationMode::Gpu;
    run(tajs::test::shader_assets(), warp, validate);
}
