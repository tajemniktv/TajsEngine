#include "engine/graphics/d3d12/device.h"

#include <d3d12sdklayers.h>

#include <cstring>
#include <format>
#include <stdexcept>

namespace tajs::graphics {
namespace {
using Microsoft::WRL::ComPtr;
}

void check(HRESULT result, const char *operation) {
    if (FAILED(result)) {
        throw std::runtime_error(std::format("{} failed (HRESULT 0x{:08X}).",
                                             operation, static_cast<unsigned>(result)));
    }
}

Device::Device(HWND window, bool warp, bool validation) {
    if (validation) {
        ComPtr<ID3D12Debug1> debug;
        check(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)), "Enable D3D12 Graphics Tools");
        debug->EnableDebugLayer();
        debug->SetEnableGPUBasedValidation(TRUE);
    }

    ComPtr<IDXGIFactory6> factory;
    check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "Create DXGI factory");
    if (warp) {
        ComPtr<IDXGIAdapter> adapter;
        check(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)), "Find WARP adapter");
        check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)),
              "Create WARP device");
    } else {
        check(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)),
              "Create D3D12 device");
    }
    if (validation) {
        check(device_.As(&info_), "Get D3D12 debug messages");
    }

    const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    check(device_->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_)), "Create graphics queue");
    check(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator_)),
          "Create command allocator");
    check(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator_.Get(), nullptr,
                                     IID_PPV_ARGS(&list_)), "Create command list");
    check(list_->Close(), "Close initial command list");
    check(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "Create graphics fence");

    if (window) {
        RECT client{};
        GetClientRect(window, &client);
        const DXGI_SWAP_CHAIN_DESC1 desc{
            .Width = static_cast<UINT>(client.right),
            .Height = static_cast<UINT>(client.bottom),
            .Format = color_format,
            .SampleDesc = {1, 0},
            .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
            .BufferCount = static_cast<UINT>(back_buffers_.size()),
            .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD
        };
        ComPtr<IDXGISwapChain1> swap_chain;
        check(factory->CreateSwapChainForHwnd(queue_.Get(), window, &desc, nullptr, nullptr, &swap_chain),
              "Create viewer swap chain");
        check(factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER), "Set window association");
        check(swap_chain.As(&swap_chain_), "Get the swap chain interface");
    }

    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!fence_event_) {
        check(HRESULT_FROM_WIN32(GetLastError()), "Create fence event");
    }
}

Device::~Device() {
    CloseHandle(fence_event_);
}

ID3D12GraphicsCommandList &Device::begin() {
    check(allocator_->Reset(), "Reset command allocator");
    check(list_->Reset(allocator_.Get(), nullptr), "Reset command list");
    return *list_.Get();
}

