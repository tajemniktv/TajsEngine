#include "engine/renderer/shadows/local_shadow_maps.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using graphics::Device;

constexpr unsigned point_light = 1U;
constexpr unsigned spot_light = 2U;
constexpr unsigned area_sample = 3U;
constexpr auto     readable = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr auto     writable = D3D12_RESOURCE_STATE_DEPTH_WRITE;

// Face order is shared with local-shadow-maps.slang.
constexpr std::array<XMFLOAT3, 6U> point_directions{
    {{1.0F, 0.0F, 0.0F}, {-1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, -1.0F, 0.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, -1.0F}}};
constexpr std::array<XMFLOAT3, 6U> point_up{
    {{0.0F, 1.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, -1.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, 1.0F, 0.0F}}};

bool finite(XMFLOAT3 const& value) { return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z); }

bool cube_shadow(AnalyticLight const& light) {
    // A hemisphere cannot be projected into a finite perspective frustum.
    // Near-hemispherical spots use cube coverage, retaining their exact cone
    // attenuation in the light evaluator. Keep the threshold aligned in Slang.
    return light.kind == point_light || (light.kind == spot_light && light.outer_cosine <= .05F);
}

bool can_project(AnalyticLight const& light) {
    if (light.shadows == 0U || !finite(light.position) || !std::isfinite(light.range) || (light.range != 0.0F && light.range < 1e-4F)) {
        return false;
    }
    if (light.kind == point_light) {
        return true;
    }
    auto const direction_length = XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&light.direction)));
    return std::isfinite(direction_length) && direction_length > 1e-8F &&
           (light.kind == 0U || light.kind == area_sample ||
            (light.kind == spot_light && light.outer_cosine >= -1e-6F && light.outer_cosine < 1.0F));
}

XMMATRIX shadow_projection(float const cotangent, float const near_plane, float const far_plane) {
    float const depth_scale = far_plane == 0.0F ? 1.0F : far_plane / (far_plane - near_plane);
    return XMMatrixSet(cotangent, 0.0F, 0.0F, 0.0F, 0.0F, cotangent, 0.0F, 0.0F, 0.0F, 0.0F, depth_scale, 1.0F, 0.0F, 0.0F,
                       -near_plane * depth_scale, 0.0F);
}

