#include "engine/renderer/visibility/depth_pyramid.h"

#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/commands/command_queue.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/diagnostics/gpu_detail.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/render_resources.h"

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <stdexcept>
#include <string>

namespace tajs::renderer {
namespace {
using graphics::check;
using graphics::Device;
using Microsoft::WRL::ComPtr;
constexpr unsigned maximum_mips = 15U;
constexpr auto     sampled = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

void mip_transition(ID3D12GraphicsCommandList& list, ID3D12Resource& resource, unsigned mip, D3D12_RESOURCE_STATES before,
                    D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER const barrier{
        .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE,
        .Transition = {.pResource = &resource, .Subresource = mip, .StateBefore = before, .StateAfter = after}};
    list.ResourceBarrier(1U, &barrier);
}
} // namespace

DepthPyramid::DepthPyramid(Device& graphics, std::filesystem::path const& assets)
    : graphics_(graphics), assets_(assets),
      views_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2U + 2U * maximum_mips, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
             L"Conservative depth pyramid views", graphics::CommandQueue::slot_count) {
    D3D12_DESCRIPTOR_RANGE const    input{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                                          .NumDescriptors = 1U,
                                          .BaseShaderRegister = 0U,
                                          .RegisterSpace = 0U,
                                          .OffsetInDescriptorsFromTableStart = 0U};
    D3D12_DESCRIPTOR_RANGE const    output{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
                                           .NumDescriptors = 1U,
                                           .BaseShaderRegister = 0U,
                                           .RegisterSpace = 0U,
                                           .OffsetInDescriptorsFromTableStart = 0U};
    D3D12_ROOT_PARAMETER const      parameters[]{{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
                                                  .Constants = {.ShaderRegister = 0U, .RegisterSpace = 0U, .Num32BitValues = 4U},
                                                  .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
                                                 {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                                  .DescriptorTable = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &input},
                                                  .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
                                                 {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                                  .DescriptorTable = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &output},
                                                  .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL}};
    D3D12_ROOT_SIGNATURE_DESC const signature{.NumParameters = 3U,
                                              .pParameters = parameters,
                                              .NumStaticSamplers = 0U,
                                              .pStaticSamplers = nullptr,
                                              .Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob>                serialized, errors;
    auto const                      result = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors);
    if (FAILED(result) && errors) {
        throw std::runtime_error(std::string(static_cast<char const*>(errors->GetBufferPointer()), errors->GetBufferSize()));
    }
    check(result, "Serialize depth pyramid root signature");
    check(graphics.native().CreateRootSignature(0U, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root_)),
          "Create depth pyramid root signature");
}

PipelinePreparation DepthPyramid::poll_pipelines(RenderResources& resources, bool required, bool wait) {
    if (!required) {
        pipelines_.cancel();
        return {};
    }
    if (copy_ && reduce_)
        return {};
    auto* const worker = resources.pipeline_worker();
    return pipelines_.poll(
        worker, wait, "Create depth pyramid pipelines",
        [assets = assets_, root = root_, device = ComPtr<ID3D12Device>(&graphics_.native()),
         warm = worker && graphics_.diagnostics_status().gpu_validation](std::stop_token cancel) {
            NativePipelines      products;
            constexpr std::array files{"CopyCameraDepth.dxil", "ReduceCameraDepth.dxil"};
            for (std::size_t i = 0; i < files.size() && !cancel.stop_requested(); ++i) {
                auto const                        shader = graphics::load_shader(assets / files[i]);
                D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
                desc.pRootSignature = root.Get();
                desc.CS = {shader.data(), shader.size()};
                TAJS_PROFILE_SCOPE_CATEGORY("GPU.Pipeline.CreateCompute", diagnostics::Category::Pipeline);
                check(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&products[i])), "Create depth pyramid pipeline");
                if (warm && !cancel.stop_requested())
                    graphics::warm_validation_pipeline(*device.Get(), *products[i].Get());
            }
            return products;
        },
        [&](NativePipelines products) {
            copy_ = std::move(products[0]);
            reduce_ = std::move(products[1]);
        },
        worker ? &resources.compute_pipelines(assets_).depth_pyramid : nullptr);
}

void DepthPyramid::reset() {
    if (pyramid_) {
        ID3D12Resource* retired[]{pyramid_.Get(), depth_.Get()};
        graphics_.defer_release(retired);
        pyramid_.Reset();
        depth_.Reset();
        width_ = height_ = padded_width_ = padded_height_ = mip_count_ = 0;
    }
}

