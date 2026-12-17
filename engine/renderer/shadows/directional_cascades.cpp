#include "engine/renderer/shadows/directional_cascades.h"

#include "engine/graphics/resources/resource.h"
#include "engine/graphics/memory/admission.h"
#include "engine/renderer/diagnostics/gpu_detail.h"
#include "engine/renderer/diagnostics/geometry_queries.h"
#include "engine/renderer/shadows/local_shadow_maps.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/render_scene.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <span>
#include <stdexcept>
#include <utility>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using namespace frame_layout;
using graphics::check;
using graphics::Device;
constexpr auto readable = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

bool finite(XMFLOAT3 value) { return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z); }
}

DirectionalCascadePlan plan_directional_cascades(scene::Camera const& camera, float aspect, scene::Bounds const& bounds,
                                                 XMFLOAT3 direction) {
    scene::validate_camera_clip(camera);
    if (!std::isfinite(aspect) || aspect <= 0.0F || !finite(camera.position) || !std::isfinite(camera.yaw) ||
        !std::isfinite(camera.pitch) || !std::isfinite(camera.near_distance_m) || !std::isfinite(camera.far_distance_m) ||
        (camera.far_distance_m != 0.0F && camera.far_distance_m <= camera.near_distance_m) || !std::isfinite(camera.vertical_fov_degrees) ||
        camera.vertical_fov_degrees <= 0.0F || camera.vertical_fov_degrees >= 179.0F || !finite(bounds.min) || !finite(bounds.max) ||
        bounds.min.x > bounds.max.x || bounds.min.y > bounds.max.y || bounds.min.z > bounds.max.z || !finite(direction)) {
        throw std::invalid_argument("Directional cascades require a finite camera, light, and ordered scene bounds.");
    }
    auto const length = XMVectorGetX(XMVector3Length(XMLoadFloat3(&direction)));
    if (!std::isfinite(length) || length <= 0.0F) {
        throw std::invalid_argument("Directional cascades require a nonzero light direction.");
    }
    auto const light = XMLoadFloat3(&direction) / length;
    auto const up = std::abs(XMVectorGetY(light)) > 0.98F ? XMVectorSet(0, 0, 1, 0) : XMVectorSet(0, 1, 0, 0);
    auto const light_view = XMMatrixLookToLH(XMVectorZero(), -light, up);
    float      scene_near = std::numeric_limits<float>::max();
    float      scene_far = -scene_near;
    for (unsigned corner = 0; corner < 8; ++corner) {
        auto const point = XMVectorSet((corner & 1U) ? bounds.max.x : bounds.min.x, (corner & 2U) ? bounds.max.y : bounds.min.y,
                                       (corner & 4U) ? bounds.max.z : bounds.min.z, 1.0F);
        auto const z = XMVectorGetZ(XMVector3TransformCoord(point, light_view));
        scene_near = std::min(scene_near, z);
        scene_far = std::max(scene_far, z);
    }
    auto const forward = camera.forward();
    XMFLOAT4   view_direction{};
    XMStoreFloat4(&view_direction, forward);
    view_direction.w = 1.0F / directional_cascade_extent;
    double const near_distance = camera.near_distance_m;
    double       far_distance = camera.far_distance_m;
    if (far_distance == 0.0) {
        far_distance = std::max(1.0, static_cast<double>(camera.near_distance_m) * 2.0);
        for (unsigned corner = 0; corner < 8; ++corner) {
            auto const point = XMVectorSet((corner & 1U) ? bounds.max.x : bounds.min.x, (corner & 2U) ? bounds.max.y : bounds.min.y,
                                           (corner & 4U) ? bounds.max.z : bounds.min.z, 1);
            far_distance =
                std::max(far_distance, static_cast<double>(XMVectorGetX(XMVector3Dot(point - XMLoadFloat3(&camera.position), forward))));
        }
    }
    bool const orthographic = camera.projection_kind == scene::CameraProjection::Orthographic;
    aspect = camera.aspect_ratio > 0.0F ? camera.aspect_ratio : aspect;
    double const           slope = std::tan(static_cast<double>(camera.vertical_fov_degrees) * XM_PI / 360.0);
    double                 previous = near_distance;
    DirectionalCascadePlan result{};
    for (unsigned index = 0; index < result.size(); ++index) {
        double const fraction = static_cast<double>(index + 1U) / result.size();
        double const logarithmic = near_distance > 0.0 ? near_distance * std::pow(far_distance / near_distance, fraction) : 0.0;
        double const linear = near_distance + (far_distance - near_distance) * fraction;
        double const split = index + 1U == result.size() ? far_distance : orthographic ? linear : logarithmic * 0.8 + linear * 0.2;
        // Include the previous cascade's blend interval so cross-fading never samples outside its successor.
        double const begin = index == 0 ? near_distance : previous - (previous - result[index - 1U].distances.x) * 0.1;
        double const center_distance = (begin + split) * 0.5;
        double const half_depth = (split - begin) * 0.5;
        double const half_height = orthographic ? camera.orthographic_height_m * 0.5 : slope * split;
        double const half_width = orthographic ? camera.orthographic_width_m * 0.5 : half_height * aspect;
        double const radius = std::sqrt(half_depth * half_depth + half_height * half_height + half_width * half_width) *
                              directional_cascade_extent / (directional_cascade_extent - 8.0);
        auto const   center =
            XMVector3TransformCoord(XMLoadFloat3(&camera.position) + forward * static_cast<float>(center_distance), light_view);
        double const texel = radius * 2.0 / directional_cascade_extent;
        double const x = std::round(static_cast<double>(XMVectorGetX(center)) / texel) * texel;
        double const y = std::round(static_cast<double>(XMVectorGetY(center)) / texel) * texel;
        double const z = XMVectorGetZ(center);
        double const padding = std::max(texel * 4.0, near_distance * 0.1);
        double const low = std::min(static_cast<double>(scene_near), z - radius) - padding;
        double const high = std::max(static_cast<double>(scene_far), z + radius) + padding;
        auto const   projection =
            XMMatrixOrthographicOffCenterLH(static_cast<float>(x - radius), static_cast<float>(x + radius), static_cast<float>(y - radius),
                                            static_cast<float>(y + radius), static_cast<float>(low), static_cast<float>(high));
        auto& cascade = result[index];
        XMStoreFloat4x4(&cascade.view_projection, light_view * projection);
        cascade.distances = {static_cast<float>(previous), static_cast<float>(split), static_cast<float>(texel),
                             static_cast<float>(high - low)};
        cascade.view = view_direction;
        for (auto const value : std::bit_cast<std::array<float, 16>>(cascade.view_projection)) {
            if (!std::isfinite(value)) {
                throw std::invalid_argument("Directional cascade projection exceeds the supported finite coordinate range.");
            }
        }
        previous = split;
    }
    return result;
}

