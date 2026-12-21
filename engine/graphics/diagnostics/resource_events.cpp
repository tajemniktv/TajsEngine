#include "engine/graphics/diagnostics/resource_events.h"

#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/d3d12/device.h"

#include "engine/graphics/memory/admission.h"
#include <wrl/implements.h>
#include <D3D12MemAlloc.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tajs::graphics {
class ResourceAllocator {
public:
    Microsoft::WRL::ComPtr<D3D12MA::Allocator> allocator;
    std::atomic_uint                           frame{};
};
namespace {
constexpr GUID          resource_identity_guid{0x69189d96, 0x6723, 0x41ac, {0x8e, 0x88, 0x23, 0x35, 0xd3, 0xaa, 0x72, 0x82}};
constexpr GUID          resource_lifetime_guid{0x542a416e, 0xe9a4, 0x47ac, {0x9c, 0x25, 0xeb, 0xa2, 0x5b, 0x4e, 0x32, 0x76}};
constexpr GUID          device_memory_guid{0x1e02f191, 0x65fe, 0x4467, {0xa8, 0x7d, 0x6e, 0x5c, 0x68, 0x85, 0x73, 0x74}};
constexpr std::uint64_t pool_block_bytes = 16ULL << 20;
constexpr std::uint64_t unknown_size = std::numeric_limits<std::uint64_t>::max();
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using ComObject = Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IUnknown>;

constexpr bool streaming_subsystem(MemorySubsystem group) {
    return group == MemorySubsystem::MeshPages || group == MemorySubsystem::Materials;
}

class DeviceMemory final : public ComObject {
public:
    std::atomic<std::weak_ptr<ResourceAllocator>> allocator;
    std::mutex                                    admission;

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
            if (!growth &&
                (result == AdmissionResult::Preferred || result == AdmissionResult::Reduced || result == AdmissionResult::Unmeasured))
                ++stats.reuses;
            stats.denials +=
                result == AdmissionResult::Deferred || result == AdmissionResult::Impossible || result == AdmissionResult::AllocationFailed;
        }
    }

    void set_streaming_limit(std::uint64_t bytes) {
        std::scoped_lock admission_lock(admission);
        std::scoped_lock lock(mutex_);
        stats_.streaming.limit_bytes = bytes;
    }

    AdmissionResult admit_streaming(std::uint64_t bytes) {
        std::scoped_lock lock(mutex_);
        auto const&      stream = stats_.streaming;
        if (bytes > stream.limit_bytes) {
            return AdmissionResult::Impossible;
        }
        if (bytes > stream.limit_bytes - std::min(stream.limit_bytes, stream.allocated_bytes)) {
            return AdmissionResult::Deferred;
        }
        return AdmissionResult::Preferred;
    }

    void record_streaming_denial(AdmissionResult result) {
        std::scoped_lock lock(mutex_);
        ++stats_.streaming.denials;
        stats_.streaming.deferred += result == AdmissionResult::Deferred;
    }

    void retirement(MemorySubsystem group, std::uint64_t size, std::uint64_t const& mapped_bytes, unsigned& holds, bool acquire,
                    bool streaming) {
        std::scoped_lock lock(mutex_);
        // The same backing may appear in several views or submission slots.
        auto const previously_held = holds != 0;
        if (acquire) {
            ++holds;
        } else {
            --holds;
        }
        if (previously_held != (holds != 0))
            adjust_pending(group, size + mapped_bytes, acquire, streaming);
    }

    void extend_mapped_backing(MemorySubsystem group, std::uint64_t size, std::uint64_t& mapped_bytes, unsigned const& holds,
                               bool streaming) {
        std::scoped_lock lock(mutex_);
        mapped_bytes += size;
        if (holds)
            adjust_pending(group, size, true, streaming);
    }

    void allocated(MemorySubsystem const group, std::uint64_t const size, bool const retained, bool const dedicated_heap, bool streaming) {
        std::scoped_lock lock(mutex_);
        if (dedicated_heap) {
            stats_.backing_bytes += size;
            ++stats_.block_count;
        }
        if (streaming) {
            auto& stream = stats_.streaming;
            stream.allocated_bytes += size;
            stream.peak_allocated_bytes = std::max(stream.peak_allocated_bytes, stream.allocated_bytes);
        }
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

    void released(MemorySubsystem const group, std::uint64_t const size, bool const dedicated_heap, bool streaming) {
        std::scoped_lock lock(mutex_);
        if (dedicated_heap) {
            stats_.backing_bytes -= size;
            --stats_.block_count;
        }
        if (streaming) {
            stats_.streaming.allocated_bytes -= size;
        }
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
    void adjust_pending(MemorySubsystem group, std::uint64_t size, bool acquire, bool streaming) {
        if (streaming) {
            auto& bytes = stats_.streaming.pending_retirement_bytes;
            if (acquire) {
                bytes += size;
            } else {
                bytes -= size;
            }
        }
        for (auto* stats : {&stats_.total, &stats_.subsystems[static_cast<std::size_t>(group)]}) {
            if (acquire)
                stats->pending_retirement_bytes += size;
            else
                stats->pending_retirement_bytes -= size;
        }
    }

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
    Lifetime(ComPtr<DeviceMemory> memory, MemorySubsystem const group, std::uint64_t const size, bool const dedicated_heap,
             bool const streaming)
        : memory_(std::move(memory)), group_(group), size_(size), dedicated_heap_(dedicated_heap), streaming_(streaming) {}

    std::shared_ptr<ResourceAllocator> owner;
    ComPtr<D3D12MA::Allocation>        allocation;

    // Tile allocations share the exact same lifetime as placed resources,
    // including the last command slot referencing an evicted generation.
    std::vector<ComPtr<D3D12MA::Allocation>> tiles;
    bool                                     mapped = false;
    unsigned                                 texture_tiles = 0;
    std::vector<ComPtr<ID3D12Heap>>          texture_heaps;

    void retirement(bool acquire) {
        if (memory_ && size_ != unknown_size) {
            memory_->retirement(group_, size_, mapped_bytes_, retirement_holds_, acquire, streaming_);
        }
    }

    [[nodiscard]] MemorySubsystem group() const { return group_; }

    void extend_mapped_backing(std::uint64_t size) {
        if (memory_)
            memory_->extend_mapped_backing(group_, size, mapped_bytes_, retirement_holds_, streaming_);
    }

    void attached() {
        if (memory_) {
            memory_->allocated(group_, size_, true, dedicated_heap_, streaming_);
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
        if (streaming_) {
            allocation.Reset();
            tiles.clear();
            texture_heaps.clear();
        }
        if (attached_ && memory_) {
            memory_->released(group_, size_, dedicated_heap_, streaming_);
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
    std::uint64_t                       mapped_bytes_ = 0;
    ComPtr<DeviceMemory>                memory_;
    MemorySubsystem                     group_;
    std::uint64_t                       size_;
    bool                                dedicated_heap_;
    bool                                streaming_;
    std::unique_ptr<diagnostics::Event> metadata_;
    bool                                attached_ = false;
};
}

void advance_allocator_frame(ResourceAllocator& owner) {
    // D3D12MA refreshes cached DXGI budgets on this call. Count presentations
    // across all wrappers, independently of command queue fence sequences.
    owner.allocator->SetCurrentFrameIndex(++owner.frame);
}

std::shared_ptr<ResourceAllocator> initialize_resource_accounting(ID3D12Device& device, IDXGIAdapter& adapter) {
    static std::mutex initialization;
    std::scoped_lock  lock(initialization);
    auto              memory = device_memory(device);
    if (!memory) {
        memory = Make<DeviceMemory>();
        if (!memory || FAILED(device.SetPrivateDataInterface(device_memory_guid, memory.Get())))
            throw std::runtime_error("Initialize GPU ledger");
    }
    if (auto existing = memory->allocator.load().lock())
        return existing;
    auto                    result = std::make_shared<ResourceAllocator>();
    D3D12MA::ALLOCATOR_DESC desc{};
    desc.pDevice = &device;
    desc.pAdapter = &adapter;
    desc.PreferredBlockSize = pool_block_bytes;
    desc.Flags = D3D12MA::ALLOCATOR_FLAG_DONT_PREFER_SMALL_BUFFERS_COMMITTED;
    if (FAILED(D3D12MA::CreateAllocator(&desc, &result->allocator)))
        throw std::runtime_error("Initialize D3D12 memory allocator");
    memory->allocator.store(result);
    return result;
}

GpuMemorySnapshot sample_gpu_memory(ID3D12Device& device, std::optional<VideoMemoryBudget> const local,
                                    std::optional<VideoMemoryBudget> const nonlocal) {
    auto const memory = device_memory(device);
    if (!memory)
        return {};
    auto snapshot = memory->sample(local, nonlocal);
    if (auto owner = memory->allocator.load().lock()) {
        D3D12MA::Budget gpu{}, cpu{};
        owner->allocator->GetBudget(&gpu, &cpu);
        snapshot.backing_bytes += gpu.Stats.BlockBytes + cpu.Stats.BlockBytes;
        snapshot.block_count += gpu.Stats.BlockCount + cpu.Stats.BlockCount;
    }
    return snapshot;
}

void set_streaming_allocation_limit(ID3D12Device& device, std::uint64_t bytes) {
    if (auto const memory = device_memory(device)) {
        memory->set_streaming_limit(bytes);
    }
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

void record_streaming_denial(ID3D12Device& device, AdmissionResult result) {
    if (auto const memory = device_memory(device)) {
        memory->record_streaming_denial(result);
    }
}

namespace {
ComPtr<Lifetime> resource_lifetime(ID3D12Resource& resource) noexcept {
    IUnknown*        pointer = nullptr;
    UINT             bytes = sizeof(pointer);
    ComPtr<Lifetime> result;
    if (SUCCEEDED(resource.GetPrivateData(resource_lifetime_guid, &bytes, &pointer)))
        result.Attach(static_cast<Lifetime*>(pointer));
    return result;
}
}

void track_retirement_hold(ID3D12Resource& resource, bool acquire) noexcept {
    if (auto owner = resource_lifetime(resource))
        owner->retirement(acquire);
}

unsigned reserved_buffer_tiles(ID3D12Resource& resource) noexcept {
    auto owner = resource_lifetime(resource);
    return owner ? static_cast<unsigned>(owner->tiles.size()) : 0U;
}

void map_reserved_buffer(ID3D12CommandQueue& queue, ID3D12Resource& resource) noexcept {
    auto owner = resource_lifetime(resource);
    if (!owner || owner->tiles.empty() || owner->mapped)
        return;
    // Each promotion receives a new virtual range. Never overwrite mappings
    // of a published resource, even if a newer frame no longer selects it.
    constexpr UINT64 tile = D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES;
    for (UINT first = 0; first < owner->tiles.size();) {
        auto&      allocation = owner->tiles[first];
        auto*      heap = allocation->GetHeap();
        auto const offset = static_cast<UINT>(allocation->GetOffset() / tile);
        UINT       end = first + 1;
        while (end < owner->tiles.size() && owner->tiles[end]->GetHeap() == heap &&
               owner->tiles[end]->GetOffset() == allocation->GetOffset() + (end - first) * tile)
            ++end;
        D3D12_TILED_RESOURCE_COORDINATE const origin{first, 0, 0, 0};
        D3D12_TILE_REGION_SIZE const          region{end - first, FALSE, 0, 0, 0};
        queue.UpdateTileMappings(&resource, 1, &origin, &region, heap, 1, nullptr, &offset, &region.NumTiles, D3D12_TILE_MAPPING_FLAG_NONE);
        first = end;
    }
    owner->mapped = true;
}

// Every prefix owns a contiguous heap. Attach accounting to the heap and
// retain it with the native texture through descriptor and queue retirement.
ID3D12Heap* extend_texture_tiles(Device& device, ID3D12Resource& resource, unsigned previous, unsigned count, MemorySubsystem subsystem,
                                 bool& capacity_deferred) {
    auto&            native = device.native();
    std::scoped_lock lock(admission_mutex(native));
    auto             owner = resource_lifetime(resource);
    // A discarded pending promotion can have mapped more than the current SRV.
    // Never overwrite those mappings from an older generation.
    if ((owner ? owner->texture_tiles : 0U) != previous || !device.optional_resources_enabled())
        return nullptr;
    auto const bytes = UINT64(count) * D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES;
    auto const group = owner ? owner->group() : subsystem;
    auto const streaming = streaming_subsystem(group);
    auto const memory = device_memory(native);
    if (streaming) {
        auto const result = memory->admit_streaming(bytes);
        if (result != AdmissionResult::Preferred) {
            memory->record_streaming_denial(result);
            capacity_deferred = result == AdmissionResult::Deferred;
            memory->record_admission(result, bytes, 0, true);
            return nullptr;
        }
    }
    auto const choice = plan_admission(device.video_memory_budget(), device.optional_growth_limit(), {bytes});
    if (!choice.growth) {
        capacity_deferred = choice.result == AdmissionResult::Deferred;
        record_admission(native, choice.result, bytes, 0, true);
        return nullptr;
    }
    D3D12_HEAP_DESC desc{};
    desc.SizeInBytes = bytes;
    desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    desc.Properties.CreationNodeMask = desc.Properties.VisibleNodeMask = 1;
    desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
    ComPtr<ID3D12Heap> heap;
    auto const         hr = native.CreateHeap(&desc, IID_PPV_ARGS(&heap));
    if (hr == E_OUTOFMEMORY) {
        record_admission(native, AdmissionResult::AllocationFailed, bytes, 0, true);
        return nullptr;
    }
    check(hr, "Allocate mip tiles");
    if (!owner) {
        owner = Make<Lifetime>(memory, group, 0, false, streaming);
        if (!owner)
            throw std::bad_alloc();
        check(resource.SetPrivateDataInterface(resource_lifetime_guid, owner.Get()), "Attach texture mappings");
        owner->attached();
    }
    // Keep every heap in the group's original accounting domain. The heap
    // owns allocation accounting, and the virtual resource owns queue holds.
    auto ledger = Make<Lifetime>(memory, group, bytes, true, streaming);
    if (!ledger)
        throw std::bad_alloc();
    check(heap->SetPrivateDataInterface(resource_lifetime_guid, ledger.Get()), "Track texture heap");
    ledger->attached();
    owner->texture_heaps.push_back(heap);
    owner->extend_mapped_backing(bytes);
    owner->texture_tiles += count;
    record_admission(native, choice.result, bytes, bytes, true);
    return heap.Get();
}

HRESULT allocate_resource(ID3D12Device& device, D3D12_RESOURCE_DESC const& desc, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state,
                          D3D12_CLEAR_VALUE const* clear, wchar_t const* name, MemorySubsystem subsystem, AllocationMode mode,
                          ComPtr<ID3D12Resource>& resource, AdmissionResult* streaming_denial) {
    auto memory = device_memory(device);
    if (!memory)
        return E_UNEXPECTED;
    auto owner = memory->allocator.load().lock();
    if (!owner)
        return E_UNEXPECTED;
    auto const streaming = mode != AllocationMode::Required && streaming_subsystem(subsystem);
    auto       admit_range = [&](std::uint64_t bytes) {
        if (!streaming) {
            return true;
        }
        auto const result = memory->admit_streaming(bytes);
        if (result == AdmissionResult::Preferred) {
            return true;
        }
        if (streaming_denial && *streaming_denial != AdmissionResult::Deferred) {
            *streaming_denial = result;
        }
        return false;
    };
    D3D12MA::ALLOCATION_DESC request{};
    request.HeapType = heap;
    // First-frame history descriptors can reference targets before a
    // producer pass runs. Preserve zero-initialized backing for RT/DS.
    if (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) {
        request.Flags = D3D12MA::ALLOCATION_FLAG_COMMITTED;
    }
    ComPtr<D3D12MA::Allocation> allocation;
    ComPtr<ID3D12Resource>      created;
    D3D12_RESOURCE_DESC1 const  description{desc.Dimension,        desc.Alignment, desc.Width,  desc.Height,
                                            desc.DepthOrArraySize, desc.MipLevels, desc.Format, desc.SampleDesc,
                                            desc.Layout,           desc.Flags,     {}};
    auto const layout = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? D3D12_BARRIER_LAYOUT_UNDEFINED : Device::texture_layout(state);
    auto       create = [&] {
        return owner->allocator->CreateResource3(&request, &description, layout, clear, 0, nullptr, &allocation, IID_PPV_ARGS(&created));
    };
    if (mode == AllocationMode::ExistingTiles) {
        // Only stitch holes that already exist. Never grow the pool or charge
        // a new heap for the sake of virtual addressing.
        constexpr UINT64 tile = D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES;
        if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || desc.Width <= tile || desc.Width > pool_block_bytes ||
            desc.Flags != D3D12_RESOURCE_FLAG_NONE || heap != D3D12_HEAP_TYPE_DEFAULT || state != D3D12_RESOURCE_STATE_COMMON ||
            owner->allocator->GetD3D12Options().TiledResourcesTier == D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED)
            return E_OUTOFMEMORY;
        auto const count = (desc.Width + tile - 1) / tile;
        if (!admit_range(count * tile)) {
            return E_OUTOFMEMORY;
        }
        auto lifetime = Make<Lifetime>(memory, subsystem, count * tile, false, streaming);
        if (!lifetime)
            return E_OUTOFMEMORY;
        lifetime->owner = owner;
        lifetime->tiles.reserve(static_cast<size_t>(count));
        request.Flags = D3D12MA::ALLOCATION_FLAG_NEVER_ALLOCATE;
        if (owner->allocator->GetD3D12Options().ResourceHeapTier == D3D12_RESOURCE_HEAP_TIER_1)
            request.ExtraHeapFlags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
        D3D12_RESOURCE_ALLOCATION_INFO const info{tile, tile};
        for (UINT64 i = 0; i < count; ++i) {
            ComPtr<D3D12MA::Allocation> range;
            auto const                  hr = owner->allocator->AllocateMemory(&request, &info, &range);
            if (FAILED(hr))
                return hr;
            lifetime->tiles.push_back(std::move(range));
        }
        ComPtr<ID3D12Device10> enhanced;
        auto                   hr = device.QueryInterface(IID_PPV_ARGS(&enhanced));
        if (FAILED(hr))
            return hr;
        hr = enhanced->CreateReservedResource2(&desc, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(&created));
        if (FAILED(hr))
            return hr;
        hr = created->SetPrivateDataInterface(resource_lifetime_guid, lifetime.Get());
        if (FAILED(hr))
            return hr;
        lifetime->attached();
        if (graphics_diagnostics_options().resource_events)
            lifetime->record_creation(*created.Get(), desc, heap, name);
        resource = std::move(created);
        return S_OK;
    }
    // Streaming can reuse existing heap slack. Opening an entire new pool
    // block here would exceed the per-resource admission reservation.
    if (mode == AllocationMode::ExistingBlock) {
        // D3D12MA drops its block vector for oversized resources. Combining
        // that with NEVER_ALLOCATE leaves no valid allocation strategy.
        if (request.Flags != D3D12MA::ALLOCATION_FLAG_NONE || device.GetResourceAllocationInfo(0, 1, &desc).SizeInBytes > pool_block_bytes)
            return E_OUTOFMEMORY;
        request.Flags = D3D12MA::ALLOCATION_FLAG_NEVER_ALLOCATE;
    } else if (mode == AllocationMode::Dedicated) {
        if (streaming && !admit_range(device.GetResourceAllocationInfo(0, 1, &desc).SizeInBytes)) {
            return E_OUTOFMEMORY;
        }
        request.Flags = D3D12MA::ALLOCATION_FLAG_COMMITTED | D3D12MA::ALLOCATION_FLAG_WITHIN_BUDGET;
    }
    auto hr = create();
    if (FAILED(hr))
        return hr;
    // Placed resources can use smaller alignment than the default query.
    // The pool-only attempt cannot open a new block, so check the allocator's
    // actual range before exposing it or recording it as live.
    auto const bytes = allocation->GetSize();
    if (!admit_range(bytes)) {
        return E_OUTOFMEMORY;
    }
    auto lifetime = Make<Lifetime>(memory, subsystem, bytes, false, streaming);
    if (!lifetime)
        return E_OUTOFMEMORY;
    // The native resource owns the range until its final release, including
    // every fence-delayed hold. Break the inverse reference before attaching.
    allocation->SetResource(nullptr);
    lifetime->owner = std::move(owner);
    lifetime->allocation = std::move(allocation);
    hr = created->SetPrivateDataInterface(resource_lifetime_guid, lifetime.Get());
    if (FAILED(hr)) {
        created.Reset();
        return hr;
    }
    lifetime->attached();
    if (graphics_diagnostics_options().resource_events)
        lifetime->record_creation(*created.Get(), desc, heap, name);
    resource = std::move(created);
    return S_OK;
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