void Device::submit(bool present_frame) {
    check(list_->Close(), "Close command list");
    ID3D12CommandList *lists[] = {list_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    if (present_frame && swap_chain_) {
        check(swap_chain_->Present(1, 0), "Present viewer frame");
    }
    // Retire both the copy and queued presentation before releasing a resized back buffer.
    check(queue_->Signal(fence_.Get(), ++fence_value_), "Signal graphics fence");
    check(fence_->SetEventOnCompletion(fence_value_, fence_event_), "Set fence completion event");
    const DWORD wait_result = WaitForSingleObject(fence_event_, 30'000);
    if (wait_result != WAIT_OBJECT_0) {
        check(device_->GetDeviceRemovedReason(), "Graphics device removed");
        throw std::runtime_error("The GPU did not complete the submitted frame.");
    }
    check(device_->GetDeviceRemovedReason(), "Graphics device removed");
    validate();
}

void Device::validate() const {
    if (!info_) {
        return;
    }
    const UINT64 count = info_->GetNumStoredMessages();
    for (UINT64 index = 0; index < count; ++index) {
        SIZE_T size = 0;
        check(info_->GetMessage(index, nullptr, &size), "Read D3D12 message size");
        std::vector<std::byte> storage(size);
        auto *message = reinterpret_cast<D3D12_MESSAGE *>(storage.data());
        check(info_->GetMessage(index, message, &size), "Read D3D12 debug message");
        if (message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
            throw std::runtime_error(std::format("D3D12 validation #{}: {}", static_cast<int>(message->ID),
                                                 message->pDescription));
        }
    }
    info_->ClearStoredMessages();
}

void Device::resize_swap_chain(unsigned width, unsigned height) {
    if (!swap_chain_ || (width == swap_width_ && height == swap_height_)) {
        return;
    }
    for (auto &buffer : back_buffers_) {
        buffer.Reset();
    }
    check(swap_chain_->ResizeBuffers(static_cast<UINT>(back_buffers_.size()), width, height,
                                     color_format, 0), "Resize swap chain");
    for (unsigned index = 0; index < back_buffers_.size(); ++index) {
        check(swap_chain_->GetBuffer(index, IID_PPV_ARGS(&back_buffers_[index])), "Get swap chain buffer");
    }
    swap_width_ = width;
    swap_height_ = height;
}

void Device::copy_to_back_buffer(ID3D12Resource &image) {
    if (!swap_chain_) {
        return;
    }
    auto &back_buffer = *back_buffers_[swap_chain_->GetCurrentBackBufferIndex()].Get();
    transition(*list_.Get(), back_buffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
    list_->CopyResource(&back_buffer, &image);
    transition(*list_.Get(), back_buffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
}

ComPtr<ID3D12Resource> Device::buffer(std::uint64_t size, D3D12_HEAP_TYPE heap,
                                     D3D12_RESOURCE_STATES state) const {
    const D3D12_HEAP_PROPERTIES properties{.Type = heap, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    const D3D12_RESOURCE_DESC desc{
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Width = size,
        .Height = 1,
        .DepthOrArraySize = 1,
        .MipLevels = 1,
        .SampleDesc = {1, 0},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR
    };
    ComPtr<ID3D12Resource> resource;
    check(device_->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                           IID_PPV_ARGS(&resource)), "Create GPU buffer");
    return resource;
}

ComPtr<ID3D12Resource> Device::upload(std::span<const std::byte> bytes) const {
    auto resource = buffer(bytes.size(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    const D3D12_RANGE no_read{0, 0};
    void *mapped = nullptr;
    check(resource->Map(0, &no_read, &mapped), "Map upload buffer");
    std::memcpy(mapped, bytes.data(), bytes.size());
    const D3D12_RANGE written{0, bytes.size()};
    resource->Unmap(0, &written);
    return resource;
}

std::vector<std::uint8_t> Device::read_rgba(ID3D12Resource &image) {
    const auto desc = image.GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 bytes = 0;
    device_->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
    auto readback = buffer(bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto &list = begin();
    D3D12_TEXTURE_COPY_LOCATION source{.pResource = &image, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION target{.pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    target.PlacedFootprint = footprint;
    list.CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
    submit();

    const auto row_bytes = static_cast<std::size_t>(desc.Width) * 4;
    std::vector<std::uint8_t> pixels(row_bytes * desc.Height);
    void *mapped = nullptr;
    const D3D12_RANGE range{0, static_cast<SIZE_T>(bytes)};
    check(readback->Map(0, &range, &mapped), "Map frame readback");
    const auto *source_bytes = static_cast<const std::uint8_t *>(mapped) + footprint.Offset;
    for (unsigned row = 0; row < desc.Height; ++row) {
        std::memcpy(pixels.data() + row_bytes * row, source_bytes + footprint.Footprint.RowPitch * row,
                    row_bytes);
    }
    const D3D12_RANGE no_write{0, 0};
    readback->Unmap(0, &no_write);
    return pixels;
}

void Device::transition(ID3D12GraphicsCommandList &list, ID3D12Resource &resource,
                        D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
    barrier.Transition = {&resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list.ResourceBarrier(1, &barrier);
}

} // namespace tajs::graphics
