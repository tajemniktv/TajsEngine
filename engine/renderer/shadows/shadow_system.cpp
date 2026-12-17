#include "engine/renderer/shadows/shadow_system.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/diagnostics/gpu_detail.h"
#include "engine/renderer/diagnostics/geometry_queries.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/render_scene.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <format>
#include <ranges>
#include <span>
#include <stdexcept>
#include <tuple>

namespace tajs::renderer {
using namespace DirectX;
using namespace frame_layout;
using graphics::Device;
using graphics::create_texture_2d;

namespace {
std::optional<D3D12_RECT> local_page_region(std::uint64_t mask) {
    constexpr unsigned side = LocalShadowMaps::pages_per_axis;
    constexpr LONG     extent = LocalShadowMaps::extent;
    constexpr LONG     page = LocalShadowMaps::page_extent;
    // One conservative rectangle uses the same caster list that culling
    // already produced for the union. Clear every pixel we will redraw.
    if (!mask)
        return {};
    D3D12_RECT box{extent, extent, 0, 0};
    while (mask) {
        auto const bit = static_cast<unsigned>(std::countr_zero(mask));
        auto const left = static_cast<LONG>(bit % side) * page;
        auto const top = static_cast<LONG>(bit / side) * page;
        box.left = std::min(box.left, left);
        box.top = std::min(box.top, top);
        box.right = std::max(box.right, left + page);
        box.bottom = std::max(box.bottom, top + page);
        mask &= mask - 1;
    }
    return box;
}

CullingVolume local_volume(XMFLOAT4X4 const& matrix, std::optional<D3D12_RECT> const& region) {
    auto volume = shadow_volume(matrix, LocalShadowMaps::extent);
    if (!region)
        return volume;
    auto const&    box = *region;
    constexpr auto ndc = [](LONG pixel) { return static_cast<float>(pixel) * (2.F / LocalShadowMaps::extent) - 1.F; };
    volume.planes = culling_volume(matrix, ndc(box.left - 1), ndc(box.right + 1), -ndc(box.bottom + 1), -ndc(box.top - 1)).planes;
    return volume;
}
} // namespace

void LocalShadowScheduler::prepare(std::span<LocalShadowOwner const> owners, std::span<std::uint64_t const> masks, unsigned directional,
                                   unsigned budget, bool deferred_view_rays, LocalShadowPageStats& stats) {
    if (owners.size() > LocalShadowMaps::max_layers || (!masks.empty() && masks.size() != owners.size())) {
        throw std::invalid_argument("Local shadow owners and dirty masks must match the atlas layout.");
    }
    // Anonymous preview lights have no persistent ID. Their slot breaks ties,
    // but an authored light's waiting time follows the entity through a repack.
    auto const identity = [](LocalShadowRequest const& request) {
        return std::tuple{request.light, request.face, request.light ? 0U : request.slice};
    };
    coverage_ = {};
    requests_.clear();
    requests_.reserve(owners.size());
    for (unsigned slice = 0; slice < owners.size(); ++slice) {
        auto const mask = masks.empty() ? LocalShadowMaps::all_pages : masks[slice];
        if (!mask) {
            continue;
        }
        LocalShadowRequest request{owners[slice].light, owners[slice].face, slice, mask};
        auto const         previous = std::ranges::lower_bound(waiting_, identity(request), {}, identity);
        if (previous != waiting_.end() && identity(*previous) == identity(request)) {
            request.deferred_frames = previous->deferred_frames;
        }
        requests_.push_back(request);
    }
    stats.directional_views = directional;
    stats.requested_views = static_cast<unsigned>(requests_.size());
    // Directional coverage cannot be deferred. Always reserve at least one
    // local projection to prevent a moving camera from starving local lights.
    auto const allowance = !budget ? stats.requested_views : budget > directional ? budget - directional : 1U;
    stats.selected_views = std::min(stats.requested_views, allowance);
    stats.deferred_views = stats.requested_views - stats.selected_views;
    stats.ray_views = deferred_view_rays ? std::min(max_ray_views, stats.deferred_views) : 0U;
    stats.missing_views = stats.deferred_views - stats.ray_views;
    auto const total = directional + stats.selected_views;
    stats.over_budget_views = budget && total > budget ? total - budget : 0U;
    stats.max_deferred_frames = 0;
    if (!stats.deferred_views) {
        return;
    }
    waiting_.reserve(stats.deferred_views);
    std::ranges::sort(requests_, [&](auto const& left, auto const& right) {
        if (left.deferred_frames != right.deferred_frames) {
            return left.deferred_frames > right.deferred_frames;
        }
        return std::tie(left.light, left.face, left.slice) < std::tie(right.light, right.face, right.slice);
    });
    for (unsigned i = stats.selected_views; i < stats.requested_views; ++i) {
        auto& request = requests_[i];
        ++request.deferred_frames;
        stats.max_deferred_frames = std::max(stats.max_deferred_frames, request.deferred_frames);
        unsigned const word = request.slice / 32U;
        auto const     bit = 1U << (request.slice % 32U);
        coverage_.deferred[word] |= bit;
        if (i - stats.selected_views < stats.ray_views) {
            request.source = LocalShadowSource::Ray;
        } else {
            request.source = LocalShadowSource::Missing;
            coverage_.missing[word] |= bit;
        }
    }
}

void LocalShadowScheduler::finish() {
    waiting_.clear();
    for (auto const& request : requests_) {
        if (request.source != LocalShadowSource::Updated) {
            waiting_.push_back(request);
        }
    }
    std::ranges::sort(waiting_, [](auto const& left, auto const& right) {
        return std::tie(left.light, left.face, left.slice) < std::tie(right.light, right.face, right.slice);
    });
}

ShadowSystem::ShadowSystem(Device& graphics, graphics::DescriptorHeap const& dsvs, graphics::DescriptorHeap const& srvs)
    : graphics_(graphics), dsvs_(dsvs), srvs_(srvs), local_shadows_(graphics), cascades_(graphics, srvs),
      layer_budget_(LocalShadowMaps::layer_budget(graphics)) {
    constexpr D3D12_SHADER_RESOURCE_VIEW_DESC empty{
        .Format = DXGI_FORMAT_R32_FLOAT,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1, .PlaneSlice = 0, .ResourceMinLODClamp = 0}};
    graphics.native().CreateShaderResourceView(nullptr, &empty, srvs.cpu(static_cast<unsigned>(Output::ShadowMap)));
    local_shadows_.write_srv(srvs.cpu(local_depth_srv));
    local_owners_.reserve(layer_budget_);
}

