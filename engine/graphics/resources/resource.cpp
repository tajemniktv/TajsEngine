#include "engine/graphics/resources/resource.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/diagnostics/resource_events.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/diagnostics/options.h"

#include <stdexcept>

namespace tajs::graphics {
namespace {
Microsoft::WRL::ComPtr<ID3D12Resource> allocate_committed(ID3D12Device& device, D3D12_RESOURCE_DESC const& desc, D3D12_HEAP_TYPE const heap,
                                                          D3D12_RESOURCE_STATES const state, D3D12_CLEAR_VALUE const* clear,
                                                          wchar_t const* name, MemorySubsystem const subsystem, char const* operation,
                                                          bool optional) {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Resource.CreateCommitted", diagnostics::Category::Memory);
    D3D12_HEAP_PROPERTIES const            properties{.Type = heap,
                                                      .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                                      .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
                                                      .CreationNodeMask = 1U,
                                                      .VisibleNodeMask = 1U};
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
    auto const hr = device.CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, state, clear, IID_PPV_ARGS(&resource));
    if (optional && hr == E_OUTOFMEMORY) {
        return {};
    }
    check(hr, operation);
    if (name != nullptr) {
        check(resource->SetName(name), "Name GPU resource");
    }
    track_resource(device, *resource.Get(), desc, heap, name, subsystem);
    return resource;
}
}

Microsoft::WRL::ComPtr<ID3D12Resource> create_committed_resource(ID3D12Device& device, D3D12_RESOURCE_DESC const& desc,
                                                                 D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state,
                                                                 D3D12_CLEAR_VALUE const* clear, wchar_t const* name,
                                                                 MemorySubsystem subsystem, char const* operation) {
    return allocate_committed(device, desc, heap, state, clear, name, subsystem, operation, false);
}

Microsoft::WRL::ComPtr<ID3D12Resource> create_optional_resource(Device& owner, D3D12_RESOURCE_DESC const& preferred,
                                                                D3D12_RESOURCE_STATES state, wchar_t const* name, MemorySubsystem subsystem,
                                                                D3D12_RESOURCE_DESC const* reduced) {
    auto&      device = owner.native();
    auto const demand = [&](D3D12_RESOURCE_DESC const& desc) {
        auto const size = device.GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
        if (!size || size == std::numeric_limits<std::uint64_t>::max()) {
            throw std::invalid_argument("Invalid optional GPU resource description.");
        }
        return MemoryDemand{size};
    };
    auto const request = demand(preferred);
    auto const fallback = reduced ? std::optional{demand(*reduced)} : std::nullopt;
    // Serialize only optional growth, from a fresh DXGI sample through allocation.
    // The resource ledger uses a different lock and may run inside CreateCommittedResource.
    std::scoped_lock lock(admission_mutex(device));
    auto const       budget = owner.video_memory_budget();
    auto const       choice = plan_admission(budget, owner.optional_growth_limit(), request, fallback);
    auto const       finish = [&](AdmissionResult result, std::uint64_t charged) {
        record_admission(device, result, request.backing, charged, true);
        if (graphics_diagnostics_options().resource_events) {
            auto const reason = admission_name(result);
            auto       event =
                diagnostics::make_event(diagnostics::EventKind::Instant, diagnostics::Category::Memory, "GPU.Memory.Admission", reason);
            if (name) {
                event.detail[reason.size()] = ' ';
                auto const offset = reason.size() + 1U;
                if (!WideCharToMultiByte(CP_UTF8, 0, name, -1, event.detail.data() + offset, static_cast<int>(event.detail.size() - offset),
                                         nullptr, nullptr)) {
                    event.detail[reason.size()] = 0;
                    event.text_truncated = true;
                }
            }
            event.payload = {request.backing, charged, budget ? budget->usage_bytes : 0U, budget ? budget->budget_bytes : 0U};
            event.value = static_cast<double>(charged);
            diagnostics::set_unit(event, "charged_bytes");
            static_cast<void>(diagnostics::record(event));
        }
    };
    if (!choice.growth) {
        finish(choice.result, 0);
        return {};
    }
    record_admission(device, choice.result, request.backing, choice.growth, false);
    try {
        auto const& desc = choice.result == AdmissionResult::Reduced ? *reduced : preferred;
        auto        resource = allocate_committed(device, desc, D3D12_HEAP_TYPE_DEFAULT, state, nullptr, name, subsystem,
                                                  "Create optional GPU resource", true);
        finish(resource ? choice.result : AdmissionResult::AllocationFailed, resource ? choice.growth : 0);
        return resource;
    } catch (...) {
        finish(AdmissionResult::AllocationFailed, 0);
        throw;
    }
}

D3D12_RESOURCE_DESC buffer_description(std::uint64_t size, D3D12_RESOURCE_FLAGS flags) {
    return {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
            .Alignment = 0U,
            .Width = size,
            .Height = 1U,
            .DepthOrArraySize = 1U,
            .MipLevels = 1U,
            .Format = DXGI_FORMAT_UNKNOWN,
            .SampleDesc = {.Count = 1U, .Quality = 0U},
            .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
            .Flags = flags};
}

Microsoft::WRL::ComPtr<ID3D12Resource> create_buffer(ID3D12Device& device, std::uint64_t const size, D3D12_HEAP_TYPE const heap,
                                                     D3D12_RESOURCE_STATES const state, wchar_t const* name,
                                                     MemorySubsystem const subsystem, D3D12_RESOURCE_FLAGS const flags) {
    if (size == 0U) {
        throw std::invalid_argument("A GPU buffer must contain at least one byte.");
    }
    if (heap == D3D12_HEAP_TYPE_DEFAULT && state != D3D12_RESOURCE_STATE_COMMON) {
        throw std::invalid_argument("DEFAULT buffers must be created in the COMMON state.");
    }
    if (heap == D3D12_HEAP_TYPE_UPLOAD && state != D3D12_RESOURCE_STATE_GENERIC_READ) {
        throw std::invalid_argument("Upload buffers require the GENERIC_READ state.");
    }
    if (heap == D3D12_HEAP_TYPE_READBACK && state != D3D12_RESOURCE_STATE_COPY_DEST) {
        throw std::invalid_argument("Readback buffers require the COPY_DEST state.");
    }
    auto const desc = buffer_description(size, flags);
    return create_committed_resource(device, desc, heap, state, nullptr, name, subsystem, "Create GPU buffer");
}

Microsoft::WRL::ComPtr<ID3D12Resource> create_texture_2d(ID3D12Device& device, unsigned const width, unsigned const height,
                                                         DXGI_FORMAT const format, D3D12_RESOURCE_FLAGS const flags,
                                                         D3D12_RESOURCE_STATES const state, D3D12_CLEAR_VALUE const* clear,
                                                         wchar_t const* name, MemorySubsystem const subsystem, unsigned const mip_levels) {
    if (width == 0U || height == 0U || mip_levels == 0U || mip_levels > max_texture_mip_levels) {
        throw std::invalid_argument("A texture requires nonzero dimensions and a supported mip count.");
    }
    D3D12_RESOURCE_DESC const desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                   .Alignment = 0U,
                                   .Width = width,
                                   .Height = height,
                                   .DepthOrArraySize = 1U,
                                   .MipLevels = static_cast<UINT16>(mip_levels),
                                   .Format = format,
                                   .SampleDesc = {.Count = 1U, .Quality = 0U},
                                   .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                   .Flags = flags};
    return create_committed_resource(device, desc, D3D12_HEAP_TYPE_DEFAULT, state, clear, name, subsystem, "Create 2D texture");
}
} // namespace tajs::graphics