bool retain_directional_coverage(DirectionalCascadePlan& next, unsigned index, DirectionalCascade const& cached,
                                 scene::Camera const& camera, float aspect) {
    auto& slice = next.at(index);
    if (slice.distances.z != cached.distances.z)
        return false;
    // Test the actual receiver frustum, including the preceding blend region,
    // against the old orthographic map. A convex slice is covered iff all
    // eight corners fit. Reserve the existing filter guard on every side.
    auto const      near_z = slice.distances.x;
    auto const      begin = index ? near_z - (near_z - next[index - 1].distances.x) * .1F : near_z;
    auto const      transform = XMMatrixInverse(nullptr, camera.view()) * XMLoadFloat4x4(&cached.view_projection);
    auto const      projection = camera.projection(aspect);
    auto const      x_scale = std::abs(XMVectorGetX(projection.r[0]));
    auto const      y_scale = std::abs(XMVectorGetY(projection.r[1]));
    constexpr float limit = 1.F - 8.F / directional_cascade_extent;
    for (float z : {begin, slice.distances.y}) {
        auto const w = camera.projection_kind == scene::CameraProjection::Perspective ? z : 1.F;
        for (float x : {-w, w}) {
            for (float y : {-w, w}) {
                XMFLOAT3 p{};
                XMStoreFloat3(&p, XMVector3TransformCoord(XMVectorSet(x / x_scale, y / y_scale, z, 1.F), transform));
                if (!(std::abs(p.x) <= limit && std::abs(p.y) <= limit && p.z >= 0.F && p.z <= 1.F))
                    return false;
            }
        }
    }
    // Camera direction and split distances are current even on a cache hit.
    slice.view_projection = cached.view_projection;
    slice.distances.w = cached.distances.w;
    return true;
}

