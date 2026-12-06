//--------------------------------------------------------------------------------------------------
// Copyright (c) Grzegorz Kaczmarski (TajemnikTV) 2026 - 2026. All rights reserved.                -
//                                                                                                 -
//--------------------------------------------------------------------------------------------------

#include "editor/asset_thumbnails.h"
#include "editor/workspace.h"
#include "engine/assets/derived_data.h"
#include "engine/core/log.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/platform/hdr_image.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/authoring.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <span>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace tajs::editor {
namespace {
using namespace DirectX;
using Microsoft::WRL::ComPtr;
constexpr unsigned    extent = 128U;
constexpr unsigned    pitch = extent * 4U;
constexpr std::size_t cache_capacity = 160U;
constexpr auto        preview_format = renderer::PreviewTexture::format;

std::vector<assets::AssetId> dependencies(assets::AssetDatabase const& database, assets::AssetId id) {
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

float srgb_to_linear(float value) { return value <= .04045F ? value / 12.92F : std::pow((value + .055F) / 1.055F, 2.4F); }

std::uint8_t display(float value) {
    value = std::clamp(value, 0.0F, 1.0F);
    auto const srgb = value <= .0031308F ? 12.92F * value : 1.055F * std::pow(value, 1.0F / 2.4F) - .055F;
    return static_cast<std::uint8_t>(std::lround(srgb * 255.0F));
}

template <class Sample> platform::RgbaImage fit(unsigned width, unsigned height, Sample const& sample) {
    if (width == 0U || height == 0U) {
        throw std::invalid_argument("The texture has no image pixels.");
    }
    auto const scale = static_cast<float>(extent) / static_cast<float>(std::max(width, height));
    auto const fit_extent = [scale](unsigned value) {
        return std::clamp(static_cast<unsigned>(std::lround(scale * static_cast<float>(value))), 1U, extent);
    };
    auto const          fit_width = fit_extent(width);
    auto const          fit_height = fit_extent(height);
    auto const          left = (extent - fit_width) / 2U;
    auto const          top = (extent - fit_height) / 2U;
    platform::RgbaImage output{.width = extent, .height = extent, .pixels = std::vector<std::uint8_t>(std::size_t{pitch} * extent)};
    for (unsigned y = 0U; y < fit_height; ++y) {
        for (unsigned x = 0U; x < fit_width; ++x) {
            auto const from = (std::size_t{y} * height / fit_height * width + std::size_t{x} * width / fit_width) * 4U;
            auto const to = (std::size_t{top + y} * extent + left + x) * 4U;
            auto const rgba = sample(from, x, y);
            static_cast<void>(std::ranges::copy(rgba, output.pixels.data() + to));
        }
    }
    return output;
}

platform::RgbaImage preview_texture(assets::Texture2DAsset const& texture) {
    auto const image = assets::decoded_texture(texture.image->encoded, extent);
    bool const linear_color =
        texture.color_space == assets::TextureColorSpace::Linear && texture.compression != assets::TextureCompression::BC5;
    return fit(image.width, image.height, [&](std::size_t offset, unsigned x, unsigned y) {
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

platform::RgbaImage preview_environment(assets::EnvironmentTextureAsset const& texture) {
    auto const hdr = platform::decode_radiance_hdr(texture.encoded);
    return fit(hdr.width, hdr.height, [&](std::size_t offset, unsigned, unsigned) {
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

void stage_preview_view(scene::EvaluatedWorld& world) {
    if (world.sections.empty()) {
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
    world.sun = {.direction_to_light = {.35F, .8F, -.48F}, .color = {1.F, 1.F, 1.F}, .illuminance = 4.F, .shadows = false};
    for (auto& light : world.local_lights) {
        light.properties.shadows = false;
    }
}

using PreviewProduct = std::variant<platform::RgbaImage, scene::EvaluatedWorld>;

PreviewProduct preview_native(assets::AssetDatabase const& database, assets::AssetId id) {
    auto const* record = database.find(id);
    if (record == nullptr) {
        throw std::invalid_argument("The asset is no longer available.");
    }
    if (auto const* texture = record->get<assets::Texture2DAsset>()) {
        return preview_texture(*texture);
    }
    if (auto const* environment = record->get<assets::EnvironmentTextureAsset>()) {
        return preview_environment(*environment);
    }
    scene::EvaluatedWorld world;
    if (record->kind() == assets::AssetKind::Material || record->kind() == assets::AssetKind::MaterialInstance) {
        XMFLOAT4X4 transform{};
        XMStoreFloat4x4(&transform, XMMatrixIdentity());
        auto const mesh = material_sphere();
        world.bounds = {.min = mesh->min, .max = mesh->max};
        world.sections.push_back({.mesh = mesh,
                                  .transform = transform,
                                  .material = database.resolve_material(id),
                                  .bounds = world.bounds,
                                  .id = 1U,
                                  .authored_outward_normals = true,
                                  .casts_shadows = false});
    } else {
        scene::LevelDocument document;
        if (auto const* composition = record->get<assets::CompositionAsset>()) {
            static_cast<void>(scene::instantiate_composition(document, *composition, database));
        } else {
            static_cast<void>(scene::place_mesh(document, id, record->name, {}));
        }
        world = scene::evaluate_world(document, database);
    }
    stage_preview_view(world);
    return world;
}

ComPtr<ID3D12Resource> preview_texture_target(graphics::Device& device) {
    return graphics::create_texture_2d(device.native(), extent, extent, preview_format, D3D12_RESOURCE_FLAG_NONE,
                                       D3D12_RESOURCE_STATE_COPY_DEST, nullptr, L"Asset preview");
}

ComPtr<ID3D12Resource> upload(graphics::Device& device, ID3D12GraphicsCommandList& list, platform::RgbaImage const& image) {
    auto const                  staging = device.upload(std::as_bytes(std::span(image.pixels)));
    auto                        texture = preview_texture_target(device);
    D3D12_TEXTURE_COPY_LOCATION input{};
    input.pResource = staging.Get();
    input.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    input.PlacedFootprint.Footprint = {.Format = preview_format, .Width = extent, .Height = extent, .Depth = 1U, .RowPitch = pitch};
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = texture.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list.CopyTextureRegion(&destination, 0U, 0U, 0U, &input, nullptr);
    graphics::Device::transition(list, *texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    ID3D12Resource* keep[]{staging.Get(), texture.Get()};
    device.retain_upload_targets(keep);
    return texture;
}
} // namespace

AssetThumbnails::AssetThumbnails(std::filesystem::path assets) : assets_(std::move(assets)) {}
AssetThumbnails::~AssetThumbnails() = default;

void AssetThumbnails::set_database(std::shared_ptr<assets::AssetDatabase const> database) {
    if (database_ == database) {
        return;
    }
    std::erase_if(entries_, [&](auto const& entry) {
        return std::ranges::any_of(entry.second.dependencies, [&](auto const id) {
            auto const* previous = database_->find(id);
            auto const* current = database->find(id);
            return previous != nullptr && current != nullptr ? !previous->shares_payload(*current) : previous != current;
        });
    });
    database_ = std::move(database);
}

AssetPreviewStatus AssetThumbnails::status(assets::AssetId id) const {
    auto const iterator = entries_.find(id);
    if (iterator != entries_.end()) {
        auto const& entry = iterator->second;
        if (!entry.diagnostic.empty()) {
            return {AssetPreviewState::Unavailable, entry.diagnostic};
        }
        if (entry.texture != nullptr) {
            return {AssetPreviewState::Ready, {}};
        }
    }
    return {AssetPreviewState::Loading, {}};
}

bool AssetThumbnails::pending() const { return pending_ || prepared_ || draw_ || changed_; }

AssetThumbnails::Entry* AssetThumbnails::find(Request request) {
    auto const found = entries_.find(request.id);
    return found != entries_.end() && found->second.ticket == request.ticket ? &found->second : nullptr;
}

void AssetThumbnails::fail(Request request, std::string diagnostic) {
    if (auto* entry = find(request)) {
        core::log_format(core::LogLevel::Warning, "preview", "{}: {}", assets::asset_id_string(request.id), diagnostic);
        entry->diagnostic = std::move(diagnostic);
        changed_ = true;
    }
}

bool AssetThumbnails::prepare(graphics::Device& device, renderer::Renderer const& viewport) {
    if (pending_ && pending_->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto pending = std::move(*pending_);
        pending_.reset();
        if (auto* entry = find(pending.request)) {
            try {
                auto product = pending.result.get();
                if (auto* pixels = std::get_if<platform::RgbaImage>(&product)) {
                    entry->pixels = std::move(*pixels);
                    changed_ = true;
                } else {
                    prepared_.emplace(Prepared{.request = pending.request, .world = std::get<scene::EvaluatedWorld>(std::move(product))});
                }
            } catch (std::exception const& error) {
                fail(pending.request, error.what());
            }
        }
    }
    if (prepared_ && device.submission_complete(device.last_submission())) {
        auto prepared = std::move(*prepared_);
        prepared_.reset();
        if (find(prepared.request) != nullptr) {
            try {
                if (renderer_ == nullptr) {
                    renderer_ = std::make_unique<renderer::Renderer>(device, assets_);
                    renderer_->resize(extent, extent);
                }
                auto const camera = prepared.world.camera;
                static_cast<void>(renderer_->set_world(std::move(prepared.world), false, &viewport));
                draw_.emplace(Draw{.request = prepared.request, .camera = camera});
                changed_ = true;
            } catch (std::exception const& error) {
                fail(prepared.request, error.what());
            }
        }
    }
    return std::exchange(changed_, false);
}

void AssetThumbnails::clear() {
    entries_.clear();
    prepared_.reset();
    draw_.reset();
    renderer_.reset();
    database_.reset();
    changed_ = true;
}

void AssetThumbnails::start(assets::AssetId id) {
    if (entries_.size() >= cache_capacity) {
        auto const oldest = std::ranges::min_element(entries_, {}, [](auto const& item) { return item.second.used; });
        if (oldest->second.used == frame_) {
            return;
        }
        static_cast<void>(entries_.erase(oldest));
    }
    auto const ticket = next_ticket_++;
    auto const request = Request{.id = id, .ticket = ticket};
    auto&      entry = entries_[id];
    entry.ticket = ticket;
    entry.used = frame_;
    try {
        entry.dependencies.push_back(id);
        entry.dependencies = dependencies(*database_, id);
        pending_.emplace(Pending{.request = request, .result = std::async(std::launch::async, [database = database_, id] {
                                                         return preview_native(*database, id);
                                                     })});
    } catch (std::exception const& error) {
        fail(request, error.what());
    }
}

void AssetThumbnails::render(graphics::Device& device, ID3D12GraphicsCommandList& list) {
    if (!draw_) {
        return;
    }
    auto const draw = std::exchange(draw_, {}).value();
    auto*      entry = find(draw.request);
    if (entry == nullptr) {
        return;
    }
    auto texture = preview_texture_target(device);
    renderer_->record(draw.camera, {.ambient_occlusion = false, .gpu_frustum_culling = false});
    auto const display = renderer_->preview_texture();
    if (display.resource == nullptr) {
        fail(draw.request, "The renderer did not produce a preview image.");
        return;
    }
    list.CopyResource(texture.Get(), display.resource);
    graphics::Device::transition(list, *texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    ID3D12Resource* keep[]{texture.Get(), display.resource};
    device.retain_upload_targets(keep);
    entry->texture = std::move(texture);
    changed_ = true;
}

void AssetThumbnails::append(graphics::Device& device, ID3D12GraphicsCommandList& list, ui::DrawList const& draw,
                             Workspace const& workspace, std::vector<ui::ImageBinding>& images) {
    render(device, list);
    ++frame_;
    assets::AssetId missing{};
    for (auto const& item : draw.commands()) {
        if (item.type != ui::DrawType::Image || std::ranges::find(images, item.texture, &ui::ImageBinding::id) != images.end()) {
            continue;
        }
        auto const id = workspace.native_asset_for_thumbnail(item.texture);
        if (!id) {
            continue;
        }
        auto const found = entries_.find(id);
        if (found == entries_.end()) {
            if (!missing) {
                missing = id;
            }
            continue;
        }
        auto& entry = found->second;
        entry.used = frame_;
        if (entry.pixels) {
            entry.texture = upload(device, list, *entry.pixels);
            entry.pixels.reset();
            changed_ = true;
        }
        if (entry.texture != nullptr) {
            images.push_back({.id = item.texture, .resource = entry.texture.Get(), .format = preview_format});
        }
    }
    if (missing && database_ && !pending_ && !prepared_ && !draw_) {
        start(missing);
    }
}
} // namespace tajs::editor
