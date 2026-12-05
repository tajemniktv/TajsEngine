#include "engine/graphics/memory/static_upload.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <cstring>
#include <limits>
#include <stdexcept>

namespace tajs::graphics
    {
    std::vector <Microsoft::WRL::ComPtr <ID3D12Resource>> upload_static_buffers(
            Device &                             device,
            std::span <const StaticBufferUpload> requests
            )
        {
        if (requests . empty())
            {
            return {};
            }

        std::vector <Microsoft::WRL::ComPtr <ID3D12Resource>> buffers;
        buffers . reserve(requests . size());
        std::vector <ID3D12Resource *> keep_alive;
        keep_alive . reserve(requests . size() + 1);
        std::size_t bytes = 0;
        for (const auto & request : requests)
            {
            if (request . bytes . empty())
                {
                throw std::invalid_argument("A static buffer upload requires nonempty data.");
                }
            if (request . bytes . size() > std::numeric_limits <std::size_t>::max() - bytes)
                {
                throw std::length_error("The static upload batch is too large.");
                }
            bytes += request . bytes . size();
            buffers . push_back(
                                create_buffer(
                                              device . native(),
                                              request . bytes . size(),
                                              D3D12_HEAP_TYPE_DEFAULT,
                                              D3D12_RESOURCE_STATE_COMMON,
                                              request . name
                                             )
                               );
            keep_alive . push_back(buffers . back() . Get());
            }

        auto              staging = device . stage_upload(bytes);
        const D3D12_RANGE no_read{0, 0};
        void *            mapped = nullptr;
        check(staging -> Map(0, &no_read, &mapped), "Map static upload arena");
        auto * output = static_cast <std::byte *>(mapped);
        for (const auto & request : requests)
            {
            std::memcpy(output, request . bytes . data(), request . bytes . size());
            output += request . bytes . size();
            }
        const D3D12_RANGE written{0, bytes};
        staging -> Unmap(0, &written);
        keep_alive . push_back(staging . Get());
        device . retain_upload_targets(keep_alive);

        // Finish all allocations before opening the list so a failed request never records part of the batch.
        auto &      list   = device . begin();
        std::size_t offset = 0;
        for (std::size_t index = 0; index < buffers . size(); ++index)
            {
            const auto & request     = requests[index];
            auto *       destination = buffers[index] . Get();
            // The copy promotes this DEFAULT buffer from COMMON to COPY_DEST.
            list . CopyBufferRegion(destination, 0, staging . Get(), offset, request . bytes . size());
            offset += request . bytes . size();
            if (request . final_state != D3D12_RESOURCE_STATE_COPY_DEST)
                {
                Device::transition(list, *destination, D3D12_RESOURCE_STATE_COPY_DEST, request . final_state);
                }
            }
        device . submit(false, false);
        return buffers;
        }
    } // namespace tajs::graphics