void ShadowSystem::begin_frame(bool paged_local_shadows, bool uses_local_maps) {
    if (interrupted_->exchange(false)) {
        directional_ready_ = local_ready_ = false;
        dirty_pages_.clear();
        cascades_.invalidate();
        cascades_.invalidate_pages();
    }
    cascades_.begin_frame();
    auto const count = local_shadows_.matrices().size();
    // A ray-only or debug pass has no opinion on map residency. Preserve
    // pending slices so the next map consumer continues the same update.
    if (uses_local_maps) {
        if (!local_shadows_.layers()) {
            local_shadows_.prepare();
            local_shadows_.write_srv(srvs_.cpu(local_depth_srv));
        }
        if (!paged_local_shadows && !animated_) {
            dirty_pages_.clear();
        } else if (dirty_pages_.size() != count) {
            dirty_pages_.assign(count, local_ready_ ? 0 : LocalShadowMaps::all_pages);
        }
        // Even without paging, animation can leave entire cube faces and
        // spot projections untouched. Refresh affected slices in full.
        if (!paged_local_shadows && animated_) {
            for (auto& mask : dirty_pages_)
                if (mask)
                    mask = LocalShadowMaps::all_pages;
        }
    }
    local_page_stats_ = {.resident_pages = local_shadows_.layers() * LocalShadowMaps::pages_per_slice,
                         .mask_bytes = dirty_pages_.capacity() * sizeof(std::uint64_t)};
}

