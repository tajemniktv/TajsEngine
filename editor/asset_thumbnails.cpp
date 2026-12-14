#include "engine/core/tasks.h"
//--------------------------------------------------------------------------------------------------
// Copyright (c) Grzegorz Kaczmarski (TajemnikTV) 2026 - 2026. All rights reserved.                -
//                                                                                                 -
//--------------------------------------------------------------------------------------------------

#include "engine/core/diagnostics/diagnostics.h"

#include "editor/asset_thumbnails.h"
#include "editor/asset_preview_source.h"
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

ComPtr<ID3D12Resource> preview_texture_target(graphics::Device& device) {
    return graphics::create_texture_2d(device.native(), extent, extent, preview_format, D3D12_RESOURCE_FLAG_NONE,
                                       D3D12_RESOURCE_STATE_COPY_DEST, nullptr, L"Asset preview", graphics::MemorySubsystem::UserInterface);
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

AssetThumbnails::AssetThumbnails(std::filesystem::path assets, std::shared_ptr<renderer::RenderResources> resources)
    : resources_(std::move(resources)), assets_(std::move(assets)) {}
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

bool AssetThumbnails::prepare(graphics::Device& device, scene::DescriptorBinding const descriptor_binding) {
    TAJS_PROFILE_SCOPE_CATEGORY("Thumbnail preparation", diagnostics::Category::Asset);
    if (descriptor_binding_ != descriptor_binding) {
        // In-flight UI can still reference image-only entries with no renderer.
        device.wait_idle();
        entries_.clear();
        prepared_.reset();
        draw_.reset();
        renderer_.reset();
        descriptor_binding_ = descriptor_binding;
        changed_ = true;
    }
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
                    prepared_.emplace(
                        Prepared{.request = pending.request, .world = std::get<scene::RenderWorldSnapshot>(std::move(product))});
                }
            } catch (std::exception const& error) {
                fail(pending.request, error.what());
            }
        }
    }
    if (!draw_ && prepared_ && device.submission_complete(device.last_submission())) {
        auto prepared = std::move(*prepared_);
        prepared_.reset();
        if (find(prepared.request) != nullptr) {
            try {
                if (renderer_ == nullptr) {
                    renderer_ = std::make_unique<renderer::Renderer>(device, assets_, resources_, descriptor_binding_);
                    renderer_->resize(extent, extent);
                }
                renderer_->retry_pipelines();
                auto const camera = prepared.world.camera;
                static_cast<void>(renderer_->set_world(std::move(prepared.world), false));
                draw_.emplace(Draw{.request = prepared.request, .camera = camera});
                changed_ = true;
            } catch (std::exception const& error) {
                fail(prepared.request, error.what());
            }
        }
    }
    if (draw_ && !draw_->pipelines_ready) {
        auto const preparation = renderer_->poll_pipelines(
            draw_->camera, {.ambient_occlusion = false, .gpu_frustum_culling = false, .descriptor_binding = descriptor_binding_});
        if (preparation.state == renderer::PipelinePreparation::State::Failed) {
            fail(draw_->request, std::string(preparation.detail));
            draw_.reset();
        } else if (preparation.state == renderer::PipelinePreparation::State::Ready) {
            draw_->pipelines_ready = true;
            changed_ = true;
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
    TAJS_PROFILE_SCOPE_CATEGORY("Thumbnail request", diagnostics::Category::Asset);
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
        entry.dependencies = asset_preview_dependencies(*database_, id);
        pending_.emplace(Pending{.request = request, .result = core::async(core::Priority::Background, [database = database_, id] {
                                                         return build_asset_preview(*database, id, extent, true);
                                                     })});
    } catch (std::exception const& error) {
        fail(request, error.what());
    }
}

void AssetThumbnails::render(graphics::Device& device, ID3D12GraphicsCommandList& list) {
    TAJS_PROFILE_SCOPE_CATEGORY("Thumbnail rendering", diagnostics::Category::Render);
    if (!draw_ || !draw_->pipelines_ready) {
        return;
    }
    auto const draw = std::exchange(draw_, {}).value();
    auto*      entry = find(draw.request);
    if (entry == nullptr) {
        return;
    }
    auto texture = preview_texture_target(device);
    renderer_->set_diagnostic_context(diagnostic_context_);
    renderer_->record(draw.camera, {.ambient_occlusion = false, .gpu_frustum_culling = false, .descriptor_binding = descriptor_binding_});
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
                             std::unordered_map<ui::TextureId, assets::AssetId> const& tokens, std::vector<ui::ImageBinding>& images) {
    render(device, list);
    ++frame_;
    assets::AssetId missing{};
    for (auto const& item : draw.commands()) {
        if (item.type != ui::DrawType::Image || std::ranges::find(images, item.texture, &ui::ImageBinding::id) != images.end()) {
            continue;
        }
        auto const token = tokens.find(item.texture);
        if (token == tokens.end())
            continue;
        auto const id = token->second;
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