void append_matrices(std::vector<XMFLOAT4X4>& matrices, AnalyticLight const& light, scene::Bounds const* bounds) {
    if (light.kind == 0U) {
        auto const  minimum = XMLoadFloat3(&bounds->min), maximum = XMLoadFloat3(&bounds->max);
        auto const  center = minimum * .5F + maximum * .5F;
        float const radius = std::max(.001F, XMVectorGetX(XMVector3Length((maximum - minimum) * .5F)));
        auto const  direction = XMVector3Normalize(XMLoadFloat3(&light.direction));
        auto const  up = std::abs(XMVectorGetY(direction)) > .95F ? XMVectorSet(0, 0, 1, 0) : XMVectorSet(0, 1, 0, 0);
        auto const  view = XMMatrixLookToLH(center + direction * (radius * 2.F + .01F), -direction, up);
        auto        lower = XMVectorReplicate(std::numeric_limits<float>::max());
        auto        upper = -lower;
        for (unsigned corner = 0; corner < 8; ++corner) {
            auto const point = XMVectorSet((corner & 1U) ? bounds->max.x : bounds->min.x, (corner & 2U) ? bounds->max.y : bounds->min.y,
                                           (corner & 4U) ? bounds->max.z : bounds->min.z, 1);
            auto const projected = XMVector3TransformCoord(point, view);
            lower = XMVectorMin(lower, projected);
            upper = XMVectorMax(upper, projected);
        }
        float const padding = std::max(.002F, radius * .005F);
        auto const  projection = XMMatrixOrthographicOffCenterLH(
            XMVectorGetX(lower) - padding, XMVectorGetX(upper) + padding, XMVectorGetY(lower) - padding, XMVectorGetY(upper) + padding,
            std::max(.0001F, XMVectorGetZ(lower) - padding), XMVectorGetZ(upper) + padding);
        XMStoreFloat4x4(&matrices.emplace_back(), view * projection);
        return;
    }
    auto const center = XMLoadFloat3(&light.position);
    // Scale with the light range while preserving nearby blockers and a distinct far plane.
    float const near_plane = light.range == 0.0F ? 0.02F : std::min(light.range * 0.25F, std::clamp(light.range * 0.002F, 0.002F, 0.05F));
    if (cube_shadow(light)) {
        // A small guard band keeps the 3x3 filter inside the selected face at cube seams.
        constexpr float guard = 1.0F + 4.0F / static_cast<float>(LocalShadowMaps::extent);
        auto const      projection = shadow_projection(1.0F / guard, near_plane, light.range);
        for (std::size_t i = 0U; i < point_directions.size(); ++i) {
            auto const view = XMMatrixLookToLH(center, XMLoadFloat3(&point_directions[i]), XMLoadFloat3(&point_up[i]));
            XMStoreFloat4x4(&matrices.emplace_back(), view * projection);
        }
    } else {
        auto const direction = XMVector3Normalize(XMLoadFloat3(&light.direction));
        auto const up =
            std::abs(XMVectorGetY(direction)) > 0.95F ? XMVectorSet(0.0F, 0.0F, 1.0F, 0.0F) : XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F);
        auto const view = XMMatrixLookToLH(center, direction, up);
        // A single 160-degree projection per aperture sample covers at least
        // 97% of a Lambertian emitter's flux. Grazing angles can use ray fallback.
        float const cosine = light.kind == area_sample ? .17364818F : light.outer_cosine;
        float const sine = std::sqrt((1.0F - cosine) * (1.0F + cosine));
        auto const  projection = shadow_projection(cosine / sine, near_plane, light.range);
        XMStoreFloat4x4(&matrices.emplace_back(), view * projection);
    }
}
} // namespace

LocalShadowMaps::LocalShadowMaps(Device& device, std::vector<XMFLOAT4X4> matrices) : device_(device) { publish(std::move(matrices)); }

std::uint64_t LocalShadowMaps::caster_pages(XMFLOAT4X4 const& view_projection, scene::Bounds const& caster) {
    auto const& [low, high] = caster;
    if (!finite(low) || !finite(high) || low.x > high.x || low.y > high.y || low.z > high.z) {
        return all_pages;
    }
    auto const matrix = XMLoadFloat4x4(&view_projection);
    float      left = 1.F, top = 1.F, right = -1.F, bottom = -1.F;
    bool       crosses_eye = false;
    unsigned   outside = 63U;
    for (unsigned i = 0; i < 8; ++i) {
        auto const corner = XMVectorSet(i & 1U ? high.x : low.x, i & 2U ? high.y : low.y, i & 4U ? high.z : low.z, 1);
        XMFLOAT4   clip;
        XMStoreFloat4(&clip, XMVector4Transform(corner, matrix));
        if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.z) || !std::isfinite(clip.w)) {
            return all_pages;
        }
        // Reject only if every corner lies beyond a common clip plane.
        // Include a texel of guard space for rasterization and transform rounding.
        float const guard = std::max(1e-5F, std::abs(clip.w) * (2.F / extent));
        float const edge = clip.w + guard;
        outside &= (clip.x < -edge ? 1U : 0U) | (clip.x > edge ? 2U : 0U) | (clip.y < -edge ? 4U : 0U) | (clip.y > edge ? 8U : 0U) |
                   (clip.z < -guard ? 16U : 0U) | (clip.z > edge ? 32U : 0U);
        if (clip.w <= 1e-6F) {
            crosses_eye = true;
            continue;
        }
        float const x = clip.x / clip.w, y = -clip.y / clip.w;
        left = std::min(left, x);
        right = std::max(right, x);
        top = std::min(top, y);
        bottom = std::max(bottom, y);
    }
    if (outside) {
        return 0;
    }
    if (crosses_eye) {
        return all_pages;
    }
    auto const page = [](float ndc, float guard) {
        auto const pixel = std::clamp((ndc + 1.F) * (.5F * extent) + guard, 0.F, static_cast<float>(extent - 1));
        return static_cast<unsigned>(pixel) / page_extent;
    };
    auto const    x0 = page(left, -1), x1 = page(right, 1);
    auto const    y0 = page(top, -1), y1 = page(bottom, 1);
    auto const    row = ((std::uint64_t{1} << (x1 - x0 + 1)) - 1) << x0;
    std::uint64_t mask = 0;
    for (unsigned y = y0; y <= y1; ++y) {
        mask |= row << (y * pages_per_axis);
    }
    return mask;
}

