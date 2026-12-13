#include "engine/graphics/diagnostics/resource_events.h"

#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/diagnostics/options.h"

#include <wrl/implements.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <utility>

namespace tajs::graphics {
namespace {
constexpr GUID          resource_identity_guid{0x69189d96, 0x6723, 0x41ac, {0x8e, 0x88, 0x23, 0x35, 0xd3, 0xaa, 0x72, 0x82}};
constexpr GUID          resource_lifetime_guid{0x542a416e, 0xe9a4, 0x47ac, {0x9c, 0x25, 0xeb, 0xa2, 0x5b, 0x4e, 0x32, 0x76}};
constexpr GUID          device_memory_guid{0x1e02f191, 0x65fe, 0x4467, {0xa8, 0x7d, 0x6e, 0x5c, 0x68, 0x85, 0x73, 0x74}};
constexpr std::uint64_t unknown_size = std::numeric_limits<std::uint64_t>::max();
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using ComObject = Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IUnknown>;

class DeviceMemory final : public ComObject {
public:
    std::mutex admission;

    void record_admission(AdmissionResult result, std::uint64_t requested, std::uint64_t growth, bool complete) {
        std::scoped_lock lock(mutex_);
        auto&            stats = stats_.admission;
        stats.reserved_growth_bytes = complete ? 0 : growth;
        if (complete) {
            stats.last = result;
            stats.requested_bytes = requested;
            stats.charged_bytes = growth;
            stats.peak_requested_bytes = std::max(stats.peak_requested_bytes, requested);
            stats.peak_growth_bytes = std::max(stats.peak_growth_bytes, growth);
            stats.reductions += result == AdmissionResult::Reduced;
            stats.denials += growth == 0;
        }
    }

    void retirement(MemorySubsystem group, std::uint64_t size, unsigned& holds, bool acquire) {
        std::scoped_lock lock(mutex_);
        // The same backing may appear in several views or submission slots.
        auto const previously_held = holds != 0;
        if (acquire) {
            ++holds;
        } else {
            --holds;
        }
        if (previously_held != (holds != 0)) {
            for (auto* stats : {&stats_.total, &stats_.subsystems[static_cast<std::size_t>(group)]}) {
                if (acquire) {
                    stats->pending_retirement_bytes += size;
                } else {
                    stats->pending_retirement_bytes -= size;
                }
            }
        }
    }

    void allocated(MemorySubsystem const group, std::uint64_t const size, bool const retained) {
        std::scoped_lock lock(mutex_);
        for (auto* stats : {&stats_.total, &stats_.subsystems[static_cast<std::size_t>(group)]}) {
            ++stats->allocation_count;
            if (!retained || size == unknown_size) {
                ++stats->unmeasured_allocations;
            }
            if (retained) {
                ++stats->live_allocations;
                stats->allocated_bytes += size == unknown_size ? 0U : size;
                stats->peak_allocated_bytes = std::max(stats->peak_allocated_bytes, stats->allocated_bytes);
            }
        }
    }

    void released(MemorySubsystem const group, std::uint64_t const size) {
        std::scoped_lock lock(mutex_);
        for (auto* stats : {&stats_.total, &stats_.subsystems[static_cast<std::size_t>(group)]}) {
            --stats->live_allocations;
            stats->allocated_bytes -= size == unknown_size ? 0U : size;
        }
    }

    GpuMemorySnapshot sample(std::optional<VideoMemoryBudget> const local, std::optional<VideoMemoryBudget> const nonlocal) {
        std::scoped_lock lock(mutex_);
        stats_.local = sample_segment(local, local_peak_);
        stats_.nonlocal = sample_segment(nonlocal, nonlocal_peak_);
        return stats_;
    }

private:
    static std::optional<VideoMemorySample> sample_segment(std::optional<VideoMemoryBudget> const budget, std::uint64_t& peak) {
        if (!budget) {
            return std::nullopt;
        }
        peak = std::max(peak, budget->usage_bytes);
        return VideoMemorySample{*budget, peak};
    }

    std::mutex        mutex_;
    GpuMemorySnapshot stats_{};
    std::uint64_t     local_peak_ = 0;
    std::uint64_t     nonlocal_peak_ = 0;
};

ComPtr<DeviceMemory> device_memory(ID3D12Device& device) {
    IUnknown*            pointer = nullptr;
    UINT                 bytes = sizeof(pointer);
    ComPtr<DeviceMemory> memory;
    if (SUCCEEDED(device.GetPrivateData(device_memory_guid, &bytes, &pointer))) {
        // GetPrivateData returns a reference owned by the caller.
        memory.Attach(static_cast<DeviceMemory*>(pointer));
    }
    return memory;
}

// SetPrivateDataInterface gives the resource sole ownership of this observer.
// It deliberately holds no resource/device pointer, avoiding a COM cycle and
// reporting final native destruction rather than an arbitrary ComPtr release.
class Lifetime final : public ComObject {
public:
    Lifetime(ComPtr<DeviceMemory> memory, MemorySubsystem const group, std::uint64_t const size)
        : memory_(std::move(memory)), group_(group), size_(size) {}

    void retirement(bool acquire) {
        if (memory_ && size_ != unknown_size) {
            memory_->retirement(group_, size_, retirement_holds_, acquire);
        }
    }

    void attached() {
        if (memory_) {
            memory_->allocated(group_, size_, true);
        }
        attached_ = true;
    }

