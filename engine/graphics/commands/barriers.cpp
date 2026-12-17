#include "engine/graphics/commands/barriers.h"
#include "engine/graphics/d3d12/device.h"
#include <array>
#include <algorithm>

#include <stdexcept>

namespace tajs::graphics {
namespace {
struct Scope {
    D3D12_BARRIER_SYNC   sync{};
    D3D12_BARRIER_ACCESS access{};
};

Scope scope(D3D12_RESOURCE_STATES state, bool compute) {
    if (!state)
        return {D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_ACCESS_COMMON};
    Scope result;
    auto  add = [&](D3D12_RESOURCE_STATES bit, D3D12_BARRIER_SYNC sync, D3D12_BARRIER_ACCESS access) {
        if (state & bit) {
            result.sync |= sync;
            result.access |= access;
            state &= ~bit;
        }
    };
    add(D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_SOURCE);
    add(D3D12_RESOURCE_STATE_COPY_DEST, D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_DEST);
    add(D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_ACCESS_RENDER_TARGET);
    add(D3D12_RESOURCE_STATE_DEPTH_READ, D3D12_BARRIER_SYNC_DEPTH_STENCIL, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ);
    add(D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_BARRIER_SYNC_DEPTH_STENCIL, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE);
    add(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_BARRIER_SYNC_PIXEL_SHADING, D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
    add(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, compute ? D3D12_BARRIER_SYNC_COMPUTE_SHADING : D3D12_BARRIER_SYNC_NON_PIXEL_SHADING,
        D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
    add(D3D12_RESOURCE_STATE_UNORDERED_ACCESS, compute ? D3D12_BARRIER_SYNC_COMPUTE_SHADING : D3D12_BARRIER_SYNC_ALL_SHADING,
        D3D12_BARRIER_ACCESS_UNORDERED_ACCESS);
    add(D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, D3D12_BARRIER_SYNC_ALL_SHADING,
        D3D12_BARRIER_ACCESS_VERTEX_BUFFER | D3D12_BARRIER_ACCESS_CONSTANT_BUFFER);
    add(D3D12_RESOURCE_STATE_INDEX_BUFFER, D3D12_BARRIER_SYNC_INDEX_INPUT, D3D12_BARRIER_ACCESS_INDEX_BUFFER);
    add(D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_BARRIER_SYNC_EXECUTE_INDIRECT, D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT);
    if (state)
        throw std::invalid_argument("Unsupported barrier access");
    return result;
}

void emit(ID3D12GraphicsCommandList& list, D3D12_BARRIER_GROUP const& group) {
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7> enhanced;
    check(list.QueryInterface(IID_PPV_ARGS(&enhanced)), "Get enhanced barrier command list");
    enhanced->Barrier(1, &group);
}
}

D3D12_BARRIER_LAYOUT Device::texture_layout(D3D12_RESOURCE_STATES state) {
    switch (state) {
        case D3D12_RESOURCE_STATE_COMMON:
            return D3D12_BARRIER_LAYOUT_COMMON;
        case D3D12_RESOURCE_STATE_RENDER_TARGET:
            return D3D12_BARRIER_LAYOUT_RENDER_TARGET;
        case D3D12_RESOURCE_STATE_DEPTH_WRITE:
            return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE;
        case D3D12_RESOURCE_STATE_DEPTH_READ:
            return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ;
        case D3D12_RESOURCE_STATE_COPY_SOURCE:
            return D3D12_BARRIER_LAYOUT_COPY_SOURCE;
        case D3D12_RESOURCE_STATE_COPY_DEST:
            return D3D12_BARRIER_LAYOUT_COPY_DEST;
        case D3D12_RESOURCE_STATE_UNORDERED_ACCESS:
            return D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS;
        case D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE:
        case D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE:
        case D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE:
            return D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
        default:
            if (!(state & ~(D3D12_RESOURCE_STATE_GENERIC_READ | D3D12_RESOURCE_STATE_DEPTH_READ)))
                return (state & D3D12_RESOURCE_STATE_DEPTH_READ) ? D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ
                                                                 : D3D12_BARRIER_LAYOUT_GENERIC_READ;
            throw std::invalid_argument("Unsupported texture layout");
    }
}

void Device::transition(ID3D12GraphicsCommandList& list, ID3D12Resource& resource, D3D12_RESOURCE_STATES before,
                        D3D12_RESOURCE_STATES after, UINT subresource) {
    bool const compute = list.GetType() == D3D12_COMMAND_LIST_TYPE_COMPUTE;
    auto const from = scope(before, compute), to = scope(after, compute);
    if (resource.GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        D3D12_BUFFER_BARRIER const b{from.sync, to.sync, from.access, to.access, &resource, 0, UINT64_MAX};
        emit(list, {.Type = D3D12_BARRIER_TYPE_BUFFER, .NumBarriers = 1, .pBufferBarriers = &b});
    } else {
        D3D12_TEXTURE_BARRIER const b{from.sync,
                                      to.sync,
                                      from.access,
                                      to.access,
                                      texture_layout(before),
                                      texture_layout(after),
                                      &resource,
                                      {subresource, 0, 0, 0, 0, 0},
                                      D3D12_TEXTURE_BARRIER_FLAG_NONE};
        emit(list, {.Type = D3D12_BARRIER_TYPE_TEXTURE, .NumBarriers = 1, .pTextureBarriers = &b});
    }
}

void transition_textures(ID3D12GraphicsCommandList& list, std::span<ID3D12Resource* const> textures, D3D12_RESOURCE_STATES before,
                         D3D12_RESOURCE_STATES after) {
    if (textures.empty())
        return;
    bool const compute = list.GetType() == D3D12_COMMAND_LIST_TYPE_COMPUTE;
    auto const from = scope(before, compute), to = scope(after, compute);
    auto const previous = Device::texture_layout(before), next = Device::texture_layout(after);
    std::array<D3D12_TEXTURE_BARRIER, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> barriers;
    while (!textures.empty()) {
        auto const count = std::min(textures.size(), barriers.size());
        for (size_t i = 0; i < count; ++i)
            barriers[i] = {from.sync,
                           to.sync,
                           from.access,
                           to.access,
                           previous,
                           next,
                           textures[i],
                           {UINT_MAX, 0, 0, 0, 0, 0},
                           D3D12_TEXTURE_BARRIER_FLAG_NONE};
        emit(list, {.Type = D3D12_BARRIER_TYPE_TEXTURE, .NumBarriers = static_cast<UINT>(count), .pTextureBarriers = barriers.data()});
        textures = textures.subspan(count);
    }
}

void Device::order_uav(ID3D12GraphicsCommandList& list, ID3D12Resource* resource, D3D12_BARRIER_SYNC sync) {
    constexpr auto access = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
    if (resource && resource->GetDesc().Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
        constexpr auto              layout = D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS;
        D3D12_TEXTURE_BARRIER const b{
            sync, sync, access, access, layout, layout, resource, {UINT_MAX, 0, 0, 0, 0, 0}, D3D12_TEXTURE_BARRIER_FLAG_NONE};
        emit(list, {.Type = D3D12_BARRIER_TYPE_TEXTURE, .NumBarriers = 1, .pTextureBarriers = &b});
    } else if (resource) {
        D3D12_BUFFER_BARRIER const b{sync, sync, access, access, resource, 0, UINT64_MAX};
        emit(list, {.Type = D3D12_BARRIER_TYPE_BUFFER, .NumBarriers = 1, .pBufferBarriers = &b});
    } else {
        D3D12_GLOBAL_BARRIER const b{sync, sync, access, access};
        emit(list, {.Type = D3D12_BARRIER_TYPE_GLOBAL, .NumBarriers = 1, .pGlobalBarriers = &b});
    }
}
} // namespace tajs::graphics