ShadowAtlasCoverage shadow_atlas_coverage(std::span<AnalyticLight const> rows) {
    ShadowAtlasCoverage result;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        auto const& row = rows[i];
        if (!row.shadows)
            continue;
        if (row.shadow_slice == no_local_shadow_slice)
            ++result.unmapped;
        else if (row.kind == area_sample && ((i && rows[i - 1].shadow_slice == row.shadow_slice) ||
                                             (i + 1 < rows.size() && rows[i + 1].shadow_slice == row.shadow_slice)))
            ++result.shared;
    }
    return result;
}

unsigned LocalShadowMaps::layer_budget(Device const& device) {
    constexpr std::uint64_t bytes_per_layer = extent * extent * sizeof(float);
    if (auto const memory = device.video_memory_budget(); memory && memory->budget_bytes != 0U) {
        return static_cast<unsigned>(
            std::clamp(memory->budget_bytes / (8U * bytes_per_layer), std::uint64_t{32U}, std::uint64_t{max_layers}));
    }
    return 128U;
}

std::vector<XMFLOAT4X4> plan_local_shadow_matrices(std::span<AnalyticLight> lights, unsigned layer_budget, scene::Bounds const* bounds) {
    std::vector<XMFLOAT4X4> matrices;
    layer_budget = std::min(layer_budget, LocalShadowMaps::max_layers);
    matrices.reserve(std::min<std::size_t>(lights.size() * 6U, layer_budget));
    // Reserve conventional lights first, then divide remaining layers between
    // apertures. Emit in original row order for the shadow cache's owner table.
    std::size_t apertures = 0;
    for (auto& light : lights) {
        light.shadow_slice = no_local_shadow_slice;
        if (!can_project(light) || (light.kind == 0U && !bounds)) {
            continue;
        }
        if (light.kind == area_sample) {
            apertures += light.area_samples != 0;
        } else if (unsigned const needed = cube_shadow(light) ? 6U : 1U; needed <= layer_budget) {
            layer_budget -= needed;
            light.shadow_slice = 0U;
        }
    }
    for (std::size_t i = 0; i < lights.size(); ++i) {
        auto& light = lights[i];
        if (light.kind != area_sample) {
            if (light.shadow_slice != no_local_shadow_slice) {
                light.shadow_slice = static_cast<std::uint32_t>(matrices.size());
                append_matrices(matrices, light, bounds);
            }
            continue;
        }
        if (!light.area_samples || !can_project(light)) {
            continue;
        }
        auto const samples = lights.subspan(i, std::min<std::size_t>(light.area_samples, lights.size() - i));
        auto const maps = std::min(samples.size(), (layer_budget + apertures - 1U) / apertures);
        --apertures;
        layer_budget -= static_cast<unsigned>(maps);
        // Share a centroid projection under pressure. Direct lighting and ray
        // shadows still evaluate each original sample, even with no map space.
        for (std::size_t k = 0; k < maps; ++k) {
            auto const first = k * samples.size() / maps;
            auto const group = samples.subspan(first, (k + 1U) * samples.size() / maps - first);
            auto       center = XMVectorZero();
            for (auto& sample : group) {
                sample.shadow_slice = static_cast<std::uint32_t>(matrices.size());
                center += XMLoadFloat3(&sample.position);
            }
            auto projection = light;
            XMStoreFloat3(&projection.position, center / static_cast<float>(group.size()));
            append_matrices(matrices, projection, bounds);
        }
    }
    return matrices;
}

