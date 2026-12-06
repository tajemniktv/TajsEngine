#include "engine/graphics/resources/resource.h"

#include "engine/graphics/d3d12/device.h"

#include <stdexcept>

namespace tajs::graphics
    {
    namespace
        {
        Microsoft::WRL::ComPtr <ID3D12Resource> create_committed(
                ID3D12Device &              device,
                D3D12_RESOURCE_DESC const & desc,
                D3D12_HEAP_TYPE const       heap,
                D3D12_RESOURCE_STATES const state,
                D3D12_CLEAR_VALUE const *   clear,
                wchar_t const *             name,
                char const *                operation
                )
            {
            D3D12_HEAP_PROPERTIES const             properties{
                    .Type = heap,
                    .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                    .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
                    .CreationNodeMask = 1U,
                    .VisibleNodeMask = 1U
                    };
            Microsoft::WRL::ComPtr <ID3D12Resource> resource;
            check(
                  device . CreateCommittedResource(
                                                   &properties,
                                                   D3D12_HEAP_FLAG_NONE,
                                                   &desc,
                                                   state,
                                                   clear,
                                                   IID_PPV_ARGS(&resource)
                                                  ),
                  operation
                 );
            if (name != nullptr)
                {
                check(resource -> SetName(name), "Name GPU resource");
                }
            return resource;
            }
        } // namespace

    Microsoft::WRL::ComPtr <ID3D12Resource> create_buffer(
            ID3D12Device &        device,
            std::uint64_t const   size,
            D3D12_HEAP_TYPE const heap,
            D3D12_RESOURCE_STATES const state,
            wchar_t const *       name,
            D3D12_RESOURCE_FLAGS const flags
            )
        {
        if (size == 0U)
            {
            throw std::invalid_argument("A GPU buffer must contain at least one byte.");
            }
        if (heap == D3D12_HEAP_TYPE_DEFAULT && state != D3D12_RESOURCE_STATE_COMMON)
            {
            throw std::invalid_argument("DEFAULT buffers must be created in the COMMON state.");
            }
        if (heap == D3D12_HEAP_TYPE_UPLOAD && state != D3D12_RESOURCE_STATE_GENERIC_READ)
            {
            throw std::invalid_argument("Upload buffers require the GENERIC_READ state.");
            }
        if (heap == D3D12_HEAP_TYPE_READBACK && state != D3D12_RESOURCE_STATE_COPY_DEST)
            {
            throw std::invalid_argument("Readback buffers require the COPY_DEST state.");
            }
        D3D12_RESOURCE_DESC const desc{
                .Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER,
                .Alignment        = 0U,
                .Width            = size,
                .Height           = 1U,
                .DepthOrArraySize = 1U,
                .MipLevels        = 1U,
                .Format           = DXGI_FORMAT_UNKNOWN,
                .SampleDesc       = {.Count = 1U, .Quality = 0U},
                .Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                .Flags            = flags
                };
        return create_committed(device, desc, heap, state, nullptr, name, "Create GPU buffer");
        }

    Microsoft::WRL::ComPtr <ID3D12Resource> create_texture_2d(
            ID3D12Device &            device,
            unsigned const            width,
            unsigned const            height,
            DXGI_FORMAT const         format,
            D3D12_RESOURCE_FLAGS const flags,
            D3D12_RESOURCE_STATES const state,
            D3D12_CLEAR_VALUE const * clear,
            wchar_t const *           name,
            unsigned const            mip_levels
            )
        {
        if (width == 0U || height == 0U || mip_levels == 0U || mip_levels > max_texture_mip_levels)
            {
            throw std::invalid_argument("A texture requires nonzero dimensions and a supported mip count.");
            }
        D3D12_RESOURCE_DESC const desc{
                .Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                .Alignment        = 0U,
                .Width            = width,
                .Height           = height,
                .DepthOrArraySize = 1U,
                .MipLevels        = static_cast <UINT16>(mip_levels),
                .Format           = format,
                .SampleDesc       = {.Count = 1U, .Quality = 0U},
                .Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                .Flags            = flags
                };
        return create_committed(device, desc, D3D12_HEAP_TYPE_DEFAULT, state, clear, name, "Create 2D texture");
        }
    } // namespace tajs::graphics
