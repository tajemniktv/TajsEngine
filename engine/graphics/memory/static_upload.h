#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstddef>
#include <span>
#include <vector>

namespace tajs::graphics
    {
    class Device;

    struct StaticBufferUpload
        {
        std::span <const std::byte> bytes;
        D3D12_RESOURCE_STATES       final_state = D3D12_RESOURCE_STATE_COMMON;
        const wchar_t *             name = nullptr;
        };

    // Enqueues one ordered copy batch on the direct queue and returns destinations in request order.
    std::vector <Microsoft::WRL::ComPtr <ID3D12Resource>> upload_static_buffers(
            Device &                             device,
            std::span <const StaticBufferUpload> requests
            );
    } // namespace tajs::graphics
