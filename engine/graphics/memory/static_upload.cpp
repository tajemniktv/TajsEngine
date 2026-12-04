#include "engine/graphics/memory/static_upload.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <stdexcept>

namespace tajs::graphics {

std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> upload_static_buffers(
    Device &device, std::span<const StaticBufferUpload> requests) {
    if (requests.empty()) {
        return {};
    }

    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> staging;
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> buffers;
    staging.reserve(requests.size());
    buffers.reserve(requests.size());
    for (const auto &request : requests) {
        if (request.bytes.empty()) {
            throw std::invalid_argument("A static buffer upload requires nonempty data.");
        }
        staging.push_back(device.upload(request.bytes));
        buffers.push_back(create_buffer(device.native(), request.bytes.size(), D3D12_HEAP_TYPE_DEFAULT,
                                        D3D12_RESOURCE_STATE_COMMON, request.name));
    }

    // Finish all allocations before opening the list so a failed request never records part of the batch.
    auto &list = device.begin();
    for (std::size_t index = 0; index < buffers.size(); ++index) {
        const auto &request = requests[index];
        auto *destination = buffers[index].Get();
        // The copy promotes this DEFAULT buffer from COMMON to COPY_DEST.
        list.CopyBufferRegion(destination, 0, staging[index].Get(), 0, request.bytes.size());
        if (request.final_state != D3D12_RESOURCE_STATE_COPY_DEST) {
            Device::transition(list, *destination, D3D12_RESOURCE_STATE_COPY_DEST, request.final_state);
        }
    }
    device.submit(false);
    return buffers;
}

} // namespace tajs::graphics