void ShadowSystem::publish(scene::Bounds const& bounds, XMFLOAT3 const direction, float const clip_near, bool const casters_changed,
                           bool const local_views_changed, std::span<scene::Bounds const> changed_casters,
                           std::span<AnalyticLight const> lights, std::span<scene::EvaluatedLight const> sources, bool animated) {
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
    // RenderScene rotates the first directional light to slot zero (or adds
    // a synthetic one). Every other light remains in authored order. Walk
    // backwards so each allocated slice range ends at the next allocation.
    auto const sun = std::ranges::find(sources, scene::LightKind::Directional, &scene::EvaluatedLight::kind);
    auto const sun_id = sun == sources.end() ? 0 : sun->entity;
    if (sun_id_ != sun_id) {
        cascades_.invalidate_pages();
    } else if (casters_changed) {
        cascades_.invalidate_pages(changed_casters);
    }
    sun_id_ = sun_id;
    sun_enabled_ = sun != sources.end() && sun->properties.shadows;
    auto     cursor = lights.size();
    unsigned end = static_cast<unsigned>(local_shadows_.matrices().size());
    bool     remapped = local_owners_.size() != end;
    local_owners_.resize(end);
    for (auto it = sources.end(); it != sources.begin();) {
        if (--it == sun) {
            continue;
        }
        auto const first = lights[--cursor].shadow_slice;
        if (first == no_local_shadow_slice) {
            continue;
        }
        for (auto slice = first; slice < end; ++slice) {
            LocalShadowOwner const owner{it->entity, slice - first};
            remapped |= local_owners_[slice] != owner;
            local_owners_[slice] = owner;
        }
        end = first;
    }
    auto const matrices = local_shadows_.matrices();
    bool const compare_projections =
        animated && animated_ && animated_projections_.size() == matrices.size() && dirty_pages_.size() == matrices.size();
    if (remapped || (local_views_changed && !compare_projections) ||
        (casters_changed && (changed_casters.empty() || !tracks_local_pages()))) {
        // A changed projection, remapped atlas or unbounded edit invalidates all slices.
        local_ready_ = false;
        dirty_pages_.clear();
    } else if (casters_changed || local_views_changed) {
        for (std::size_t index = 0; index < dirty_pages_.size(); ++index) {
            auto& mask = dirty_pages_[index];
            if (local_views_changed && !std::ranges::equal(std::as_bytes(matrices.subspan(index, 1)),
                                                           std::as_bytes(std::span(animated_projections_).subspan(index, 1)))) {
                mask = LocalShadowMaps::all_pages;
            }
            for (auto const& caster : changed_casters) {
                mask |= LocalShadowMaps::caster_pages(matrices[index], caster);
                if (mask == LocalShadowMaps::all_pages) {
                    break;
                }
            }
            local_ready_ = local_ready_ && mask == 0;
        }
    }
    if (animated && (!animated_ || local_views_changed || remapped))
        animated_projections_.assign(matrices.begin(), matrices.end());
    animated_ = animated;
    light_view_projection_ = light_view_projection;
    bounds_ = bounds;
    XMStoreFloat4(&direction_to_light_, light);
}

