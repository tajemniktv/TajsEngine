#pragma once

#include "tests/support/graphics.h"
#include "engine/graphics/resources/resource.h"

#include <array>
#include <stdexcept>
#include <string>
#include <vector>

namespace tajs::test {
// One output-only root binding. Keep scene publication, lights, camera and
// reconstruction out of the comparison. Each kernel guards its final group.
inline std::vector<std::array<float, 4>> l3_probe(std::string const& name, unsigned count) {
    if (!count || count > 65535U * 64U)
        throw std::invalid_argument("Invalid L3 probe count");
    graphics::Device     device(validation());
    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 1;
    desc.pParameters = &parameter;
    Microsoft::WRL::ComPtr<ID3DBlob> blob, errors;
    graphics::check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors), "Serialize L3 probe root");
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
    graphics::check(device.native().CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)),
                    "Create L3 probe root");
    auto                              pipeline = compute_pipeline(device, *root.Get(), shader_assets() / (name + ".dxil"));
    std::vector<std::array<float, 4>> values(count);
    auto                              bytes = values.size() * sizeof(values[0]);
    auto  output = graphics::create_buffer(device.native(), bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, L"L3 probe",
                                           graphics::MemorySubsystem::General, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto  readback = graphics::create_buffer(device.native(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto& list = device.begin();
    graphics::Device::transition(list, *output.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list.SetComputeRootSignature(root.Get());
    list.SetPipelineState(pipeline.Get());
    list.SetComputeRootUnorderedAccessView(0, output->GetGPUVirtualAddress());
    list.Dispatch((count + 63U) / 64U, 1, 1);
    graphics::Device::transition(list, *output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list.CopyBufferRegion(readback.Get(), 0, output.Get(), 0, bytes);
    device.submit(true);
    void* data = nullptr;
    graphics::check(readback->Map(0, nullptr, &data), "Read L3 probe");
    std::memcpy(values.data(), data, bytes);
    constexpr D3D12_RANGE no_write{};
    readback->Unmap(0, &no_write);
    return values;
}
} // namespace tajs::test
