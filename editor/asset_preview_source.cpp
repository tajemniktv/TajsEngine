#include "editor/asset_preview_source.h"

#include "engine/assets/material_edit.h"
#include "engine/assets/texture_product.h"
#include "engine/platform/hdr_image.h"
#include "engine/scene/authoring.h"
#include "engine/scene/scene_instances.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <unordered_set>

namespace tajs::editor {
using namespace DirectX;

std::vector<assets::AssetId> asset_preview_dependencies(assets::AssetDatabase const& database, assets::AssetId id) {
    std::vector<assets::AssetId>                             result{id};
    std::unordered_set<assets::AssetId, assets::AssetIdHash> visited{id};
    for (std::size_t index = 0; index < result.size(); ++index) {
        if (auto const* record = database.find(result[index])) {
            for (auto const dependency : record->dependencies()) {
                if (visited.insert(dependency).second) {
                    result.push_back(dependency);
                }
            }
        }
    }
    return result;
}

namespace {
float srgb_to_linear(float value) { return value <= .04045F ? value / 12.92F : std::pow((value + .055F) / 1.055F, 2.4F); }

std::uint8_t display(float value) {
    value = std::clamp(value, 0.0F, 1.0F);
    auto const srgb = value <= .0031308F ? 12.92F * value : 1.055F * std::pow(value, 1.0F / 2.4F) - .055F;
    return static_cast<std::uint8_t>(std::lround(srgb * 255.0F));
}

template <class Sample> platform::RgbaImage fit(unsigned width, unsigned height, unsigned extent, bool square, Sample const& sample) {
    if (width == 0U || height == 0U) {
        throw std::invalid_argument("The texture has no image pixels.");
    }
    auto const scale = static_cast<float>(extent) / static_cast<float>(std::max(width, height));
    auto const fit_extent = [scale, square, extent](unsigned value) {
        return std::clamp(static_cast<unsigned>(std::lround((square ? scale : std::min(1.F, scale)) * static_cast<float>(value))), 1U,
                          extent);
    };
    auto const          fit_width = fit_extent(width);
    auto const          fit_height = fit_extent(height);
    auto const          output_width = square ? extent : fit_width;
    auto const          output_height = square ? extent : fit_height;
    auto const          left = (output_width - fit_width) / 2U;
    auto const          top = (output_height - fit_height) / 2U;
    platform::RgbaImage output{.width = output_width,
                               .height = output_height,
                               .pixels = std::vector<std::uint8_t>(std::size_t{output_width} * output_height * 4U)};
    for (unsigned y = 0U; y < fit_height; ++y) {
        for (unsigned x = 0U; x < fit_width; ++x) {
            auto const from = (std::size_t{y} * height / fit_height * width + std::size_t{x} * width / fit_width) * 4U;
            auto const to = (std::size_t{top + y} * output_width + left + x) * 4U;
            auto const rgba = sample(from, x, y);
            static_cast<void>(std::ranges::copy(rgba, output.pixels.data() + to));
        }
    }
    return output;
}

platform::RgbaImage preview_texture(assets::Texture2DAsset const& texture, unsigned extent, bool square) {
    auto const image = assets::decoded_texture(texture.image->bytes(), extent);
    bool const linear_color =
        texture.color_space == assets::TextureColorSpace::Linear && texture.compression != assets::TextureCompression::BC5;
    return fit(image.width, image.height, extent, square, [&](std::size_t offset, unsigned x, unsigned y) {
        auto const                   checker = ((x / 8U + y / 8U) % 2U == 0U) ? .25F : .38F;
        auto const                   background = srgb_to_linear(checker);
        auto const                   alpha = static_cast<float>(image.pixels[offset + 3U]) / 255.0F;
        std::array<std::uint8_t, 4U> pixel{};
        for (std::size_t channel = 0U; channel < 3U; ++channel) {
            auto const source = static_cast<float>(image.pixels[offset + channel]) / 255.0F;
            pixel[channel] = display(std::lerp(background, linear_color ? source : srgb_to_linear(source), alpha));
        }
        pixel[3U] = 255U;
        return pixel;
    });
}

platform::RgbaImage preview_environment(assets::EnvironmentTextureAsset const& texture, unsigned extent, bool square) {
    auto const hdr = platform::decode_hdr_image(texture.encoded);
    return fit(hdr.width, hdr.height, extent, square, [&](std::size_t offset, unsigned, unsigned) {
        std::array<std::uint8_t, 4U> pixel{};
        for (std::size_t channel = 0U; channel < 3U; ++channel) {
            auto const value = hdr.pixels[offset + channel];
            pixel[channel] = display(value / (1.0F + value));
        }
        pixel[3U] = 255U;
        return pixel;
    });
}

std::shared_ptr<assets::MeshAsset const> material_sphere() {
    static auto const sphere = [] {
        auto               mesh = std::make_shared<assets::MeshAsset>();
        constexpr unsigned slices = 32U;
        constexpr unsigned stacks = 16U;
        mesh->min = {-1.0F, -1.0F, -1.0F};
        mesh->max = {1.0F, 1.0F, 1.0F};
        mesh->texcoord_mask = 3U;
        for (unsigned row = 0U; row <= stacks; ++row) {
            auto const v = static_cast<float>(row) / static_cast<float>(stacks);
            float      radial{}, y{};
            XMScalarSinCos(&radial, &y, v * XM_PI);
            for (unsigned column = 0U; column <= slices; ++column) {
                auto const u = static_cast<float>(column) / static_cast<float>(slices);
                float      sine{}, cosine{};
                XMScalarSinCos(&sine, &cosine, u * XM_2PI);
                XMFLOAT3 const normal{radial * cosine, y, radial * sine};
                mesh->vertices.push_back(
                    {.position = normal, .normal = normal, .uv = {u, v}, .tangent = {-sine, 0.0F, cosine, 1.0F}, .uv1 = {u, v}});
                if (row == stacks || column == slices) {
                    continue;
                }
                auto const a = row * (slices + 1U) + column;
                auto const b = a + slices + 1U;
                if (row != 0U) {
                    static_cast<void>(mesh->indices.insert(mesh->indices.end(), {a, a + 1U, b}));
                }
                if (row + 1U != stacks) {
                    static_cast<void>(mesh->indices.insert(mesh->indices.end(), {a + 1U, b + 1U, b}));
                }
            }
        }
        return mesh;
    }();
    return sphere;
}

void stage_preview_view(scene::RenderWorldSnapshot& world, bool allow_empty = false, bool backlight = false) {
    if (world.sections.empty() && !allow_empty) {
        throw std::invalid_argument("This asset contains no visible mesh geometry.");
    }
    auto const min = XMLoadFloat3(&world.bounds.min);
    auto const max = XMLoadFloat3(&world.bounds.max);
    auto const center = min * .5F + max * .5F;
    auto const radius = std::max(0.001F, XMVectorGetX(XMVector3Length(max * .5F - min * .5F)));
    if (!std::isfinite(radius)) {
        throw std::invalid_argument("The asset bounds are too large to frame a preview.");
    }
    auto const direction = XMVector3Normalize(XMVectorSet(-1.8F, -1.3F, 2.2F, 0.0F));
    world.camera = {.yaw = std::atan2(XMVectorGetX(direction), XMVectorGetZ(direction)),
                    .pitch = std::asin(XMVectorGetY(direction)),
                    .near_distance_m = radius * .1F,
                    .far_distance_m = radius * 6.0F};
    XMStoreFloat3(&world.camera.position, center - direction * (radius * 2.65F));
    scene::validate_camera_clip(world.camera);
    if (!world.environment.texture && !world.environment.sky && world.lights.empty()) {
        auto const sign = backlight ? -1.F : 1.F;
        world.lights.push_back(
            {.kind = scene::LightKind::Directional, .properties = {{.intensity = 4.F}, {.35F * sign, .8F * sign, -.48F * sign}}});
    }
    for (auto& light : world.lights) {
        light.properties.shadows = false;
    }
}

scene::RenderWorldSnapshot build_scene_preview(scene::SceneDocument const& authored, assets::AssetDatabase const& database) {
    auto graph = scene::resolve_scene_instances(authored, database).graph;
    auto world = scene::extract_render_world(graph, database);
    if (world.sections.empty()) {
        world.bounds = {{-1.F, -1.F, -1.F}, {1.F, 1.F, 1.F}};
        scene::EntityTransforms const transforms(graph);
        for (std::size_t index = 0; index < graph.size(); ++index) {
            auto const point = transforms.position(index);
            auto const center = XMLoadFloat3(&point);
            auto const radius = XMVectorReplicate(.5F);
            XMStoreFloat3(&world.bounds.min, XMVectorMin(XMLoadFloat3(&world.bounds.min), center - radius));
            XMStoreFloat3(&world.bounds.max, XMVectorMax(XMLoadFloat3(&world.bounds.max), center + radius));
        }
    }
    stage_preview_view(world, true);
    return world;
}
} // namespace

AssetPreviewSource build_asset_preview(assets::AssetDatabase const& database, assets::AssetId id, unsigned extent, bool square,
                                       MaterialPreview settings) {
    auto const* record = database.find(id);
    if (record == nullptr) {
        throw std::invalid_argument("The asset is no longer available.");
    }
    if (auto const* texture = record->get<assets::Texture2DAsset>()) {
        return preview_texture(*texture, extent, square);
    }
    if (auto const* environment = record->get<assets::EnvironmentTextureAsset>()) {
        if (environment->sky) {
            // A shared atmosphere is a recipe. Preview it with the same renderer
            // and default noon clock as a Scene without a running clock.
            scene::SceneDocument preview;
            scene::set_scene_environment(preview, database, {.texture = id, .source = scene::EnvironmentSource::Texture});
            auto world = scene::extract_render_world(preview, database);
            world.camera.pitch = .32F;
            return world;
        }
        return preview_environment(*environment, extent, square);
    }
    scene::RenderWorldSnapshot world;
    if (record->kind() == assets::AssetKind::Material || record->kind() == assets::AssetKind::MaterialInstance) {
        XMFLOAT4X4 transform{};
        XMStoreFloat4x4(&transform, XMMatrixIdentity());
        auto const material = database.resolve_material(id);
        // Preview the geometry alone. Slot defaults, variants and paint belong to the mesh.
        auto append = [&](assets::StaticMeshPrimitive const& primitive) {
            auto const& mesh = *primitive.mesh;
            assets::validate_material_geometry(mesh, material);
            scene::Bounds const bounds{.min = mesh.min, .max = mesh.max};
            if (world.sections.empty()) {
                world.bounds = bounds;
            } else {
                XMStoreFloat3(&world.bounds.min, XMVectorMin(XMLoadFloat3(&world.bounds.min), XMLoadFloat3(&mesh.min)));
                XMStoreFloat3(&world.bounds.max, XMVectorMax(XMLoadFloat3(&world.bounds.max), XMLoadFloat3(&mesh.max)));
            }
            world.sections.push_back({.mesh = primitive.mesh,
                                      .transform = transform,
                                      .material = material,
                                      .bounds = bounds,
                                      .id = 1U,
                                      .primitive = static_cast<unsigned>(world.sections.size()),
                                      .authored_outward_normals = primitive.authored_outward_normals,
                                      .casts_shadows = false});
        };
        if (settings.mesh) {
            auto const* selected = database.find(settings.mesh);
            auto const* geometry = selected ? selected->get<assets::StaticMeshAsset>() : nullptr;
            if (!geometry)
                throw std::invalid_argument("Preview mesh unavailable. Choose another mesh.");
            for (auto const& primitive : geometry->primitives)
                append(primitive);
        } else {
            append({.mesh = material_sphere(), .authored_outward_normals = true});
        }
    } else if (auto const* source = record->get<assets::SceneAsset>()) {
        return build_scene_preview(source->graph, database);
    } else {
        scene::EntityWorld graph;
        static_cast<void>(scene::place_mesh(graph, id, record->name, {}));
        world = scene::extract_render_world(graph, database);
    }
    stage_preview_view(world, false, settings.backlight);
    return world;
}

} // namespace tajs::editor
