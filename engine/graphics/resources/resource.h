#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>

namespace tajs::graphics {

Microsoft::WRL::ComPtr<ID3D12Resource> create_buffer(ID3D12Device &device, std::uint64_t size,
                                                    D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state,
                                                    const wchar_t *name = nullptr);
Microsoft::WRL::ComPtr<ID3D12Resource> create_texture_2d(ID3D12Device &device, unsigned width, unsigned height,
                                                        DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags,
                                                        D3D12_RESOURCE_STATES state,
                                                        const D3D12_CLEAR_VALUE *clear = nullptr,
                                                        const wchar_t *name = nullptr);

} // namespace tajs::graphics