    void record_creation(ID3D12Resource& resource, D3D12_RESOURCE_DESC const& desc, D3D12_HEAP_TYPE const heap,
                         wchar_t const* name) noexcept {
        std::unique_ptr<diagnostics::Event> event(new (std::nothrow) diagnostics::Event(
            diagnostics::make_event(diagnostics::EventKind::Resource, diagnostics::Category::Memory, "GPU.Resource.Create")));
        if (!event) {
            return;
        }
        event->related_id = diagnostics::next_id();
        if (name) {
            auto const copied =
                WideCharToMultiByte(CP_UTF8, 0, name, -1, event->detail.data(), static_cast<int>(event->detail.size()), nullptr, nullptr);
            if (!copied) {
                diagnostics::set_detail(*event, "Resource name unavailable or too long");
            }
        }
        event->status = size_ == unknown_size ? diagnostics::Status::Unsupported : diagnostics::Status::Valid;
        event->payload = {size_ == unknown_size ? 0U : size_, desc.Width, static_cast<std::uint64_t>(heap),
                          static_cast<std::uint64_t>(desc.Format)};
        event->value = static_cast<double>(event->payload[0]);
        diagnostics::set_unit(*event, "allocated_bytes");
        if (SUCCEEDED(resource.SetPrivateData(resource_identity_guid, sizeof(event->related_id), &event->related_id))) {
            static_cast<void>(diagnostics::record(*event));
            metadata_ = std::move(event);
        }
    }

    ~Lifetime() override {
        if (attached_ && memory_) {
            memory_->released(group_, size_);
        }
        if (!metadata_ || !graphics_diagnostics_options().resource_events) {
            return;
        }
        auto event = diagnostics::make_event(diagnostics::EventKind::Resource, diagnostics::Category::Memory, "GPU.Resource.FinalRelease");
        event.related_id = metadata_->related_id;
        event.payload = metadata_->payload;
        event.detail = metadata_->detail;
        event.value = metadata_->value;
        event.status = metadata_->status;
        diagnostics::set_unit(event, "allocated_bytes");
        static_cast<void>(diagnostics::record(event));
    }

private:
    unsigned                            retirement_holds_ = 0;
    ComPtr<DeviceMemory>                memory_;
    MemorySubsystem                     group_;
    std::uint64_t                       size_;
    std::unique_ptr<diagnostics::Event> metadata_;
    bool                                attached_ = false;
};
}

HRESULT initialize_resource_accounting(ID3D12Device& device) {
    // D3D12CreateDevice can return the same native device to multiple engine owners.
    static std::mutex initialization;
    std::scoped_lock  lock(initialization);
    if (device_memory(device)) {
        return S_OK;
    }
    auto const memory = Make<DeviceMemory>();
    return memory ? device.SetPrivateDataInterface(device_memory_guid, memory.Get()) : E_OUTOFMEMORY;
}

GpuMemorySnapshot sample_gpu_memory(ID3D12Device& device, std::optional<VideoMemoryBudget> const local,
                                    std::optional<VideoMemoryBudget> const nonlocal) {
    auto const memory = device_memory(device);
    return memory ? memory->sample(local, nonlocal) : GpuMemorySnapshot{};
}

std::mutex& admission_mutex(ID3D12Device& device) {
    auto const memory = device_memory(device);
    if (!memory) {
        throw std::logic_error("GPU memory accounting is unavailable for admission.");
    }
    return memory->admission;
}

void record_admission(ID3D12Device& device, AdmissionResult result, std::uint64_t requested, std::uint64_t growth, bool complete) {
    if (auto const memory = device_memory(device)) {
        memory->record_admission(result, requested, growth, complete);
    }
}

void track_retirement_hold(ID3D12Resource& resource, bool acquire) noexcept {
    IUnknown* pointer = nullptr;
    UINT      bytes = sizeof(pointer);
    if (SUCCEEDED(resource.GetPrivateData(resource_lifetime_guid, &bytes, &pointer)) && pointer) {
        ComPtr<Lifetime> lifetime;
        lifetime.Attach(static_cast<Lifetime*>(pointer));
        lifetime->retirement(acquire);
    }
}

void track_resource(ID3D12Device& device, ID3D12Resource& resource, D3D12_RESOURCE_DESC const& desc, D3D12_HEAP_TYPE heap,
                    wchar_t const* name, MemorySubsystem const subsystem) noexcept {
    auto const memory = device_memory(device);
    bool const record_events = graphics_diagnostics_options().resource_events;
    if (!memory && !record_events) {
        return;
    }
    auto const size = device.GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
    auto const lifetime = Make<Lifetime>(memory, subsystem, size);
    if (lifetime && SUCCEEDED(resource.SetPrivateDataInterface(resource_lifetime_guid, lifetime.Get()))) {
        lifetime->attached();
        if (record_events) {
            lifetime->record_creation(resource, desc, heap, name);
        }
    } else if (memory) {
        memory->allocated(subsystem, size, false);
    }
}

std::uint64_t resource_diagnostics_id(ID3D12Resource& resource) noexcept {
    std::uint64_t id = 0;
    UINT          bytes = sizeof(id);
    if (FAILED(resource.GetPrivateData(resource_identity_guid, &bytes, &id)))
        return 0;
    return id;
}

void record_resource_retirement(ID3D12Resource& resource, std::uint64_t recording_id, std::uint64_t fence_value,
                                std::uint64_t queue_id) noexcept {
    if (!graphics_diagnostics_options().resource_events)
        return;
    auto const id = resource_diagnostics_id(resource);
    if (!id)
        return;
    auto event = diagnostics::make_event(diagnostics::EventKind::Resource, diagnostics::Category::Memory, "GPU.Resource.Retire",
                                         "GPU completion joins GPU.Submission.Terminal by recording ID or queue and fence value");
    event.related_id = id;
    event.parent_id = recording_id;
    event.payload[0] = fence_value;
    event.payload[1] = queue_id;
    static_cast<void>(diagnostics::record(event));
}
} // namespace tajs::graphics