void ShadowSystem::prepare_view(scene::Camera const& camera, float aspect, RenderScene const& scene, bool detail, unsigned budget,
                                bool local) {
    if (!shadow_) {
        auto&                       device = graphics_.native();
        constexpr D3D12_CLEAR_VALUE clear{.Format = depth_format, .DepthStencil = {.Depth = 1.0F, .Stencil = 0U}};
        shadow_ = create_texture_2d(device, shadow_size, shadow_size, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear, L"Shadow depth / Shadow map",
                                    graphics::MemorySubsystem::Shadows);
        constexpr D3D12_DEPTH_STENCIL_VIEW_DESC view{
            .Format = depth_format, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D, .Flags = D3D12_DSV_FLAG_NONE, .Texture2D = {0U}};
        device.CreateDepthStencilView(shadow_.Get(), &view, dsvs_.cpu(0U));
        shader_view(device, *shadow_.Get(), DXGI_FORMAT_R32_FLOAT, srvs_.cpu(static_cast<unsigned>(Output::ShadowMap)));
    }
    // A detail page can always fall back to its cascade. A deferred local
    // slice instead forces shadow rays at every receiver or loses coverage.
    // Charge all dirty local projections before optional directional detail.
    unsigned reserved = directional_ready_ ? 0U : 1U;
    if (local && detail && budget) {
        reserved += dirty_pages_.empty() ? static_cast<unsigned>(local_owners_.size())
                                         : static_cast<unsigned>(std::ranges::count_if(dirty_pages_, [](auto mask) { return mask != 0; }));
    }
    cascades_.prepare(camera, aspect, bounds_, {direction_to_light_.x, direction_to_light_.y, direction_to_light_.z}, scene,
                      detail && sun_enabled_, budget, reserved);
}

std::span<CullingVolume const> ShadowSystem::prepare_updates(bool directional, bool local, unsigned budget, bool deferred_view_rays) {
    volumes_.clear();
    local_updates_.clear();
    if (directional) {
        if (!directional_ready_)
            volumes_.push_back(shadow_volume(light_view_projection_, shadow_size));
        cascades_.append_dirty_views(volumes_);
    }
    auto const owners = local ? std::span<LocalShadowOwner const>(local_owners_) : std::span<LocalShadowOwner const>{};
    auto const masks = local ? std::span<std::uint64_t const>(dirty_pages_) : std::span<std::uint64_t const>{};
    scheduler_.prepare(owners, masks, static_cast<unsigned>(volumes_.size()), budget, deferred_view_rays, local_page_stats_);
    if (local) {
        auto const matrices = local_shadows_.matrices();
        for (auto const& request : scheduler_.requests().first(local_page_stats_.selected_views)) {
            auto const index = request.slice;
            auto const mask = request.page_mask;
            auto const regions = mask == LocalShadowMaps::all_pages ? std::nullopt : local_page_region(mask);
            local_updates_.push_back({index, static_cast<unsigned>(volumes_.size()), regions});
            volumes_.push_back(local_volume(matrices[index], regions));
        }
    }
    // Queue order allows a later recording to reuse an earlier submitted
    // update. Revoke speculative cache state on cancellation or loss, even
    // if the renderer owner has already gone away.
    if (!volumes_.empty()) {
        graphics_.observe_recording([interrupted = interrupted_](auto const& submission) {
            if (!submission.complete() || submission.error != graphics::SubmissionError::None) {
                interrupted->store(true);
            }
        });
    }
    return volumes_;
}

void ShadowSystem::resolve_local_cuts(unsigned indirect_views) {
    if (local_updates_.empty())
        return;
    auto const matrices = local_shadows_.matrices();
    indirect_slices_.resize(matrices.size());
    for (auto& update : local_updates_) {
        update.indirect = update.view < indirect_views;
        // A direct fallback uses exact geometry. A scissored redraw cannot
        // change the cut for the rest of the cached slice. Expand both
        // the clear and the culling volume before recording either pass.
        if (update.region && indirect_slices_[update.slice] != update.indirect) {
            update.region.reset();
            volumes_[update.view] = local_volume(matrices[update.slice], std::nullopt);
        }
    }
}

void ShadowSystem::finish_frame(bool const directional, bool const local) {
    directional_ready_ = directional_ready_ || directional;
    if (directional) {
        cascades_.finish_update();
    }
    if (local) {
        local_ready_ = !local_page_stats_.deferred_views;
        for (auto const& update : local_updates_)
            indirect_slices_[update.slice] = update.indirect;
        if (tracks_local_pages()) {
            for (auto const& update : local_updates_) {
                dirty_pages_[update.slice] = 0;
            }
        }
        scheduler_.finish();
    }
}

