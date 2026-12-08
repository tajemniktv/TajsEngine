#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/shaders/bytecode.h"

#include <array>
#include <chrono>
#include <cstring>
#include <exception>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
using namespace tajs::graphics;
using Microsoft::WRL::ComPtr;

void require(bool condition, char const* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void verify(Device& device, std::filesystem::path const& shaders) {
    bool const     gpu = device.capabilities().gpu_descriptor_copy;
    DescriptorHeap views(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 4U, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                         L"Versioned descriptor publication test", CommandQueue::slot_count, gpu);
    std::array<D3D12_DESCRIPTOR_RANGE, 3> ranges{{{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                                                   .NumDescriptors = 1,
                                                   .BaseShaderRegister = 0,
                                                   .OffsetInDescriptorsFromTableStart = 0},
                                                  {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                                                   .NumDescriptors = 1,
                                                   .BaseShaderRegister = 1,
                                                   .OffsetInDescriptorsFromTableStart = 2},
                                                  {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
                                                   .NumDescriptors = 1,
                                                   .BaseShaderRegister = 0,
                                                   .OffsetInDescriptorsFromTableStart = 3}}};
    D3D12_ROOT_PARAMETER                  parameters[]{{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                                        .DescriptorTable = {.NumDescriptorRanges = 3, .pDescriptorRanges = ranges.data()},
                                                        .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
                                                       {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
                                                        .Constants = {.ShaderRegister = 0, .Num32BitValues = 1},
                                                        .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL}};
    D3D12_ROOT_SIGNATURE_DESC             root_description{.NumParameters = 2, .pParameters = parameters};
    ComPtr<ID3DBlob>                      serialized, error;
    check(D3D12SerializeRootSignature(&root_description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error),
          "Serialize descriptor test root");
    ComPtr<ID3D12RootSignature> root;
    check(device.native().CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
          "Create descriptor test root");
    auto const                        shader = load_shader(shaders / "DescriptorPublication.dxil");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_description{.pRootSignature = root.Get(), .CS = {shader.data(), shader.size()}};
    ComPtr<ID3D12PipelineState>       pipeline;
    check(device.native().CreateComputePipelineState(&pipeline_description, IID_PPV_ARGS(&pipeline)), "Create descriptor test pipeline");
    std::array<ComPtr<ID3D12Resource>, 3> inputs;
    std::array<std::uint32_t, 3> const    values{3, 7, 11};
    for (std::size_t i = 0; i < inputs.size(); ++i)
        inputs[i] = device.upload(std::as_bytes(std::span(&values[i], 1)));
    auto output = create_texture_2d(device.native(), 3, 4, DXGI_FORMAT_R32_UINT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, L"Descriptor publication result");
    D3D12_UNORDERED_ACCESS_VIEW_DESC output_view{.Format = DXGI_FORMAT_R32_UINT, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
    device.native().CreateUnorderedAccessView(output.Get(), nullptr, &output_view, views.cpu(3));
    auto set_input = [&](unsigned slot, unsigned input) {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{.Format = DXGI_FORMAT_UNKNOWN,
                                             .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
                                             .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                             .Buffer = {.FirstElement = 0, .NumElements = 1, .StructureByteStride = sizeof(std::uint32_t)}};
        device.native().CreateShaderResourceView(inputs[input].Get(), &view, views.cpu(slot));
    };
    unsigned first = 0, second = 1;
    set_input(0, first);
    set_input(2, second); // Slot 1 intentionally remains uninitialized and unused.
    unsigned gpu_copies = 0, cpu_copies = 0;
    auto     record = [&](unsigned row) {
        auto& list = device.begin();
        views.begin_frame(device.command_slot(), &list);
        auto const stats = views.publication_stats();
        gpu_copies += stats.gpu_descriptors;
        cpu_copies += stats.cpu_descriptors;
        auto* heap = views.native();
        list.SetDescriptorHeaps(1, &heap);
        list.SetComputeRootSignature(root.Get());
        list.SetComputeRootDescriptorTable(0, views.gpu(0));
        list.SetComputeRoot32BitConstant(1, row, 0);
        list.SetPipelineState(pipeline.Get());
        list.Dispatch(1, 1, 1);
        D3D12_RESOURCE_BARRIER const barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {.pResource = output.Get()}};
        list.ResourceBarrier(1, &barrier);
    };
    for (unsigned frame = 0; frame < 12; ++frame) {
        if (frame % 3U == 1U) {
            first = (first + 1U) % 3U;
            set_input(0, first);
        }
        if (frame % 3U == 2U) {
            second = (second + 1U) % 3U;
            set_input(2, second);
        }
        record(0);
        device.submit(true);
        auto const                   bytes = device.read_texture_2d(*output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        std::array<std::uint32_t, 3> observed{};
        require(bytes.size() == sizeof(observed) * 4U, "Descriptor test readback has the wrong size.");
        std::memcpy(observed.data(), bytes.data(), sizeof(observed));
        require(observed == std::array{values[first], values[second], values[first] + 16U * values[second]},
                "A frame descriptor version sampled stale data or an unpopulated hole.");
    }
    // Complete the source's own submission, then hold its later GPU readers.
    // Reusing the source slot must not CPU-overwrite the heap those readers
    // still need, or block while the command ring has a free submission slot.
    set_input(0, 0);
    set_input(2, 1);
    record(0);
    device.submit(true);
    ComPtr<ID3D12Fence> gate;
    check(device.native().CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "Create descriptor reader test gate");
    device.enqueue_wait(*gate.Get(), 1);
    std::promise<void> queued;
    auto               completion = queued.get_future();
    std::jthread       submitter([&] {
        try {
            auto const previous_copies = gpu_copies;
            record(1);
            device.submit(false);
            record(2);
            device.submit(false);
            require(!gpu || gpu_copies > previous_copies, "The queued-reader fixture must exercise GPU descriptor copies.");
            set_input(0, 2);
            set_input(2, 0);
            record(3);
            device.submit(false);
            require(!device.try_begin_frame(), "All three queued descriptor frames must remain behind the GPU gate.");
            queued.set_value();
        } catch (...) {
            queued.set_exception(std::current_exception());
        }
    });
    auto const         ready = completion.wait_for(std::chrono::seconds(5));
    check(gate->Signal(1), "Release descriptor reader test gate");
    submitter.join();
    completion.get();
    require(ready == std::future_status::ready, "Descriptor publication waited for unrelated GPU readers despite a free command slot.");
    device.wait_idle();
    auto const                                  queued_bytes = device.read_texture_2d(*output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    std::array<std::array<std::uint32_t, 3>, 4> queued_values{};
    require(queued_bytes.size() == sizeof(queued_values), "Queued descriptor test readback has the wrong size.");
    std::memcpy(queued_values.data(), queued_bytes.data(), sizeof(queued_values));
    require(queued_values[1] == std::array{3U, 7U, 115U} && queued_values[2] == queued_values[1] &&
                queued_values[3] == std::array{11U, 3U, 59U},
            "Recycling a completed source slot changed descriptors still needed by later queued GPU copies.");
    require(cpu_copies != 0 && (gpu ? gpu_copies != 0 : gpu_copies == 0),
            "The capability-gated publication path must actually execute and report its descriptor copies.");
    device.wait_idle();
    std::cout << "Descriptor publication: " << cpu_copies << " CPU descriptors, " << gpu_copies
              << " GPU descriptors; exact synchronous and gated asynchronous shader results.\n";
}
} // namespace

int wmain(int count, wchar_t** arguments) try {
    if (count < 2)
        throw std::invalid_argument("Expected the shader directory.");
    bool hardware = false, require_tier4 = false;
    for (int i = 2; i < count; ++i) {
        hardware |= std::wstring_view(arguments[i]) == L"--hardware";
        require_tier4 |= std::wstring_view(arguments[i]) == L"--require-tier4";
    }
    Device device(!hardware, ValidationMode::Gpu);
    if (require_tier4 && !device.capabilities().gpu_descriptor_copy) {
        std::cout << "This adapter does not expose resource binding Tier 4 plus enhanced barriers.\n";
        return 77;
    }
    verify(device, arguments[1]);
    return 0;
} catch (std::exception const& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
