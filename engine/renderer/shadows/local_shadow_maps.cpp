#include "engine/renderer/shadows/local_shadow_maps.h"

#include "engine/graphics/d3d12/device.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace tajs::renderer
    {
    namespace
        {
        using namespace DirectX;
        using graphics::check;
        using graphics::Device;
        using Microsoft::WRL::ComPtr;

        constexpr unsigned point_light = 1U;
        constexpr unsigned spot_light  = 2U;
        constexpr auto     readable    = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        constexpr auto     writable    = D3D12_RESOURCE_STATE_DEPTH_WRITE;

        // Face order is shared with local-shadow-maps.slang.
        constexpr std::array <XMFLOAT3, 6U> point_directions{{{1.0F, 0.0F, 0.0F}, {-1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, -1.0F, 0.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, -1.0F}}};
        constexpr std::array <XMFLOAT3, 6U> point_up{{{0.0F, 1.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, -1.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, 1.0F, 0.0F}}};

        bool finite(const XMFLOAT3 & value)
            {
            return std::isfinite(value . x) && std::isfinite(value . y) && std::isfinite(value . z);
            }

        bool can_project(const AnalyticLight & light)
            {
            if (light . shadows == 0U || !finite(light . position) || !std::isfinite(light . range) || light . range < 1e-4F)
                {
                return false;
                }
            if (light . kind == point_light)
                {
                return true;
                }
            const auto direction_length = XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&light . direction)));
            return light . kind == spot_light && std::isfinite(direction_length) && direction_length > 1e-8F &&
                   light . outer_cosine > 0.0F && light . outer_cosine < 1.0F;
            }

        XMMATRIX shadow_projection(float cotangent, float near_plane, float far_plane)
            {
            const float depth_scale = far_plane / (far_plane - near_plane);
            return XMMatrixSet(
                               cotangent,
                               0.0F,
                               0.0F,
                               0.0F,
                               0.0F,
                               cotangent,
                               0.0F,
                               0.0F,
                               0.0F,
                               0.0F,
                               depth_scale,
                               1.0F,
                               0.0F,
                               0.0F,
                               -near_plane * depth_scale,
                               0.0F
                              );
            }

        void append_matrices(std::vector <XMFLOAT4X4> & matrices, const AnalyticLight & light)
            {
            const auto  center     = XMLoadFloat3(&light . position);
            // Scale with the light range while preserving nearby blockers and a distinct far plane.
            const float near_plane = std::min(light . range * 0.25F, std::clamp(light . range * 0.002F, 0.002F, 0.05F));
            if (light . kind == point_light)
                {
                // A small guard band keeps the 3x3 filter inside the selected face at cube seams.
                constexpr float guard      = 1.0F + 4.0F / static_cast <float>(LocalShadowMaps::extent);
                const auto      projection = shadow_projection(1.0F / guard, near_plane, light . range);
                for (std::size_t i = 0U; i < point_directions . size(); ++i)
                    {
                    const auto view = XMMatrixLookToLH(center, XMLoadFloat3(&point_directions[i]), XMLoadFloat3(&point_up[i]));
                    XMStoreFloat4x4(&matrices . emplace_back(), view * projection);
                    }
                }
            else
                {
                const auto  direction  = XMVector3Normalize(XMLoadFloat3(&light . direction));
                const auto  up         = std::abs(XMVectorGetY(direction)) > 0.95F ? XMVectorSet(0.0F, 0.0F, 1.0F, 0.0F) : XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F);
                const auto  view       = XMMatrixLookToLH(center, direction, up);
                const float cosine     = light . outer_cosine;
                const float sine       = std::sqrt((1.0F - cosine) * (1.0F + cosine));
                const auto  projection = shadow_projection(cosine / sine, near_plane, light . range);
                XMStoreFloat4x4(&matrices . emplace_back(), view * projection);
                }
            }
        } // namespace

    LocalShadowMaps::LocalShadowMaps(Device & device, std::vector <XMFLOAT4X4> matrices)
        : device_(device)
        {
        publish(std::move(matrices));
        }

    unsigned LocalShadowMaps::layer_budget(const Device & device)
        {
        constexpr std::uint64_t bytes_per_layer = extent * extent * sizeof(float);
        if (const auto memory = device . video_memory_budget(); memory && memory -> budget_bytes != 0U)
            {
            return static_cast <unsigned>(std::clamp(
                                                     memory -> budget_bytes / (8U * bytes_per_layer),
                                                     std::uint64_t{32U},
                                                     std::uint64_t{max_layers}
                                                    ));
            }
        return 128U;
        }

    std::vector <XMFLOAT4X4> plan_local_shadow_matrices(std::span <AnalyticLight> lights, unsigned layer_budget)
        {
        std::vector <XMFLOAT4X4> matrices;
        layer_budget = std::min(layer_budget, LocalShadowMaps::max_layers);
        matrices . reserve(std::min <std::size_t>(lights . size() * 6U, layer_budget));
        for (auto & light : lights)
            {
            light . shadow_slice = no_local_shadow_slice;
            const auto needed    = light . kind == point_light ? point_directions . size() : 1U;
            if (matrices . size() + needed <= layer_budget && can_project(light))
                {
                light . shadow_slice = static_cast <std::uint32_t>(matrices . size());
                append_matrices(matrices, light);
                }
            }
        return matrices;
        }

    void LocalShadowMaps::publish(std::vector <XMFLOAT4X4> matrices)
        {
        if (matrices . size() > max_layers)
            {
            throw std::invalid_argument("The local shadow plan exceeds the atlas layer limit.");
            }
        resize(std::max(1U, static_cast <unsigned>(matrices . size())));
        matrices_ = std::move(matrices);
        }

    void LocalShadowMaps::swap_storage(LocalShadowMaps & other) noexcept
        {
        std::swap(slices_, other . slices_);
        depth_ . Swap(other . depth_);
        std::swap(layers_, other . layers_);
        matrices_ . swap(other . matrices_);
        }

    void LocalShadowMaps::resize(unsigned layers)
        {
        if (layers == layers_)
            {
            return;
            }
        auto &                      native = device_ . native();
        const D3D12_HEAP_PROPERTIES heap{
                .Type = D3D12_HEAP_TYPE_DEFAULT,
                .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
                .CreationNodeMask = 1U,
                .VisibleNodeMask = 1U
                };
        const D3D12_RESOURCE_DESC   description{
                .Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                .Alignment        = 0U,
                .Width            = extent,
                .Height           = extent,
                .DepthOrArraySize = static_cast <UINT16>(layers),
                .MipLevels        = 1U,
                .Format           = DXGI_FORMAT_R32_TYPELESS,
                .SampleDesc       = {1U, 0U},
                .Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                .Flags            = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                };
        const D3D12_CLEAR_VALUE clear{.Format = DXGI_FORMAT_D32_FLOAT, .DepthStencil = {1.0F, 0U}};
        ComPtr <ID3D12Resource> depth;
        check(
              native . CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, readable, &clear, IID_PPV_ARGS(&depth)),
              "Create local shadow depth array"
             );
        check(depth -> SetName(L"Local light shadow maps"), "Name local shadow depth array");
        graphics::DescriptorHeap slices(
                                        native,
                                        D3D12_DESCRIPTOR_HEAP_TYPE_DSV,
                                        layers,
                                        D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
                                        L"Local shadow slices"
                                       );
        for (unsigned slice = 0U; slice < layers; ++slice)
            {
            const D3D12_DEPTH_STENCIL_VIEW_DESC view{
                    .Format         = DXGI_FORMAT_D32_FLOAT,
                    .ViewDimension  = D3D12_DSV_DIMENSION_TEXTURE2DARRAY,
                    .Flags          = D3D12_DSV_FLAG_NONE,
                    .Texture2DArray = {.MipSlice = 0U, .FirstArraySlice = slice, .ArraySize = 1U},
                    };
            native . CreateDepthStencilView(depth . Get(), &view, slices . cpu(slice));
            }
        if (depth_ != nullptr)
            {
            ID3D12Resource * retired[] = {depth_ . Get()};
            device_ . defer_release(retired);
            }
        slices_ = std::move(slices);
        depth_  = std::move(depth);
        layers_ = layers;
        }

    D3D12_CPU_DESCRIPTOR_HANDLE LocalShadowMaps::dsv(unsigned slice) const
        {
        if (slice >= matrices_ . size())
            {
            throw std::out_of_range("There is no published local shadow map for this slice.");
            }
        return slices_ . cpu(slice);
        }

    void LocalShadowMaps::write_srv(D3D12_CPU_DESCRIPTOR_HANDLE destination) const
        {
        const D3D12_SHADER_RESOURCE_VIEW_DESC view{
                .Format                  = DXGI_FORMAT_R32_FLOAT,
                .ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
                .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                .Texture2DArray          = {
                        .MostDetailedMip = 0U, .MipLevels = 1U, .FirstArraySlice = 0U,
                        .ArraySize = layers_, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F
                        },
                };
        device_ . native() . CreateShaderResourceView(depth_ . Get(), &view, destination);
        }

    void LocalShadowMaps::begin_depth(ID3D12GraphicsCommandList & list) const
        {
        if (!matrices_ . empty())
            {
            Device::transition(list, resource(), readable, writable);
            }
        }

    void LocalShadowMaps::end_depth(ID3D12GraphicsCommandList & list) const
        {
        if (!matrices_ . empty())
            {
            Device::transition(list, resource(), writable, readable);
            }
        }
    } // namespace tajs::renderer
