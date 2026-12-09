#include "engine/graphics/diagnostics/resource_events.h"

#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/diagnostics/options.h"

#include <atomic>
#include <limits>
#include <new>

namespace tajs::graphics {
namespace {
constexpr GUID resource_identity_guid{0x69189d96, 0x6723, 0x41ac, {0x8e, 0x88, 0x23, 0x35, 0xd3, 0xaa, 0x72, 0x82}};
constexpr GUID resource_lifetime_guid{0x542a416e, 0xe9a4, 0x47ac, {0x9c, 0x25, 0xeb, 0xa2, 0x5b, 0x4e, 0x32, 0x76}};

// SetPrivateDataInterface gives the resource sole ownership of this observer.
// It deliberately holds no resource/device pointer, avoiding a COM cycle and
// reporting final native destruction rather than an arbitrary ComPtr release.
class Lifetime final : public IUnknown {
public:
    explicit Lifetime(diagnostics::Event metadata) : metadata_(metadata) {}
    void attached() noexcept { attached_ = true; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override {
        if (!output)
            return E_POINTER;
        *output = nullptr;
        if (iid != __uuidof(IUnknown))
            return E_NOINTERFACE;
        *output = static_cast<IUnknown*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1, std::memory_order_relaxed) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto const remaining = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (remaining == 0)
            delete this;
        return remaining;
    }

private:
    ~Lifetime() {
        if (!attached_ || !graphics_diagnostics_options().resource_events)
            return;
        auto event = diagnostics::make_event(diagnostics::EventKind::Resource, diagnostics::Category::Memory, "GPU.Resource.FinalRelease");
        event.related_id = metadata_.related_id;
        event.payload = metadata_.payload;
        event.detail = metadata_.detail;
        event.value = metadata_.value;
        diagnostics::set_unit(event, "allocated_bytes");
        static_cast<void>(diagnostics::record(event));
    }
    std::atomic<ULONG> refs_{1};
    diagnostics::Event metadata_;
    bool               attached_ = false;
};
}

void track_resource(ID3D12Device& device, ID3D12Resource& resource, D3D12_RESOURCE_DESC const& desc, D3D12_HEAP_TYPE heap,
                    wchar_t const* name) noexcept {
    if (!graphics_diagnostics_options().resource_events)
        return;
    auto event = diagnostics::make_event(diagnostics::EventKind::Resource, diagnostics::Category::Memory, "GPU.Resource.Create");
    event.related_id = diagnostics::next_id();
    if (name) {
        auto const copied =
            WideCharToMultiByte(CP_UTF8, 0, name, -1, event.detail.data(), static_cast<int>(event.detail.size()), nullptr, nullptr);
        if (!copied)
            diagnostics::set_detail(event, "Resource name unavailable or too long");
    }
    auto const allocation = device.GetResourceAllocationInfo(0, 1, &desc);
    event.status =
        allocation.SizeInBytes == std::numeric_limits<std::uint64_t>::max() ? diagnostics::Status::Unsupported : diagnostics::Status::Valid;
    event.payload = {event.status == diagnostics::Status::Valid ? allocation.SizeInBytes : 0, desc.Width, static_cast<std::uint64_t>(heap),
                     static_cast<std::uint64_t>(desc.Format)};
    event.value = static_cast<double>(event.payload[0]);
    diagnostics::set_unit(event, "allocated_bytes");
    auto* lifetime = new (std::nothrow) Lifetime(event);
    if (!lifetime)
        return;
    HRESULT const identity = resource.SetPrivateData(resource_identity_guid, sizeof(event.related_id), &event.related_id);
    HRESULT const attached = SUCCEEDED(identity) ? resource.SetPrivateDataInterface(resource_lifetime_guid, lifetime) : identity;
    if (SUCCEEDED(attached)) {
        lifetime->attached();
        static_cast<void>(diagnostics::record(event));
    } else {
        static_cast<void>(resource.SetPrivateData(resource_identity_guid, 0, nullptr));
    }
    lifetime->Release();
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
