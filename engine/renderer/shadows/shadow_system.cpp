#include "engine/renderer/shadows/shadow_system.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/render_scene.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <span>

namespace tajs::renderer {
using namespace DirectX;
using namespace frame_layout;
using graphics::Device;
using graphics::create_texture_2d;

namespace {
LocalShadowRegions local_page_regions(std::uint64_t mask) {
    constexpr unsigned side = LocalShadowMaps::pages_per_axis;
    constexpr LONG     extent = LocalShadowMaps::extent;
    constexpr LONG     page = LocalShadowMaps::page_extent;
    LocalShadowRegions regions;
    while (mask) {
        if (regions.count == regions.rectangles.size()) {
            regions.rectangles[0] = {0, 0, extent, extent};
            regions.count = 1;
            break;
        }
        unsigned const first = static_cast<unsigned>(std::countr_zero(mask));
        unsigned const x = first % side, y = first / side;
        unsigned const width = std::min(side - x, static_cast<unsigned>(std::countr_one(mask >> first)));
        auto           run = ((std::uint64_t{1} << width) - 1) << first;
        unsigned       height = 0;
        do {
            ++height;
            mask &= ~run;
            run <<= side;
        } while (run && (mask & run) == run);
        regions.rectangles[regions.count++] = {static_cast<LONG>(x) * page, static_cast<LONG>(y) * page,
                                               static_cast<LONG>(x + width) * page, static_cast<LONG>(y + height) * page};
    }
    return regions;
}

CullingVolume local_volume(XMFLOAT4X4 const& matrix, LocalShadowRegions const& regions) {
    if (!regions.count)
        return culling_volume(matrix);
    // Cull against the combined extent of the actual clears, including the
    // full-slice fallback. Expand by a texel to cover raster rounding.
    auto box = regions.rectangles.front();
    for (unsigned i = 1; i < regions.count; ++i) {
        auto const& rect = regions.rectangles[i];
        box.left = std::min(box.left, rect.left);
        box.right = std::max(box.right, rect.right);
        box.top = std::min(box.top, rect.top);
        box.bottom = std::max(box.bottom, rect.bottom);
    }
    constexpr auto ndc = [](LONG pixel) { return static_cast<float>(pixel) * (2.F / LocalShadowMaps::extent) - 1.F; };
    return culling_volume(matrix, ndc(box.left - 1), ndc(box.right + 1), -ndc(box.bottom + 1), -ndc(box.top - 1));
}
} // namespace

ShadowSystem::ShadowSystem(Device& graphics, graphics::DescriptorHeap const& dsvs, graphics::DescriptorHeap const& srvs)
    : dsvs_(dsvs), local_shadows_(graphics), cascades_(graphics, srvs), layer_budget_(LocalShadowMaps::layer_budget(graphics)) {
    auto&                       device = graphics.native();
    constexpr D3D12_CLEAR_VALUE clear{.Format = depth_format, .DepthStencil = {.Depth = 1.0F, .Stencil = 0U}};
    shadow_ = create_texture_2d(device, shadow_size, shadow_size, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear, L"Shadow depth / Shadow map",
                                graphics::MemorySubsystem::Shadows);
    constexpr D3D12_DEPTH_STENCIL_VIEW_DESC view{
        .Format = depth_format, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D, .Flags = D3D12_DSV_FLAG_NONE, .Texture2D = {0U}};
    device.CreateDepthStencilView(shadow_.Get(), &view, dsvs_.cpu(0U));
    shader_view(device, *shadow_.Get(), DXGI_FORMAT_R32_FLOAT, srvs.cpu(static_cast<unsigned>(Output::ShadowMap)));
    local_shadows_.write_srv(srvs.cpu(local_depth_srv));
}

void ShadowSystem::begin_frame(bool paged_local_shadows) {
    auto const count = local_shadows_.matrices().size();
    if (!paged_local_shadows) {
        dirty_pages_.clear();
    } else if (dirty_pages_.size() != count) {
        dirty_pages_.assign(count, local_ready_ ? 0 : LocalShadowMaps::all_pages);
    }
    local_page_stats_ = {.resident_pages = static_cast<unsigned>(count) * LocalShadowMaps::pages_per_slice,
                         .mask_bytes = dirty_pages_.capacity() * sizeof(std::uint64_t)};
}

void ShadowSystem::publish(scene::Bounds const& bounds, XMFLOAT3 const direction, float const clip_near, bool const casters_changed,
                           bool const local_views_changed, std::span<scene::Bounds const> changed_casters) {
    auto const  minimum = XMLoadFloat3(&bounds.min);
    auto const  maximum = XMLoadFloat3(&bounds.max);
    auto const  center = (minimum + maximum) * 0.5F;
    auto const  light = XMLoadFloat3(&direction);
    float const radius = XMVectorGetX(XMVector3Length(maximum - minimum)) * 0.5F + 6.0F * clip_near;
    auto const  up = std::abs(direction.y) > 0.98F ? XMVectorSet(0.0F, 0.0F, 1.0F, 0.0F) : XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F);
    auto const  view = XMMatrixLookAtLH(center + light * (2.0F * radius), center, up);
    auto const  projection = XMMatrixOrthographicLH(2.0F * radius, 2.0F * radius, radius * 0.9F, radius * 3.1F);
    XMFLOAT4X4  light_view_projection{};
    XMStoreFloat4x4(&light_view_projection, view * projection);
    static_assert(sizeof(XMFLOAT4X4) == 16U * sizeof(float));
    if (casters_changed ||
        !std::ranges::equal(std::as_bytes(std::span(&light_view_projection_, 1U)), std::as_bytes(std::span(&light_view_projection, 1U)))) {
        directional_ready_ = false;
        cascades_.invalidate();
    }
    if (local_views_changed || (casters_changed && (changed_casters.empty() || !tracks_local_pages()))) {
        // A changed projection, remapped atlas or unbounded edit invalidates all slices.
        local_ready_ = false;
        dirty_pages_.clear();
    } else if (casters_changed) {
        auto const matrices = local_shadows_.matrices();
        for (std::size_t index = 0; index < dirty_pages_.size(); ++index) {
            auto& mask = dirty_pages_[index];
            for (auto const& caster : changed_casters) {
                mask |= LocalShadowMaps::caster_pages(matrices[index], caster);
                if (mask == LocalShadowMaps::all_pages) {
                    break;
                }
            }
            local_ready_ = local_ready_ && mask == 0;
        }
    }
    light_view_projection_ = light_view_projection;
    bounds_ = bounds;
    XMStoreFloat4(&direction_to_light_, light);
}

