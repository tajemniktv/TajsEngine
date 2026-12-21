#include "engine/graphics/memory/static_upload.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/diagnostics/resource_events.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace tajs::graphics {
std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> upload_static_buffers(Device&                                   device,
                                                                          std::span<StaticBufferUpload const> const requests) {
    if (requests.empty()) {
        return {};
    }

    std::size_t              bytes = 0U;
    std::vector<std::size_t> lengths;
    lengths.reserve(requests.size());
    for (auto const& request : requests) {
        if (request.bytes.empty()) {
            throw std::invalid_argument("A static buffer upload requires nonempty data.");
        }
        auto const start = bytes;
        auto       append = [&](std::size_t count) {
            if (count > std::numeric_limits<std::size_t>::max() - bytes) {
                throw std::length_error("The static upload batch is too large.");
            }
            bytes += count;
        };
        if (request.pack && !request.packed_size)
            throw std::invalid_argument("A packed upload requires a destination length.");
        append(request.primary_bytes());
        for (auto const range : request.additional) {
            append(range.size());
        }
        lengths.push_back(bytes - start);
        if (request.predecessor) {
            auto const desc = request.predecessor->GetDesc();
            if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || request.offset > desc.Width ||
                lengths.back() > desc.Width - request.offset)
                throw std::invalid_argument("Static buffer edit exceeds its immutable predecessor.");
            if (!request.edits.empty()) {
                if (request.offset)
                    throw std::invalid_argument("Multiple edits specify absolute offsets.");
                std::size_t end = 0, remaining = lengths.back();
                for (auto const& edit : request.edits) {
                    if (!edit.size || edit.offset < end || edit.offset > desc.Width || edit.size > desc.Width - edit.offset ||
                        edit.size > remaining)
                        throw std::invalid_argument("Invalid static buffer edit interval.");
                    end = edit.offset + edit.size;
                    remaining -= edit.size;
                }
                if (remaining)
                    throw std::invalid_argument("Static buffer edits must consume all staged bytes.");
            }
        } else if (request.offset || !request.edits.empty()) {
            throw std::invalid_argument("A static buffer offset requires a predecessor.");
        }
    }

    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> buffers;
    buffers.reserve(requests.size());
    std::vector<ID3D12Resource*> keep_alive;
    keep_alive.reserve(requests.size() * 2U + 1U);
    for (auto const& request : requests) {
        auto capacity = request.predecessor ? request.predecessor->GetDesc().Width : lengths[buffers.size()];
        if (request.reserve_tail) {
            if (request.predecessor || request.destination)
                throw std::invalid_argument("Only fresh static uploads can reserve a tail.");
            constexpr auto block = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
            if (capacity > std::numeric_limits<UINT64>::max() - (block - 1))
                throw std::length_error("Static table capacity overflow.");
            capacity = (capacity + block - 1) / block * block;
        }
        if (request.predecessor) {
            keep_alive.push_back(request.predecessor);
        }
        if (request.destination) {
            auto const desc = request.destination->GetDesc();
            if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || desc.Width != capacity || request.destination == request.predecessor) {
                throw std::invalid_argument("Admitted upload destination must be a distinct buffer of matching capacity.");
            }
            buffers.emplace_back(request.destination);
        } else {
            buffers.push_back(create_buffer(device.native(), capacity, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, request.name,
                                            request.subsystem));
        }
        keep_alive.push_back(buffers.back().Get());
    }

    auto const fill = [&](ID3D12Resource& staging) {
        constexpr D3D12_RANGE no_read{.Begin = 0U, .End = 0U};
        void*                 mapped = nullptr;
        check(staging.Map(0U, &no_read, &mapped), "Map static upload arena");
        auto* output = static_cast<std::byte*>(mapped);
        for (auto const& request : requests) {
            if (request.pack) {
                request.pack({output, request.packed_size}, request.bytes);
                output += request.packed_size;
            } else
                output = std::ranges::copy(request.bytes, output).out;
            for (auto const range : request.additional) {
                output = std::ranges::copy(range, output).out;
            }
        }
        D3D12_RANGE const written{.Begin = 0U, .End = bytes};
        staging.Unmap(0U, &written);
    };
    // Keep small batches on the pooled path while a direct slot is free.
    // A final table upload must not drain a queued draw behind a BVH build.
    // Edits and mapped destinations still require direct-queue ordering.
    if (!device.is_recording() && (bytes >= 64U * 1024U || device.frame_slot_event()) &&
        std::ranges::none_of(requests, [](auto const& request) { return request.destination || request.predecessor; }) &&
        device.copy_queue().try_upload(device, fill, buffers, lengths, bytes))
        return buffers;
    auto const staging = device.stage_upload(bytes);
    fill(*staging.Get());
    keep_alive.push_back(staging.Get());
    device.retain_upload_targets(keep_alive);

    // Finish all allocations before opening the list so a failed request never records part of the batch.
    auto&       list = device.begin();
    std::size_t offset = 0U;
    for (std::size_t index = 0U; index < buffers.size(); ++index) {
        auto const& request = requests[index];
        auto*       destination = buffers[index].Get();
        // Direct-queue mappings are enqueued after retaining the destination
        // and before submitting the first copy. The same fence covers both.
        if (request.destination && request.subsystem == MemorySubsystem::MeshPages)
            map_reserved_buffer(device.mapping_queue().retain_mapping_target(*destination), *destination);
        // The copy promotes this DEFAULT buffer from COMMON to COPY_DEST.
        if (auto* source = request.predecessor) {
            constexpr auto read = D3D12_RESOURCE_STATE_COPY_SOURCE;
            auto const     size = source->GetDesc().Width;
            Device::transition(list, *source, request.final_state, read);
            std::size_t cursor = 0, staged = offset;
            auto        copy = [&](StaticBufferEdit edit) {
                if (cursor < edit.offset)
                    list.CopyBufferRegion(destination, cursor, source, cursor, edit.offset - cursor);
                list.CopyBufferRegion(destination, edit.offset, staging.Get(), staged, edit.size);
                staged += edit.size;
                cursor = edit.offset + edit.size;
            };
            if (request.edits.empty())
                copy({request.offset, lengths[index]});
            else
                for (auto edit : request.edits)
                    copy(edit);
            if (cursor < size)
                list.CopyBufferRegion(destination, cursor, source, cursor, size - cursor);
            Device::transition(list, *source, read, request.final_state);
        } else
            list.CopyBufferRegion(destination, 0U, staging.Get(), offset, lengths[index]);
        offset += lengths[index];
        if (request.final_state != D3D12_RESOURCE_STATE_COPY_DEST) {
            Device::transition(list, *destination, D3D12_RESOURCE_STATE_COPY_DEST, request.final_state);
        }
    }
    device.submit(false);
    return buffers;
}
std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> upload_fresh_buffers(Device& device, std::span<StaticBufferUpload const> requests,
                                                                         std::size_t staging_target) {
    if (!staging_target)
        throw std::invalid_argument("Fresh uploads require a nonzero staging target.");
    std::vector<std::size_t> ends;
    std::size_t              used = 0;
    for (std::size_t i = 0; i < requests.size(); ++i) {
        auto const& request = requests[i];
        if (request.destination || request.predecessor || request.offset || !request.edits.empty() || request.bytes.empty())
            throw std::invalid_argument("Fresh uploads require independent nonempty buffers.");
        auto bytes = request.primary_bytes();
        for (auto const range : request.additional) {
            if (range.size() > std::numeric_limits<std::size_t>::max() - bytes)
                throw std::length_error("Static buffer size overflow.");
            bytes += range.size();
        }
        if (used && (used >= staging_target || bytes > staging_target - used)) {
            ends.push_back(i);
            used = 0;
        }
        used += bytes;
    }
    if (ends.empty())
        return upload_static_buffers(device, requests);
    ends.push_back(requests.size());
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> result;
    result.reserve(requests.size());
    for (auto end : ends) {
        auto batch = upload_static_buffers(device, requests.subspan(result.size(), end - result.size()));
        for (auto& buffer : batch)
            result.push_back(std::move(buffer));
    }
    return result;
}
} // namespace tajs::graphics