void DirectionalPages::invalidate(std::span<scene::Bounds const> casters) {
    for (auto& page : cached_) {
        if (casters.empty() || (page.view.w > 0 && std::ranges::any_of(casters, [&](auto const& box) {
                                    return LocalShadowMaps::caster_pages(page.view_projection, box) != 0;
                                }))) {
            page = {};
        }
    }
}

void DirectionalPages::finish() {
    for (unsigned index = 0; index < active.size(); ++index) {
        if (redraw[index]) {
            cached_[index] = active[index];
        }
    }
}

void DirectionalPages::prepare(scene::Camera const& camera, float aspect, scene::Bounds const& bounds, XMFLOAT3 direction,
                               std::span<scene::EvaluatedStaticMeshSection const> receivers, bool complete, unsigned allowance) {
    active = {};
    redraw = {};
    stats = {};
    auto const light = XMVector3Normalize(XMLoadFloat3(&direction));
    auto const up = std::abs(XMVectorGetY(light)) > .98F ? XMVectorSet(0, 0, 1, 0) : XMVectorSet(0, 1, 0, 0);
    auto const view = XMMatrixLookToLH(XMVectorZero(), -light, up);
    // A stable, outward-rounded depth interval includes off-camera casters.
    // Unsupported depths or incomplete streamed coverage keep the cascades.
    float low = std::numeric_limits<float>::max(), high = -low;
    for (unsigned i = 0; i < 8; ++i) {
        auto const point = XMVectorSet(i & 1U ? bounds.max.x : bounds.min.x, i & 2U ? bounds.max.y : bounds.min.y,
                                       i & 4U ? bounds.max.z : bounds.min.z, 1);
        auto const depth = XMVectorGetZ(XMVector3TransformCoord(point, view));
        low = std::min(low, depth);
        high = std::max(high, depth);
    }
    low = std::floor((low - .05F) / 8.F) * 8.F;
    high = std::ceil((high + .05F) / 8.F) * 8.F;
    if (!complete || !(low < high && high - low <= 2048.F && std::abs(low) < 8192.F && std::abs(high) < 8192.F)) {
        invalidate();
        return;
    }
    stats.complete_depth = true;
    XMFLOAT4X4 camera_matrix{};
    XMStoreFloat4x4(&camera_matrix, camera.view() * camera.projection(aspect));
    auto const frustum = culling_volume(camera_matrix);
    auto const visible = [&](scene::Bounds const& box) {
        return std::ranges::all_of(frustum.planes, [&](auto const& p) {
            return p.x * (p.x < 0 ? box.min.x : box.max.x) + p.y * (p.y < 0 ? box.min.y : box.max.y) +
                       p.z * (p.z < 0 ? box.min.z : box.max.z) + p.w >=
                   0;
        });
    };
    auto const eye = XMLoadFloat3(&camera.position);
    auto       anchor = eye;
    float      closest = std::numeric_limits<float>::max();
    for (auto const& section : receivers) {
        auto const& box = section.bounds;
        if (visible(box)) {
            auto const point = XMVectorClamp(eye, XMLoadFloat3(&box.min), XMLoadFloat3(&box.max));
            auto const distance = XMVectorGetX(XMVector3LengthSq(point - eye));
            if (distance < closest) {
                closest = distance;
                anchor = point;
            }
        }
    }
    auto const center = XMVector3TransformCoord(anchor, view);
    if (closest == std::numeric_limits<float>::max() ||
        !(std::abs(XMVectorGetX(center)) < 8192.F && std::abs(XMVectorGetY(center)) < 8192.F)) {
        return;
    }
    constexpr float side = 2.F;
    constexpr float texel = side / (directional_page_extent - 32U);
    constexpr float edge = 16.F * texel;
    int const       x0 = static_cast<int>(std::round(XMVectorGetX(center) / side)) - 1;
    int const       y0 = static_cast<int>(std::round(XMVectorGetY(center) / side)) - 1;
    for (int y = y0; y < y0 + 2; ++y) {
        for (int x = x0; x < x0 + 2; ++x) {
            ++stats.considered;
            unsigned const     slot = (static_cast<unsigned>(x) & 1U) + 2U * (static_cast<unsigned>(y) & 1U);
            DirectionalCascade next{};
            auto const         projection =
                XMMatrixOrthographicOffCenterLH(x * side - edge, (x + 1) * side + edge, y * side - edge, (y + 1) * side + edge, low, high);
            XMStoreFloat4x4(&next.view_projection, view * projection);
            next.distances = {0, 0, texel, high - low};
            next.view.w = 1.F / directional_page_extent;
            if (!std::ranges::any_of(receivers, [&](auto const& section) {
                    return visible(section.bounds) && LocalShadowMaps::caster_pages(next.view_projection, section.bounds);
                })) {
                ++stats.rejected;
                continue;
            }
            ++stats.requested;
            if (std::memcmp(&next.view_projection, &cached_[slot].view_projection, sizeof(XMFLOAT4X4)) != 0) {
                ++stats.invalid;
                if (stats.redrawn >= allowance) {
                    stats.pending += allowance != 0;
                    continue;
                }
                ++stats.redrawn;
                redraw[slot] = true;
            }
            active[slot] = next;
            ++stats.ready;
        }
    }
}