void ShadowSystem::record_directional(ID3D12GraphicsCommandList& list, RenderScene const& scene, ID3D12PipelineState& pipeline,
                                      ID3D12PipelineState& cascade_pipeline, GeometryQueries* queries) const {
    if (!directional_ready_) {
        auto const scope = gpu_detail(list, "Sun base map");
        Device::transition(list, *shadow_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        viewport(list, shadow_size, shadow_size);
        auto const depth = dsvs_.cpu(0U);
        list.OMSetRenderTargets(0U, nullptr, FALSE, &depth);
        list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0U, 0U, nullptr);
        list.SetPipelineState(&pipeline);
        GeometryQueryScope query(queries, list, Stage::Shadow, [] { return "Sun base map"; });
        scene.draw_shadows(list, 0U);
        Device::transition(list, *shadow_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    cascades_.record(list, scene, cascade_pipeline, queries);
}

void ShadowSystem::record_local(ID3D12GraphicsCommandList& list, RenderScene const& scene, ID3D12PipelineState& pipeline,
                                GeometryQueries* queries) {
    local_shadows_.begin_depth(list);
    viewport(list, LocalShadowMaps::extent, LocalShadowMaps::extent);
    list.SetPipelineState(&pipeline);
    auto const matrices = local_shadows_.matrices();
    // A budget can interleave updates from different lights. Time contiguous
    // runs in scheduler order, including anonymous lights with distinct slots.
    auto const first_slice = [&](LocalUpdate const& update) { return update.slice - local_owners_[update.slice].face; };
    for (auto const run :
         local_updates_ | std::views::chunk_by([&](auto const& a, auto const& b) { return first_slice(a) == first_slice(b); })) {
        auto const light_scope = gpu_detail(list, [&] {
            auto const slice = run.front().slice;
            auto const light = local_owners_[slice].light;
            return light ? std::format("Light {} from slice {}", light, slice) : std::format("Preview light from slice {}", slice);
        });
        for (auto const& update : run) {
            auto const         index = update.slice;
            auto const         projection_scope = gpu_detail(list, [&] {
                constexpr std::array faces{"+X", "-X", "+Y", "-Y", "+Z", "-Z"};
                auto const           face = local_owners_[index].face;
                bool const           cube = face || (index + 1U < local_owners_.size() && local_owners_[index + 1U].face == 1U);
                return cube ? std::format("Face {} (slice {})", faces.at(face), index) : std::format("Projection {}", index);
            });
            GeometryQueryScope query(queries, list, Stage::LocalShadows, [&] {
                return std::format("Light {} slice {} face {}", local_owners_[index].light, index, local_owners_[index].face);
            });
            auto const&        region = update.region;
            auto const         depth = local_shadows_.dsv(index);
            list.OMSetRenderTargets(0U, nullptr, FALSE, &depth);
            list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, &matrices[index], 0U);
            if (!region) {
                if (tracks_local_pages()) {
                    viewport(list, LocalShadowMaps::extent, LocalShadowMaps::extent);
                }
                list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0U, 0U, nullptr);
                scene.draw_shadows(list, update.view);
                ++local_page_stats_.draw_regions;
                local_page_stats_.updated_pages += LocalShadowMaps::pages_per_slice;
                continue;
            }
            list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0U, 1U, &*region);
            {
                auto const& rect = *region;
                auto const  region_scope = gpu_detail(list, [&] {
                    constexpr LONG page = LocalShadowMaps::page_extent;
                    return std::format("Pages ({}, {}) {}x{}", rect.left / page, rect.top / page, (rect.right - rect.left) / page,
                                       (rect.bottom - rect.top) / page);
                });
                list.RSSetScissorRects(1, &rect);
                scene.draw_shadows(list, update.view);
                ++local_page_stats_.draw_regions;
                local_page_stats_.updated_pages += static_cast<unsigned>((rect.right - rect.left) * (rect.bottom - rect.top)) /
                                                   (LocalShadowMaps::page_extent * LocalShadowMaps::page_extent);
            }
        }
    }
    local_shadows_.end_depth(list);
}
} // namespace tajs::renderer
