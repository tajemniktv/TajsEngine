#include "engine/renderer/postprocess/eye_adaptation.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/diagnostics/gpu_detail.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/render_resources.h"

#include <algorithm>
#include <cstdint>

namespace tajs::renderer {
namespace {
using graphics::check;
using graphics::Device;
using Microsoft::WRL::ComPtr;

// Each 16x16 tile owns 64 uint2 bins. The first uint2 holds the
// exposure multiplier and adapted log luminance consumed by preview.
constexpr unsigned grid_width = 256, grid_height = 144;
constexpr unsigned stride = 2 * sizeof(std::uint32_t);
constexpr unsigned buffer_bytes = (1 + 64 * (grid_width / 16) * (grid_height / 16)) * stride;

struct MeterParameters {
    std::uint32_t width, height, reset;
    float         elapsed_s, light_half_life_s, dark_half_life_s;
};
constexpr unsigned constant_count = 6;
static_assert(sizeof(MeterParameters) == constant_count * sizeof(std::uint32_t));

ComPtr<ID3D12RootSignature> create_meter_root(ID3D12Device& device) {
    D3D12_DESCRIPTOR_RANGE const input{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                                       .NumDescriptors = 1U,
                                       .BaseShaderRegister = 0U,
                                       .RegisterSpace = 0U,
                                       .OffsetInDescriptorsFromTableStart = 0U};
    D3D12_ROOT_PARAMETER const   parameters[]{{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
                                               .Constants = {.ShaderRegister = 0U, .RegisterSpace = 0U, .Num32BitValues = constant_count},
                                               .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
                                              {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                               .DescriptorTable = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &input},
                                               .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
                                              {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV,
                                               .Descriptor = {.ShaderRegister = 0U, .RegisterSpace = 0U},
                                               .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL}};
    D3D12_ROOT_SIGNATURE_DESC const desc{.NumParameters = 3U,
                                         .pParameters = parameters,
                                         .NumStaticSamplers = 0U,
                                         .pStaticSamplers = nullptr,
                                         .Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob>                serialized, errors;
    auto const                      result = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors);
    if (FAILED(result) && errors) {
        throw std::runtime_error(std::string(static_cast<char const*>(errors->GetBufferPointer()), errors->GetBufferSize()));
    }
    check(result, "Serialize eye adaptation root signature");
    ComPtr<ID3D12RootSignature> root;
    check(device.CreateRootSignature(0U, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
          "Create eye adaptation root signature");
    return root;
}
} // namespace

EyeAdaptation::EyeAdaptation(Device& graphics, std::filesystem::path const& assets, graphics::DescriptorHeap const& srvs)
    : graphics_(graphics), assets_(assets), srvs_(srvs) {
    frame_layout::structured_view(graphics.native(), nullptr, 1U, stride, srvs.cpu(frame_layout::eye_adaptation_srv));
}

PipelinePreparation EyeAdaptation::poll_pipelines(RenderResources& resources, bool required, bool wait) {
    if (!required) {
        job_.cancel();
        return {};
    }
    if (state_) {
        return {};
    }
    auto* const worker = resources.pipeline_worker();
    return job_.poll(
        worker, wait, "Create eye adaptation pipelines",
        [assets = assets_, device = ComPtr<ID3D12Device>(&graphics_.native()),
         warm = worker && graphics_.diagnostics_status().gpu_validation](std::stop_token cancel) {
            Pipelines result;
            result.root = create_meter_root(*device.Get());
            auto const build = [&](char const* file, ComPtr<ID3D12PipelineState>& pipeline) {
                if (cancel.stop_requested()) {
                    return;
                }
                auto const                        shader = graphics::load_shader(assets / file);
                D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
                desc.pRootSignature = result.root.Get();
                desc.CS = {shader.data(), shader.size()};
                check(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline)), "Create eye adaptation pipeline");
                if (warm && !cancel.stop_requested()) {
                    graphics::warm_validation_pipeline(*device.Get(), *pipeline.Get());
                }
            };
            build("MeterLuminance.dxil", result.meter);
            build("AdaptLuminance.dxil", result.adapt);
            return result;
        },
        [&](Pipelines pipelines) {
            state_ = graphics::create_buffer(graphics_.native(), buffer_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                             L"View exposure and luminance histogram", graphics::MemorySubsystem::FrameTargets,
                                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            frame_layout::structured_view(graphics_.native(), state_.Get(), 1U, stride, srvs_.cpu(frame_layout::eye_adaptation_srv));
            pipelines_ = std::move(pipelines);
        },
        worker ? &resources.compute_pipelines(assets_).exposure : nullptr);
}

void EyeAdaptation::record(ID3D12GraphicsCommandList& list, ID3D12Resource& source, unsigned source_srv, FrameOptions const& options) {
    auto const            size = source.GetDesc();
    auto const            now = std::chrono::steady_clock::now();
    bool const            reset = last_frame_ == std::chrono::steady_clock::time_point{};
    float const           elapsed_s = reset ? 0.F : std::min(0.25F, std::chrono::duration<float>(now - last_frame_).count());
    MeterParameters const params{std::min(grid_width, static_cast<unsigned>(size.Width)),
                                 std::min(grid_height, size.Height),
                                 reset ? 1U : 0U,
                                 elapsed_s,
                                 options.light_half_life_s,
                                 options.dark_half_life_s};

    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto compute = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto writable = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    Device::transition(list, source, sampled, compute);
    Device::transition(list, *state_.Get(), recorded_ ? sampled : D3D12_RESOURCE_STATE_COMMON, writable);
    list.SetComputeRootSignature(pipelines_.root.Get());
    list.SetComputeRoot32BitConstants(0U, constant_count, &params, 0U);
    list.SetComputeRootDescriptorTable(1U, srvs_.gpu(source_srv));
    list.SetComputeRootUnorderedAccessView(2U, state_->GetGPUVirtualAddress());
    {
        auto const scope = gpu_detail(list, "Luminance metering");
        list.SetPipelineState(pipelines_.meter.Get());
        list.Dispatch((params.width + 15U) / 16U, (params.height + 15U) / 16U, 1U);
    }

    D3D12_RESOURCE_BARRIER const barrier{
        .Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE, .UAV = {.pResource = state_.Get()}};
    list.ResourceBarrier(1U, &barrier);
    {
        auto const scope = gpu_detail(list, "Exposure update");
        list.SetPipelineState(pipelines_.adapt.Get());
        list.Dispatch(1U, 1U, 1U);
    }

    Device::transition(list, *state_.Get(), writable, sampled);
    Device::transition(list, source, compute, sampled);
    last_frame_ = now;
    recorded_ = true;
}
} // namespace tajs::renderer