DirectionalCascades::DirectionalCascades(Device& graphics, graphics::DescriptorHeap const& srvs) : graphics_(graphics), srvs_(srvs) {
    auto& device = graphics_.native();
    write_depth_view();
    structured_view(device, nullptr, directional_cascade_count, sizeof(DirectionalCascade), srvs_.cpu(directional_cascade_data_srv));
}

void DirectionalCascades::allocate(bool detail) {
    if (depth_ && (!detail || page_storage_)) {
        return;
    }
    auto&                                  device = graphics_.native();
    D3D12_RESOURCE_DESC                    desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                                .Alignment = 0,
                                                .Width = directional_cascade_extent,
                                                .Height = directional_cascade_extent,
                                                .DepthOrArraySize = directional_cascade_count,
                                                .MipLevels = 1,
                                                .Format = DXGI_FORMAT_R32_TYPELESS,
                                                .SampleDesc = {.Count = 1, .Quality = 0},
                                                .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                                .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
    constexpr D3D12_CLEAR_VALUE            clear{.Format = depth_format, .DepthStencil = {.Depth = 1, .Stencil = 0}};
    Microsoft::WRL::ComPtr<ID3D12Resource> depth;
    if (detail) {
        ++desc.DepthOrArraySize;
        depth = graphics::create_optional_resource(graphics_, desc, readable, L"Directional cascades with fine pages",
                                                   graphics::MemorySubsystem::Shadows, nullptr, &clear);
    }
    if (!depth) {
        if (depth_) {
            return;
        }
        desc.DepthOrArraySize = directional_cascade_count;
        depth = graphics::create_gpu_resource(device, desc, D3D12_HEAP_TYPE_DEFAULT, readable, &clear, L"Directional cascades",
                                              graphics::MemorySubsystem::Shadows, "Create directional cascade array");
    }
    graphics::DescriptorHeap views(device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, desc.DepthOrArraySize);
    for (unsigned index = 0; index < desc.DepthOrArraySize; ++index) {
        D3D12_DEPTH_STENCIL_VIEW_DESC const view{.Format = depth_format,
                                                 .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY,
                                                 .Flags = D3D12_DSV_FLAG_NONE,
                                                 .Texture2DArray = {.MipSlice = 0, .FirstArraySlice = index, .ArraySize = 1}};
        device.CreateDepthStencilView(depth.Get(), &view, views.cpu(index));
    }
    if (depth_) {
        ID3D12Resource* old[] = {depth_.Get()};
        graphics_.defer_release(old);
        invalidate();
        pages_.invalidate();
    }
    page_storage_ = desc.DepthOrArraySize > directional_cascade_count;
    depth_ = std::move(depth);
    dsvs_ = std::move(views);
    write_depth_view();
}