void ShadowSystem::prepare_view(scene::Camera const& camera, float aspect) {
    cascades_.prepare(camera, aspect, bounds_, {direction_to_light_.x, direction_to_light_.y, direction_to_light_.z});
}

std::span<CullingVolume const> ShadowSystem::prepare_updates(bool directional, bool local) {
    volumes_.clear();
    local_updates_.clear();
    if (directional) {
        if (!directional_ready_)
            volumes_.push_back(culling_volume(light_view_projection_));
        cascades_.append_dirty_views(volumes_);
    }
    if (local) {
        auto const matrices = local_shadows_.matrices();
        for (unsigned index = 0; index < matrices.size(); ++index) {
            auto const mask = tracks_local_pages() ? dirty_pages_[index] : LocalShadowMaps::all_pages;
            if (mask == 0)
                continue;
            auto const regions = mask == LocalShadowMaps::all_pages ? LocalShadowRegions{} : local_page_regions(mask);
            local_updates_.push_back({index, static_cast<unsigned>(volumes_.size()), regions});
            volumes_.push_back(local_volume(matrices[index], regions));
        }
    }
    return volumes_;
}

void ShadowSystem::finish_frame(bool const directional, bool const local) {
    directional_ready_ = directional_ready_ || directional;
    if (directional) {
        cascades_.finish_update();
    }
    if (local) {
        local_ready_ = true;
        std::ranges::fill(dirty_pages_, 0);
    }
}

void ShadowSystem::record_directional(ID3D12GraphicsCommandList& list, RenderScene const& scene, ID3D12PipelineState& pipeline,
                                      ID3D12PipelineState& cascade_pipeline) const {
    if (!directional_ready_) {
        Device::transition(list, *shadow_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        viewport(list, shadow_size, shadow_size);
        auto const depth = dsvs_.cpu(0U);
        list.OMSetRenderTargets(0U, nullptr, FALSE, &depth);
        list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0U, 0U, nullptr);
        list.SetPipelineState(&pipeline);
        scene.draw_shadows(list, 0U);
        Device::transition(list, *shadow_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    cascades_.record(list, scene, cascade_pipeline);
}

void ShadowSystem::record_local(ID3D12GraphicsCommandList& list, RenderScene const& scene, ID3D12PipelineState& pipeline) {
    local_shadows_.begin_depth(list);
    viewport(list, LocalShadowMaps::extent, LocalShadowMaps::extent);
    list.SetPipelineState(&pipeline);
    auto const matrices = local_shadows_.matrices();
    for (auto const& update : local_updates_) {
        auto const  index = update.slice;
        auto const& regions = update.regions;
        auto const  depth = local_shadows_.dsv(index);
        list.OMSetRenderTargets(0U, nullptr, FALSE, &depth);
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, &matrices[index], 0U);
        if (!regions.count) {
            if (tracks_local_pages()) {
                viewport(list, LocalShadowMaps::extent, LocalShadowMaps::extent);
            }
            list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0U, 0U, nullptr);
            scene.draw_shadows(list, update.view);
            ++local_page_stats_.draw_regions;
            local_page_stats_.updated_pages += LocalShadowMaps::pages_per_slice;
            continue;
        }
        list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0U, regions.count, regions.rectangles.data());
        for (unsigned region = 0; region < regions.count; ++region) {
            auto const& rect = regions.rectangles[region];
            list.RSSetScissorRects(1, &rect);
            scene.draw_shadows(list, update.view);
            ++local_page_stats_.draw_regions;
            local_page_stats_.updated_pages += static_cast<unsigned>((rect.right - rect.left) * (rect.bottom - rect.top)) /
                                               (LocalShadowMaps::page_extent * LocalShadowMaps::page_extent);
        }
    }
    local_shadows_.end_depth(list);
}
} // namespace tajs::renderer