bool DepthPyramid::prepare(ID3D12Resource& depth, unsigned const width, unsigned const height) {
    if (width == 0U || height == 0U || width > 16384U || height > 16384U) {
        throw std::invalid_argument("A depth pyramid requires a supported nonempty viewport.");
    }
    if (depth_.Get() == &depth && width == width_ && height == height_) {
        // Prediction samples the existing pyramid before the first depth draw.
        // Bind descriptors from this submission, never the producer's slot.
        views_.begin_frame(graphics_.command_slot());
        return true;
    }
    reset();
    auto const                padded_width = std::bit_ceil(width);
    auto const                padded_height = std::bit_ceil(height);
    auto const                mip_count = static_cast<unsigned>(std::bit_width(std::max(padded_width, padded_height)));
    D3D12_RESOURCE_DESC const desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                   .Alignment = 0U,
                                   .Width = padded_width,
                                   .Height = padded_height,
                                   .DepthOrArraySize = 1U,
                                   .MipLevels = static_cast<UINT16>(mip_count),
                                   .Format = DXGI_FORMAT_R32_FLOAT,
                                   .SampleDesc = {.Count = 1U, .Quality = 0U},
                                   .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                   .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    auto&                     device = graphics_.native();
    auto next = graphics::create_optional_resource(graphics_, desc, sampled, L"Current camera conservative maximum depth",
                                                   graphics::MemorySubsystem::Visibility);
    if (!next) {
        return false;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC view{
        .Format = DXGI_FORMAT_R32_FLOAT,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}};
    device.CreateShaderResourceView(&depth, &view, views_.cpu(0U));
    view.Texture2D.MipLevels = mip_count;
    device.CreateShaderResourceView(next.Get(), &view, views_.cpu(1U));
    view.Texture2D.MipLevels = 1U;
    for (unsigned mip = 0U; mip < mip_count; ++mip) {
        view.Texture2D.MostDetailedMip = mip;
        device.CreateShaderResourceView(next.Get(), &view, views_.cpu(2U + 2U * mip));
        D3D12_UNORDERED_ACCESS_VIEW_DESC const target{.Format = DXGI_FORMAT_R32_FLOAT,
                                                      .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
                                                      .Texture2D = {.MipSlice = mip, .PlaneSlice = 0U}};
        device.CreateUnorderedAccessView(next.Get(), nullptr, &target, views_.cpu(3U + 2U * mip));
    }
    pyramid_ = std::move(next);
    depth_ = &depth;
    width_ = width;
    height_ = height;
    padded_width_ = padded_width;
    padded_height_ = padded_height;
    mip_count_ = mip_count;
    views_.begin_frame(graphics_.command_slot());
    return true;
}

void DepthPyramid::record(ID3D12GraphicsCommandList& list, ID3D12Resource& depth) {
    if (!pyramid_ || depth_.Get() != &depth) {
        throw std::logic_error("Prepare the depth pyramid for this camera depth before recording.");
    }
    ID3D12DescriptorHeap* heaps[]{views_.native()};
    list.SetDescriptorHeaps(1U, heaps);
    list.SetComputeRootSignature(root_.Get());
    Device::transition(list, depth, frame_layout::sampled_depth, frame_layout::sampled_depth | sampled);
    for (unsigned mip = 0U; mip < mip_count_; ++mip) {
        auto const       width = std::max(1U, padded_width_ >> mip);
        auto const       height = std::max(1U, padded_height_ >> mip);
        auto const       scope = gpu_detail(list, [&] { return std::format("Mip {} ({}x{})", mip, width, height); });
        std::array const dimensions{mip == 0U ? width_ : std::max(1U, padded_width_ >> (mip - 1U)),
                                    mip == 0U ? height_ : std::max(1U, padded_height_ >> (mip - 1U)), width, height};
        mip_transition(list, *pyramid_.Get(), mip, sampled, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list.SetPipelineState(mip == 0U ? copy_.Get() : reduce_.Get());
        list.SetComputeRoot32BitConstants(0U, 4U, dimensions.data(), 0U);
        list.SetComputeRootDescriptorTable(1U, views_.gpu(mip == 0U ? 0U : 2U + 2U * (mip - 1U)));
        list.SetComputeRootDescriptorTable(2U, views_.gpu(3U + 2U * mip));
        list.Dispatch((width + 7U) / 8U, (height + 7U) / 8U, 1U);
        mip_transition(list, *pyramid_.Get(), mip, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, sampled);
    }
    Device::transition(list, depth, frame_layout::sampled_depth | sampled, frame_layout::sampled_depth);
}
} // namespace tajs::renderer