void DirectionalCascades::write_depth_view() const {
    D3D12_SHADER_RESOURCE_VIEW_DESC const view{.Format = DXGI_FORMAT_R32_FLOAT,
                                               .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
                                               .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                               .Texture2DArray = {.MostDetailedMip = 0,
                                                                  .MipLevels = 1,
                                                                  .FirstArraySlice = 0,
                                                                  .ArraySize = directional_cascade_count + (page_storage_ ? 1U : 0U),
                                                                  .PlaneSlice = 0,
                                                                  .ResourceMinLODClamp = 0}};
    graphics_.native().CreateShaderResourceView(depth_.Get(), &view, srvs_.cpu(directional_cascade_srv));
}

void DirectionalCascades::prepare(scene::Camera const& camera, float aspect, scene::Bounds const& bounds, XMFLOAT3 direction,
                                  RenderScene const& scene, bool detail, unsigned budget, unsigned reserved) {
    auto next = plan_directional_cascades(camera, aspect, bounds, direction);
    allocate(detail);
    for (unsigned index = 0; index < next.size(); ++index) {
        if (valid_[index] && std::memcmp(&next[index].view_projection, &plan_[index].view_projection, sizeof(XMFLOAT4X4)) != 0 &&
            !retain_directional_coverage(next, index, plan_[index], camera, aspect)) {
            valid_[index] = false;
        }
    }
    plan_ = next;
    reserved += static_cast<unsigned>(std::ranges::count(valid_, false));
    auto const allowance = !budget ? 2U : std::min(2U, budget > reserved ? budget - reserved : 0U);
    auto const previous_pages = pages_.active;
    pages_.active = {};
    pages_.redraw = {};
    if (detail && page_storage_) {
        pages_.prepare(camera, aspect, bounds, direction, scene.source_instances(), scene.complete_shadow_depth(), allowance);
        pages_.stats.admitted = true;
    } else {
        pages_.invalidate();
    }
    if (page_storage_) {
        pages_.stats.bytes = directional_cascade_extent * directional_cascade_extent * sizeof(float);
    }
    if (pages_.stats.redrawn || std::memcmp(previous_pages.data(), pages_.active.data(), sizeof(previous_pages)) != 0) {
        ++coverage_revision_;
    }
    pages_.stats.coverage_revision = pages_.stats.ready ? coverage_revision_ : 0U;
    auto& slot = metadata_[graphics_.command_slot()];
    if (!slot) {
        slot =
            graphics::create_buffer(graphics_.native(), sizeof(plan_) + sizeof(pages_.active), D3D12_HEAP_TYPE_UPLOAD,
                                    D3D12_RESOURCE_STATE_GENERIC_READ, L"Directional cascade metadata", graphics::MemorySubsystem::Shadows);
    }
    auto&                 buffer = *slot.Get();
    void*                 data = nullptr;
    constexpr D3D12_RANGE no_read{0, 0};
    check(buffer.Map(0, &no_read, &data), "Map directional cascade metadata");
    std::memcpy(data, plan_.data(), sizeof(plan_));
    std::memcpy(static_cast<std::byte*>(data) + sizeof(plan_), pages_.active.data(), sizeof(pages_.active));
    D3D12_RANGE const written{0, sizeof(plan_) + sizeof(pages_.active)};
    buffer.Unmap(0, &written);
    structured_view(graphics_.native(), &buffer, directional_cascade_count + directional_page_count, sizeof(DirectionalCascade),
                    srvs_.cpu(directional_cascade_data_srv));
}

