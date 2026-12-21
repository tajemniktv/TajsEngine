#include "engine/graphics/resources/resource.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/core/log.h"
#include "engine/graphics/diagnostics/resource_events.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include <format>

#include <stdexcept>

namespace tajs::graphics {
#ifdef TAJS_WITH_NATIVE_TESTS
namespace test_hooks {
namespace {
struct RequiredAllocationFault {
    ID3D12Device*   device = nullptr;
    MemorySubsystem subsystem = MemorySubsystem::General;
    unsigned        matches_before_failure = 0;
};
thread_local RequiredAllocationFault required_allocation_fault;
}

void fail_required_allocation(ID3D12Device& device, MemorySubsystem subsystem, unsigned matches_before_failure) noexcept {
    required_allocation_fault = {&device, subsystem, matches_before_failure};
}

bool clear_required_allocation_fault() noexcept {
    bool const pending = required_allocation_fault.device != nullptr;
    required_allocation_fault = {};
    return pending;
}

static bool consume_required_allocation_fault(ID3D12Device& device, MemorySubsystem subsystem) noexcept {
    auto& fault = required_allocation_fault;
    if (fault.device != &device || fault.subsystem != subsystem) {
        return false;
    }
    if (fault.matches_before_failure) {
        --fault.matches_before_failure;
        return false;
    }
    return clear_required_allocation_fault();
}
}
#endif

namespace {
Microsoft::WRL::ComPtr<ID3D12Resource> allocate_native(ID3D12Device& device, D3D12_RESOURCE_DESC const& desc, D3D12_HEAP_TYPE const heap,
                                                       D3D12_RESOURCE_STATES const state, D3D12_CLEAR_VALUE const* clear,
                                                       wchar_t const* name, MemorySubsystem const subsystem, char const* operation,
                                                       AllocationMode mode, AdmissionResult* residency_denial = nullptr) {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Resource.Create", diagnostics::Category::Memory);
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
    auto                                   hr = E_OUTOFMEMORY;
#ifdef TAJS_WITH_NATIVE_TESTS
    if (mode != AllocationMode::Required || !test_hooks::consume_required_allocation_fault(device, subsystem))
#endif
    {
        hr = allocate_resource(device, desc, heap, state, clear, name, subsystem, mode, resource, residency_denial);
    }
    if (mode != AllocationMode::Required && hr == E_OUTOFMEMORY) {
        return {};
    }
    if (FAILED(hr)) {
        auto const context = std::format("{} (width {}, height {}, heap {}, HRESULT 0x{:08X}).", operation, desc.Width, desc.Height,
                                         static_cast<unsigned>(heap), static_cast<unsigned>(hr));
        check_device_removed(device, context.c_str());
        if (hr == E_OUTOFMEMORY) {
            core::log(core::LogLevel::Error, "d3d12", context);
            throw GpuResourceOutOfMemory(heap, context);
        }
    }
    check(hr, operation);
    if (name != nullptr) {
        check(resource->SetName(name), "Name GPU resource");
    }

    return resource;
}
}

Microsoft::WRL::ComPtr<ID3D12Resource> create_gpu_resource(ID3D12Device& device, D3D12_RESOURCE_DESC const& desc, D3D12_HEAP_TYPE heap,
                                                           D3D12_RESOURCE_STATES state, D3D12_CLEAR_VALUE const* clear, wchar_t const* name,
                                                           MemorySubsystem subsystem, char const* operation) {
    return allocate_native(device, desc, heap, state, clear, name, subsystem, operation, AllocationMode::Required);
}

Microsoft::WRL::ComPtr<ID3D12Resource> create_optional_resource(Device& owner, D3D12_RESOURCE_DESC const& preferred,
                                                                D3D12_RESOURCE_STATES state, wchar_t const* name, MemorySubsystem subsystem,
                                                                D3D12_RESOURCE_DESC const* reduced, D3D12_CLEAR_VALUE const* clear,
                                                                std::uint64_t* group_remaining, bool tiled_mesh_page,
                                                                AdmissionResult* outcome) {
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
    // Keep the device admission lock across all placement and growth attempts.
    // The resource ledger uses a different lock and may run inside allocation.
    std::scoped_lock lock(admission_mutex(device));
    auto const       budget = owner.video_memory_budget();
    auto const       cap = group_remaining ? std::min(*group_remaining, owner.optional_growth_limit()) : owner.optional_growth_limit();
    auto const       finish = [&](AdmissionResult result, std::uint64_t charged) {
        if (outcome)
            *outcome = result;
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
    if (!owner.optional_resources_enabled()) {
        finish(AdmissionResult::Deferred, 0);
        return {};
    }
    auto residency_denial = AdmissionResult::None;
    // A real allocation is the only reliable fit test for an aligned range.
    // Hold that range through publication. Never infer reuse from free bytes.
    auto attempt = [&](D3D12_RESOURCE_DESC const& desc, MemoryDemand cost, bool smaller) {
        auto       choice = plan_admission(budget, cap, cost);
        auto const accepted = smaller ? AdmissionResult::Reduced
                                      : (budget && budget->budget_bytes ? AdmissionResult::Preferred : AdmissionResult::Unmeasured);
        auto       allocate = [&](AllocationMode mode) {
            return allocate_native(device, desc, D3D12_HEAP_TYPE_DEFAULT, state, clear, name, subsystem, "Create optional GPU resource",
                                   mode, &residency_denial);
        };
        auto resource = allocate(AllocationMode::ExistingBlock);
        if (!resource && tiled_mesh_page && subsystem == MemorySubsystem::MeshPages)
            resource = allocate(AllocationMode::ExistingTiles);
        if (resource) {
            finish(accepted, 0);
            return resource;
        }
        if (choice.growth) {
            record_admission(device, accepted, request.backing, choice.growth, false);
            resource = allocate(AllocationMode::Dedicated);
            if (resource) {
                if (group_remaining)
                    *group_remaining -= choice.growth;
                finish(accepted, choice.growth);
            } else {
                record_admission(device, accepted, request.backing, 0, false);
            }
        }
        return resource;
    };
    try {
        if (auto preferred_resource = attempt(preferred, request, false))
            return preferred_resource;
        if (reduced)
            if (auto smaller = attempt(*reduced, *fallback, true))
                return smaller;
        if (residency_denial != AdmissionResult::None) {
            record_residency_denial(device, subsystem, residency_denial);
            finish(residency_denial, 0);
        } else {
            auto const choice = plan_admission(budget, cap, request, fallback);
            finish(choice.growth ? AdmissionResult::AllocationFailed : choice.result, 0);
        }
        return {};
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
    return create_gpu_resource(device, desc, heap, state, nullptr, name, subsystem, "Create GPU buffer");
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
    return create_gpu_resource(device, desc, D3D12_HEAP_TYPE_DEFAULT, state, clear, name, subsystem, "Create 2D texture");
}
} // namespace tajs::graphics
