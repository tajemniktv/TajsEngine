#include "engine/renderer/shadows/directional_cascades.h"

#include "engine/graphics/resources/resource.h"
#include "engine/graphics/diagnostics/resource_events.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/render_scene.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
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

DirectionalCascades::DirectionalCascades(Device& graphics, graphics::DescriptorHeap const& srvs) : graphics_(graphics), srvs_(srvs) {
    auto& device = graphics_.native();
    for (auto& buffer : metadata_) {
        buffer = graphics::create_buffer(device, sizeof(plan_), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                         L"Directional cascade metadata");
    }
    write_depth_view();
    structured_view(device, metadata_.front().Get(), directional_cascade_count, sizeof(DirectionalCascade),
                    srvs_.cpu(directional_cascade_data_srv));
}

void DirectionalCascades::allocate() {
    if (depth_) {
        return;
    }
    auto&                                  device = graphics_.native();
    constexpr D3D12_HEAP_PROPERTIES        heap{.Type = D3D12_HEAP_TYPE_DEFAULT,
                                                .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                                .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
                                                .CreationNodeMask = 1U,
                                                .VisibleNodeMask = 1U};
    constexpr D3D12_RESOURCE_DESC          desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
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
    check(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, readable, &clear, IID_PPV_ARGS(&depth)),
          "Create directional cascade array");
    check(depth->SetName(L"Directional cascades"), "Name directional cascade array");
    graphics::track_resource(device, *depth.Get(), desc, heap.Type, L"Directional cascades");
    graphics::DescriptorHeap views(device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, directional_cascade_count);
    for (unsigned index = 0; index < directional_cascade_count; ++index) {
        D3D12_DEPTH_STENCIL_VIEW_DESC const view{.Format = depth_format,
                                                 .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY,
                                                 .Flags = D3D12_DSV_FLAG_NONE,
                                                 .Texture2DArray = {.MipSlice = 0, .FirstArraySlice = index, .ArraySize = 1}};
        device.CreateDepthStencilView(depth.Get(), &view, views.cpu(index));
    }
    depth_ = std::move(depth);
    dsvs_ = std::move(views);
    write_depth_view();
}

void DirectionalCascades::write_depth_view() const {
    constexpr D3D12_SHADER_RESOURCE_VIEW_DESC view{.Format = DXGI_FORMAT_R32_FLOAT,
                                                   .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
                                                   .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                                   .Texture2DArray = {.MostDetailedMip = 0,
                                                                      .MipLevels = 1,
                                                                      .FirstArraySlice = 0,
                                                                      .ArraySize = directional_cascade_count,
                                                                      .PlaneSlice = 0,
                                                                      .ResourceMinLODClamp = 0}};
    graphics_.native().CreateShaderResourceView(depth_.Get(), &view, srvs_.cpu(directional_cascade_srv));
}

void DirectionalCascades::prepare(scene::Camera const& camera, float aspect, scene::Bounds const& bounds, XMFLOAT3 direction) {
    auto next = plan_directional_cascades(camera, aspect, bounds, direction);
    allocate();
    for (unsigned index = 0; index < next.size(); ++index) {
        if (std::memcmp(&next[index].view_projection, &plan_[index].view_projection, sizeof(XMFLOAT4X4)) != 0) {
            valid_[index] = false;
        }
    }
    plan_ = next;
    auto&                 buffer = *metadata_[graphics_.command_slot()].Get();
    void*                 data = nullptr;
    constexpr D3D12_RANGE no_read{0, 0};
    check(buffer.Map(0, &no_read, &data), "Map directional cascade metadata");
    std::memcpy(data, plan_.data(), sizeof(plan_));
    D3D12_RANGE const written{0, sizeof(plan_)};
    buffer.Unmap(0, &written);
    structured_view(graphics_.native(), &buffer, directional_cascade_count, sizeof(DirectionalCascade),
                    srvs_.cpu(directional_cascade_data_srv));
}

void DirectionalCascades::invalidate() { valid_.fill(false); }
bool DirectionalCascades::ready() const {
    return std::ranges::all_of(valid_, [](bool value) { return value; });
}
void DirectionalCascades::finish_update() { valid_.fill(true); }

void DirectionalCascades::record(ID3D12GraphicsCommandList& list, RenderScene const& scene, ID3D12PipelineState& pipeline) const {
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
        auto const depth = dsvs_.cpu(index);
        list.OMSetRenderTargets(0, nullptr, FALSE, &depth);
        list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
        list.SetGraphicsRoot32BitConstants(2, pass_constant_count, &plan_[index].view_projection, 0);
        scene.draw_shadows(list);
    }
    Device::transition(list, *depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, readable);
}
} // namespace tajs::renderer