void DirectionalCascades::invalidate() { valid_.fill(false); }
bool DirectionalCascades::ready() const {
    return std::ranges::all_of(valid_, [](bool value) { return value; }) &&
           std::ranges::none_of(pages_.redraw, [](bool value) { return value; });
}
void DirectionalCascades::finish_update() {
    valid_.fill(true);
    pages_.finish();
    pages_.redraw.fill(false);
}

void DirectionalCascades::append_dirty_views(std::vector<CullingVolume>& volumes) {
    for (unsigned index = 0; index < plan_.size(); ++index) {
        if (!valid_[index]) {
            view_indices_[index] = static_cast<unsigned>(volumes.size());
            volumes.push_back(shadow_volume(plan_[index].view_projection, directional_cascade_extent));
        }
    }
    for (unsigned index = 0; index < pages_.active.size(); ++index) {
        if (pages_.redraw[index]) {
            page_views_[index] = static_cast<unsigned>(volumes.size());
            volumes.push_back(shadow_volume(pages_.active[index].view_projection, directional_page_extent));
        }
    }
}

void DirectionalCascades::record(ID3D12GraphicsCommandList& list, RenderScene const& scene, ID3D12PipelineState& pipeline,
                                 GeometryQueries* queries) const {
    if (ready()) {
        return;
    }
    Device::transition(list, *depth_.Get(), readable, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    viewport(list, directional_cascade_extent, directional_cascade_extent);
    list.SetPipelineState(&pipeline);
    for (unsigned index = 0; index < plan_.size(); ++index) {
        if (valid_[index]) {
            continue;
        }
        auto const scope = gpu_detail(list, [&] { return std::format("Cascade {}", index); });
        auto const depth = dsvs_.cpu(index);
        list.OMSetRenderTargets(0, nullptr, FALSE, &depth);
        list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
        list.SetGraphicsRoot32BitConstants(2, pass_constant_count, &plan_[index].view_projection, 0);
        GeometryQueryScope query(queries, list, Stage::Shadow, [&] { return std::format("Cascade {}", index); });
        scene.draw_shadows(list, view_indices_[index]);
    }
    for (unsigned index = 0; index < pages_.active.size(); ++index) {
        if (!pages_.redraw[index]) {
            continue;
        }
        auto const scope = gpu_detail(list, [&] { return std::format("Detail page {}", index); });
        auto const depth = dsvs_.cpu(directional_cascade_count);
        list.OMSetRenderTargets(0, nullptr, FALSE, &depth);
        unsigned const x = (index & 1U) * directional_page_extent;
        unsigned const y = (index >> 1U) * directional_page_extent;
        viewport(list, directional_page_extent, directional_page_extent, x, y);
        D3D12_RECT const rect{static_cast<LONG>(x), static_cast<LONG>(y), static_cast<LONG>(x + directional_page_extent),
                              static_cast<LONG>(y + directional_page_extent)};
        list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 1, &rect);
        list.SetGraphicsRoot32BitConstants(2, pass_constant_count, &pages_.active[index].view_projection, 0);
        GeometryQueryScope query(queries, list, Stage::Shadow, [&] { return std::format("Detail page {}", index); });
        scene.draw_shadows(list, page_views_[index]);
    }
    Device::transition(list, *depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, readable);
}
} // namespace tajs::renderer