void LocalShadowMaps::publish(std::vector<XMFLOAT4X4> matrices) {
    if (matrices.size() > max_layers) {
        throw std::invalid_argument("The local shadow plan exceeds the atlas layer limit.");
    }
    if (depth_ && matrices.size() != layers_) {
        ID3D12Resource* retired[] = {depth_.Get()};
        device_.defer_release(retired);
        depth_.Reset();
        slices_ = {};
        layers_ = 0;
    }
    matrices_ = std::move(matrices);
}

void LocalShadowMaps::swap_storage(LocalShadowMaps& other) noexcept {
    std::swap(slices_, other.slices_);
    depth_.Swap(other.depth_);
    std::swap(layers_, other.layers_);
    matrices_.swap(other.matrices_);
}

void LocalShadowMaps::prepare() {
    auto const layers = static_cast<unsigned>(matrices_.size());
    if (layers == layers_) {
        return;
    }
    auto&                     native = device_.native();
    D3D12_RESOURCE_DESC const description{
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Alignment = 0U,
        .Width = extent,
        .Height = extent,
        .DepthOrArraySize = static_cast<UINT16>(layers),
        .MipLevels = 1U,
        .Format = DXGI_FORMAT_R32_TYPELESS,
        .SampleDesc = {.Count = 1U, .Quality = 0U},
        .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
    };
    constexpr D3D12_CLEAR_VALUE clear{.Format = DXGI_FORMAT_D32_FLOAT, .DepthStencil = {.Depth = 1.0F, .Stencil = 0U}};
    auto depth = graphics::create_gpu_resource(native, description, D3D12_HEAP_TYPE_DEFAULT, readable, &clear, L"Local light shadow maps",
                                               graphics::MemorySubsystem::Shadows, "Create local shadow depth array");
    graphics::DescriptorHeap slices(native, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, layers, D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
                                    L"Local shadow slices");
    for (unsigned slice = 0U; slice < layers; ++slice) {
        D3D12_DEPTH_STENCIL_VIEW_DESC const view{
            .Format = DXGI_FORMAT_D32_FLOAT,
            .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY,
            .Flags = D3D12_DSV_FLAG_NONE,
            .Texture2DArray = {.MipSlice = 0U, .FirstArraySlice = slice, .ArraySize = 1U},
        };
        native.CreateDepthStencilView(depth.Get(), &view, slices.cpu(slice));
    }
    slices_ = std::move(slices);
    depth_ = std::move(depth);
    layers_ = layers;
}

D3D12_CPU_DESCRIPTOR_HANDLE LocalShadowMaps::dsv(unsigned const slice) const {
    if (slice >= matrices_.size()) {
        throw std::out_of_range("There is no published local shadow map for this slice.");
    }
    return slices_.cpu(slice);
}

void LocalShadowMaps::write_srv(D3D12_CPU_DESCRIPTOR_HANDLE const destination) const {
    D3D12_SHADER_RESOURCE_VIEW_DESC const view{
        .Format = DXGI_FORMAT_R32_FLOAT,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2DArray = {.MostDetailedMip = 0U,
                           .MipLevels = 1U,
                           .FirstArraySlice = 0U,
                           .ArraySize = std::max(1U, layers_),
                           .PlaneSlice = 0U,
                           .ResourceMinLODClamp = 0.0F},
    };
    device_.native().CreateShaderResourceView(depth_.Get(), &view, destination);
}

void LocalShadowMaps::begin_depth(ID3D12GraphicsCommandList& list) const {
    if (!matrices_.empty()) {
        Device::transition(list, resource(), readable, writable);
    }
}

void LocalShadowMaps::end_depth(ID3D12GraphicsCommandList& list) const {
    if (!matrices_.empty()) {
        Device::transition(list, resource(), writable, readable);
    }
}
} // namespace tajs::renderer
