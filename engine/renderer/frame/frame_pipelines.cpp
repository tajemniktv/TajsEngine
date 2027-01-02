#include "engine/core/tasks.h"
#include "engine/renderer/frame/frame_pipelines.h"
#include "engine/core/diagnostics/diagnostics.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/visibility/indirect_draws.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/geometry/scene.h"
#include "engine/renderer/geometry/render_resources.h"

#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using namespace frame_layout;
using graphics::check;
using graphics::d3d_uint;
using graphics::Device;
using graphics::load_shader;
using Microsoft::WRL::ComPtr;

constexpr auto                     per_vertex = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
constexpr auto                     per_instance = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
constexpr auto                     float2_format = DXGI_FORMAT_R32G32_FLOAT;
constexpr auto                     float3_format = DXGI_FORMAT_R32G32B32_FLOAT;
constexpr auto                     float4_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
constexpr D3D12_INPUT_ELEMENT_DESC vertex_layout[] = {
    {.SemanticName = "POSITION",
     .SemanticIndex = 1U,
     .Format = float3_format,
     .InputSlot = 2U,
     .AlignedByteOffset = 0U,
     .InputSlotClass = per_vertex,
     .InstanceDataStepRate = 0U},
    {.SemanticName = "POSITION",
     .SemanticIndex = 0U,
     .Format = float3_format,
     .InputSlot = 0U,
     .AlignedByteOffset = d3d_uint<offsetof(Vertex, position)>(),
     .InputSlotClass = per_vertex,
     .InstanceDataStepRate = 0U},
    {.SemanticName = "NORMAL",
     .SemanticIndex = 0U,
     .Format = float3_format,
     .InputSlot = 0U,
     .AlignedByteOffset = d3d_uint<offsetof(Vertex, normal)>(),
     .InputSlotClass = per_vertex,
     .InstanceDataStepRate = 0U},
    {.SemanticName = "TEXCOORD",
     .SemanticIndex = 0U,
     .Format = float2_format,
     .InputSlot = 0U,
     .AlignedByteOffset = d3d_uint<offsetof(Vertex, uv)>(),
     .InputSlotClass = per_vertex,
     .InstanceDataStepRate = 0U},
    {.SemanticName = "TANGENT",
     .SemanticIndex = 0U,
     .Format = float4_format,
     .InputSlot = 0U,
     .AlignedByteOffset = d3d_uint<offsetof(Vertex, tangent)>(),
     .InputSlotClass = per_vertex,
     .InstanceDataStepRate = 0U},
    {.SemanticName = "TEXCOORD",
     .SemanticIndex = 1U,
     .Format = float2_format,
     .InputSlot = 3U,
     .AlignedByteOffset = d3d_uint<offsetof(Vertex, uv1)>(),
     .InputSlotClass = per_vertex,
     .InstanceDataStepRate = 0U},
    {.SemanticName = "COLOR",
     .SemanticIndex = 1U,
     .Format = float4_format,
     .InputSlot = 3U,
     .AlignedByteOffset = d3d_uint<offsetof(Vertex, color)>(),
     .InputSlotClass = per_vertex,
     .InstanceDataStepRate = 0U},
    {.SemanticName = "TRANSFORM",
     .SemanticIndex = 0U,
     .Format = float3_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, axes)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "TRANSFORM",
     .SemanticIndex = 1U,
     .Format = float3_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, axes) + sizeof(XMFLOAT3)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "TRANSFORM",
     .SemanticIndex = 2U,
     .Format = float3_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, axes) + 2U * sizeof(XMFLOAT3)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "NORMAL",
     .SemanticIndex = 1U,
     .Format = float3_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, normal_axes)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "NORMAL",
     .SemanticIndex = 2U,
     .Format = float3_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, normal_axes) + sizeof(XMFLOAT3)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "NORMAL",
     .SemanticIndex = 3U,
     .Format = float3_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, normal_axes) + 2U * sizeof(XMFLOAT3)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "INSTANCE",
     .SemanticIndex = 0U,
     .Format = float3_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, origin)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "INSTANCE",
     .SemanticIndex = 1U,
     .Format = DXGI_FORMAT_R32_UINT,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, source_row_orientation)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "COLOR",
     .SemanticIndex = 0U,
     .Format = float4_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, color_opacity)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 0U,
     .Format = float4_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, material_factors)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 1U,
     .Format = float4_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, emission_cutoff)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 2U,
     .Format = DXGI_FORMAT_R32G32B32A32_UINT,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, textures)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 3U,
     .Format = DXGI_FORMAT_R32G32_UINT,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, textures) + 4U * sizeof(std::uint32_t)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 4U,
     .Format = float4_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, dielectric)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 5U,
     .Format = float4_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, coat)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 6U,
     .Format = float4_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, sheen)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 7U,
     .Format = float4_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, transmission)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 8U,
     .Format = float4_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, attenuation)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 9U,
     .Format = float4_format,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, diffuse_transmission)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 10U,
     .Format = DXGI_FORMAT_R32G32B32A32_UINT,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, maps)>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 11U,
     .Format = DXGI_FORMAT_R32G32B32A32_UINT,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, maps) + 16U>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
    {.SemanticName = "MATERIAL",
     .SemanticIndex = 12U,
     .Format = DXGI_FORMAT_R32G32B32A32_UINT,
     .InputSlot = 1U,
     .AlignedByteOffset = d3d_uint<offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, maps) + 32U>(),
     .InputSlotClass = per_instance,
     .InstanceDataStepRate = 1U},
};

D3D12_SHADER_BYTECODE bytecode(std::vector<std::byte> const& shader) {
    return {.pShaderBytecode = shader.data(), .BytecodeLength = shader.size()};
}

constexpr D3D12_RENDER_TARGET_BLEND_DESC opaque_target{
    .BlendEnable = FALSE,
    .LogicOpEnable = FALSE,
    .SrcBlend = D3D12_BLEND_ONE,
    .DestBlend = D3D12_BLEND_ZERO,
    .BlendOp = D3D12_BLEND_OP_ADD,
    .SrcBlendAlpha = D3D12_BLEND_ONE,
    .DestBlendAlpha = D3D12_BLEND_ZERO,
    .BlendOpAlpha = D3D12_BLEND_OP_ADD,
    .LogicOp = D3D12_LOGIC_OP_NOOP,
    .RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL,
};

constexpr D3D12_DEPTH_STENCILOP_DESC keep_stencil{
    .StencilFailOp = D3D12_STENCIL_OP_KEEP,
    .StencilDepthFailOp = D3D12_STENCIL_OP_KEEP,
    .StencilPassOp = D3D12_STENCIL_OP_KEEP,
    .StencilFunc = D3D12_COMPARISON_FUNC_ALWAYS,
};

constexpr D3D12_GRAPHICS_PIPELINE_STATE_DESC geometry_pipeline{
    .pRootSignature = nullptr,
    .VS = {},
    .PS = {},
    .DS = {},
    .HS = {},
    .GS = {},
    .StreamOutput = {},
    // All slots get valid descriptors, even though independent blending is disabled.
    .BlendState = {.AlphaToCoverageEnable = FALSE,
                   .IndependentBlendEnable = FALSE,
                   .RenderTarget = {opaque_target, opaque_target, opaque_target, opaque_target, opaque_target, opaque_target, opaque_target,
                                    opaque_target}},
    .SampleMask = std::numeric_limits<UINT>::max(),
    .RasterizerState = {.FillMode = D3D12_FILL_MODE_SOLID,
                        .CullMode = D3D12_CULL_MODE_NONE,
                        .FrontCounterClockwise = FALSE,
                        .DepthBias = 0,
                        .DepthBiasClamp = 0.0F,
                        .SlopeScaledDepthBias = 0.0F,
                        .DepthClipEnable = TRUE,
                        .MultisampleEnable = FALSE,
                        .AntialiasedLineEnable = FALSE,
                        .ForcedSampleCount = 0U,
                        .ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF},
    .DepthStencilState = {.DepthEnable = TRUE,
                          .DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL,
                          .DepthFunc = D3D12_COMPARISON_FUNC_LESS,
                          .StencilEnable = FALSE,
                          .StencilReadMask = 0U,
                          .StencilWriteMask = 0U,
                          .FrontFace = keep_stencil,
                          .BackFace = keep_stencil},
    .InputLayout = {.pInputElementDescs = vertex_layout, .NumElements = d3d_uint<std::size(vertex_layout)>()},
    .IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED,
    .PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
    .NumRenderTargets = 0U,
    .RTVFormats = {},
    .DSVFormat = depth_format,
    .SampleDesc = {.Count = 1U, .Quality = 0U},
    .NodeMask = 0U,
    .CachedPSO = {},
    .Flags = D3D12_PIPELINE_STATE_FLAG_NONE,
};
} // namespace

FramePipelineWorker::FramePipelineWorker() = default;
FramePipelineWorker::~FramePipelineWorker() {
    {
        std::scoped_lock lock(mutex_);
        queue_.clear();
    }
    if (worker_.valid())
        worker_.wait();
}

void FramePipelineWorker::enqueue(std::stop_token cancel, std::move_only_function<void() noexcept> task) {
    std::scoped_lock lock(mutex_);
    std::erase_if(queue_, [](Job const& job) { return job.cancel.stop_requested(); });
    queue_.push_back({std::move(cancel), std::move(task)});
    if (!active_) {
        try {
            worker_ = core::async(core::Priority::Background, [this] { run(); });
            active_ = true;
        } catch (...) {
            queue_.pop_back();
            throw;
        }
    }
}

void FramePipelineWorker::run() {
    for (;;) {
        std::unique_lock lock(mutex_);
        if (queue_.empty()) {
            active_ = false;
            return;
        }
        auto job = std::move(queue_.front());
        queue_.pop_front();
        lock.unlock();
        if (!job.cancel.stop_requested())
            job.run();
    }
}

FramePipelines::FramePipelines(RenderResources& resources, std::filesystem::path const& assets,
                               graphics::DescriptorHeap const& material_samplers)
    : device_(&resources.device().native()), worker_(resources.pipeline_worker()),
      warm_validation_(worker_ && resources.device().diagnostics_status().gpu_validation),
      cache_(worker_ ? &resources.frame_pipelines(assets) : nullptr) {
    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.Pipelines.Describe", diagnostics::Category::Pipeline);
    auto& graphics = resources.device();
    auto& device = graphics.native();
    struct Description : D3D12_GRAPHICS_PIPELINE_STATE_DESC {
        explicit Description(D3D12_GRAPHICS_PIPELINE_STATE_DESC const& base) : D3D12_GRAPHICS_PIPELINE_STATE_DESC(base) {}
        std::filesystem::path vertex, pixel;
    };
    auto const describe = [&](Description const& desc, Pipeline& destination, char const* operation, bool geometry,
                              wchar_t const* name = nullptr) {
        // The recipe list is fixed for one device, shader directory and
        // binding layout. Its registration order is local to this process.
        entries_.try_emplace(std::addressof(destination), Recipe{desc, desc.vertex, desc.pixel, operation, name, geometry},
                             entries_.size());
    };
    auto const create_tail = [&](Description const& desc, Variants& variants, char const* operation) {
        auto variant = desc;
        variant.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        constexpr std::array types{D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT, D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE};
        for (std::size_t i = 0; i < types.size(); ++i) {
            variant.PrimitiveTopologyType = types[i];
            describe(variant, variants[i], operation, false);
        }
    };
    auto const create_geometry = [&](Description const& desc, Pipeline& destination, char const* operation) {
        describe(desc, destination, operation, true);
        create_tail(desc, entries_.at(std::addressof(destination)).variants, operation);
    };
    auto const create_pipeline = [&](Description const& desc, Pipeline& destination, char const* operation, wchar_t const* name = nullptr) {
        describe(desc, destination, operation, false, name);
    };
    D3D12_DESCRIPTOR_RANGE texture_ranges[4]{};
    D3D12_ROOT_PARAMETER   parameters[primitive_base_root + 1U]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[0].Descriptor = {.ShaderRegister = 0U, .RegisterSpace = 0U};
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[2].Constants = {.ShaderRegister = 1U, .RegisterSpace = 0U, .Num32BitValues = pass_constant_count};
    for (unsigned index = 0U; index < std::size(texture_ranges); ++index) {
        static constexpr unsigned texture_parameters[] = {1U, 3U, 4U, 5U};
        texture_ranges[index] = {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                                 .NumDescriptors = 1U,
                                 .BaseShaderRegister = index,
                                 .RegisterSpace = 0U,
                                 .OffsetInDescriptorsFromTableStart = 0U};
        auto& texture = parameters[texture_parameters[index]];
        texture.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        texture.DescriptorTable = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &texture_ranges[index]};
        texture.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    D3D12_DESCRIPTOR_RANGE const scene_views{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                                             .NumDescriptors = scene_table_size,
                                             .BaseShaderRegister = 116U,
                                             .RegisterSpace = 0U,
                                             .OffsetInDescriptorsFromTableStart = 0U};
    parameters[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[6].DescriptorTable = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &scene_views};
    // Probe update vertices read the bounded request buffer in this shared table.
    parameters[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    parameters[surface_instances_root].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[surface_instances_root].Descriptor = {.ShaderRegister = 0U, .RegisterSpace = 2U};
    parameters[surface_instances_root].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    // Keep the draw-relative primitive base separate from the pass constants.
    // The same indirect list can be replayed by shadow, material and surface passes.
    parameters[primitive_base_root].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[primitive_base_root].Constants = {.ShaderRegister = 2U, .RegisterSpace = 0U, .Num32BitValues = 1U};
    parameters[primitive_base_root].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    constexpr D3D12_STATIC_SAMPLER_DESC  sampler{.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT,
                                                 .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                                 .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                                 .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                                 .MipLODBias = 0.0F,
                                                 .MaxAnisotropy = 1U,
                                                 .ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS,
                                                 .BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK,
                                                 .MinLOD = 0.0F,
                                                 .MaxLOD = D3D12_FLOAT32_MAX,
                                                 .ShaderRegister = 0U,
                                                 .RegisterSpace = 0U,
                                                 .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL};
    constexpr D3D12_TEXTURE_ADDRESS_MODE address_modes[] = {D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                                            D3D12_TEXTURE_ADDRESS_MODE_MIRROR};
    for (unsigned index = 0U; index < material_sampler_count; ++index) {
        D3D12_SAMPLER_DESC const material{.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
                                          .AddressU = address_modes[index / 3U],
                                          .AddressV = address_modes[index % 3U],
                                          .AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                                          .MipLODBias = 0.0F,
                                          .MaxAnisotropy = 1U,
                                          .ComparisonFunc = D3D12_COMPARISON_FUNC_NONE,
                                          .BorderColor = {},
                                          .MinLOD = 0.0F,
                                          .MaxLOD = D3D12_FLOAT32_MAX};
        device.CreateSampler(&material, material_samplers.cpu(index));
    }
    auto environment_sampler = sampler;
    environment_sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    environment_sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    environment_sampler.ShaderRegister = 10U;
    D3D12_STATIC_SAMPLER_DESC const static_samplers[] = {sampler, environment_sampler};
    D3D12_ROOT_SIGNATURE_DESC const signature{.NumParameters = d3d_uint<std::size(parameters)>(),
                                              .pParameters = parameters,
                                              .NumStaticSamplers = d3d_uint<std::size(static_samplers)>(),
                                              .pStaticSamplers = static_samplers,
                                              .Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
                                                       D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                                                       D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED};
    ComPtr<ID3DBlob>                serialized;
    ComPtr<ID3DBlob>                errors;
    HRESULT const signature_result = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors);
    if (FAILED(signature_result) && errors != nullptr) {
        auto const* message = static_cast<char const*>(errors->GetBufferPointer());
        auto const  size = errors->GetBufferSize();
        throw std::runtime_error(std::string(message, size));
    }
    check(signature_result, "Serialize frame root signature");
    auto const* root_bytes = static_cast<std::byte const*>(serialized->GetBufferPointer());
    root_signature_bytes_.assign(root_bytes, root_bytes + serialized->GetBufferSize());
    check(device.CreateRootSignature(0U, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root_)),
          "Create frame root signature");
    // Path kernels share the frame resources, without the draw-only bindings.
    D3D12_ROOT_PARAMETER path_parameters[path_iteration_root + 1U]{};
    for (unsigned i = 0; i < path_output_root; ++i) {
        path_parameters[i] = parameters[i];
        path_parameters[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }
    D3D12_DESCRIPTOR_RANGE const output{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
                                        .NumDescriptors = 1U,
                                        .BaseShaderRegister = 0U,
                                        .RegisterSpace = 0U,
                                        .OffsetInDescriptorsFromTableStart = 0U};
    path_parameters[path_output_root].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    path_parameters[path_output_root].DescriptorTable = {1U, &output};
    path_parameters[path_region_root].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    path_parameters[path_region_root].Constants = {.ShaderRegister = 2U, .RegisterSpace = 0U, .Num32BitValues = 4U};
    path_parameters[path_counter_root].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    path_parameters[path_counter_root].Descriptor = {.ShaderRegister = 0U, .RegisterSpace = 3U};
    for (unsigned slot = path_work_root; slot <= path_interaction_root; ++slot) {
        path_parameters[slot].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        path_parameters[slot].Descriptor = {.ShaderRegister = 1U + slot - path_work_root, .RegisterSpace = 0U};
    }
    path_parameters[path_iteration_root].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    path_parameters[path_iteration_root].Constants = {.ShaderRegister = 3U, .RegisterSpace = 0U, .Num32BitValues = 2U};
    D3D12_INDIRECT_ARGUMENT_DESC dispatch{};
    dispatch.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
    D3D12_COMMAND_SIGNATURE_DESC const indirect{sizeof(D3D12_DISPATCH_ARGUMENTS), 1U, &dispatch, 0U};
    check(device.CreateCommandSignature(&indirect, nullptr, IID_PPV_ARGS(&path_dispatch_)), "Create path dispatch signature");
    auto path_samplers = std::to_array(static_samplers);
    for (auto& s : path_samplers)
        s.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    auto path_signature = signature;
    path_signature.NumParameters = d3d_uint<std::size(path_parameters)>();
    path_signature.pParameters = path_parameters;
    path_signature.pStaticSamplers = path_samplers.data();
    path_signature.Flags =
        D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED | D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;
    ComPtr<ID3DBlob> path_bytes;
    check(D3D12SerializeRootSignature(&path_signature, D3D_ROOT_SIGNATURE_VERSION_1, &path_bytes, nullptr),
          "Serialize path root signature");
    check(device.CreateRootSignature(0U, path_bytes->GetBufferPointer(), path_bytes->GetBufferSize(), IID_PPV_ARGS(&path_root_)),
          "Create path root signature");
    D3D12_INDIRECT_ARGUMENT_DESC identity_arguments[2]{};
    identity_arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    identity_arguments[0].Constant = {.RootParameterIndex = primitive_base_root, .DestOffsetIn32BitValues = 0U, .Num32BitValuesToSet = 1U};
    identity_arguments[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC const identity_commands{.ByteStride = graphics::d3d_uint<sizeof(IdentityDraw)>(),
                                                         .NumArgumentDescs = 2U,
                                                         .pArgumentDescs = identity_arguments,
                                                         .NodeMask = 0U};
    check(device.CreateCommandSignature(&identity_commands, root_.Get(), IID_PPV_ARGS(&identity_draws_)),
          "Create visibility primitive range signature");

    auto const material_shader = [&](std::filesystem::path file) { return assets / file; };
    auto const create_counters = [&](Description desc, Pipeline& destination, char const* file, char const* operation) {
        desc.pixel = material_shader(file);
        create_pipeline(desc, destination, operation);
        entries_.at(std::addressof(destination)).recipe.instrumented = true;
    };
    auto const create_receiver = [&](Description desc, Pipeline& destination, std::filesystem::path file) {
        static_cast<void>(file.replace_filename(file.stem().wstring() + L"-receiver.dxil"));
        desc.pixel = material_shader(file);
        describe(desc, destination, "Create shadow receiver pipeline", false);
        entries_.at(std::addressof(destination)).recipe.instrumented = true;
    };
    auto const shadow_vs = assets / "ShadowVertex.dxil";
    auto const shadow_ps = material_shader("ShadowCoverage.dxil");
    auto const local_shadow_vs = assets / "LocalShadowVertex.dxil";
    auto const view_vs = assets / "ViewVertex.dxil";
    auto const layout_shader = [&](std::string_view entry, unsigned index, std::string_view suffix = "") {
        return material_shader(std::format("{}{}{}.dxil", entry, layout_suffixes[index], suffix));
    };
    auto const layout_pipelines = [&](Description recipe, LayoutSet<Pipeline>& pipelines, std::string_view entry, char const* name,
                                      unsigned first = 0, std::string_view suffix = "") {
        for (auto i = first; i < pipelines.size(); ++i) {
            recipe.pixel = layout_shader(entry, i, suffix);
            create_pipeline(recipe, pipelines[i], name);
        }
    };
    auto const view_layer_depth_ps = material_shader("ViewLayerDepth.dxil");
    auto const composition_ps = assets / "ComposeRadiance.dxil";
    auto const path_denoise_ps = assets / "DenoisePath.dxil";
    auto const preview_vs = assets / "PreviewVertex.dxil";
    auto const preview_ps = assets / "PreviewPixel.dxil";
    auto const outline_vs = assets / "OutlineVertex.dxil";
    auto const outline_ps = assets / "OutlinePixel.dxil";
    auto const overlay_vs = assets / "OverlayVertex.dxil";
    auto const overlay_ps = assets / "OverlayPixel.dxil";
    auto const occlusion_ps = assets / "AmbientOcclusion.dxil";
    auto const surface_vs = assets / "SurfaceVertex.dxil";
    auto const surface_ps = material_shader("SurfaceProducts.dxil");
    auto const shared_surface_ps = material_shader("SurfaceProductsShared.dxil");
    auto const visibility_vs = assets / "VisibilityVertex.dxil";
    auto const visibility_identity_ps = material_shader("VisibilityIdentity.dxil");
    auto const visibility_depth_ps = material_shader("VisibilityDepth.dxil");
    auto const visibility_resolve_shared_ps = material_shader("ResolveVisibilityShared.dxil");
    auto const primary_material_ps = material_shader("PrimaryMaterial.dxil");
    auto const reflections_ps = assets / "ScreenReflections.dxil";
    auto const temporal_ps = assets / "TemporalResolve.dxil";
    auto const probes_ps = material_shader("UpdateDiffuseProbes.dxil");
    auto const probes_vs = assets / "ProbeUpdateVertex.dxil";
    auto const material_ps = material_shader("MaterialPreview.dxil");
    auto const sky_ps = assets / "SkyPreview.dxil";

    Description desc(geometry_pipeline);
    desc.pRootSignature = root_.Get();

    desc.vertex = shadow_vs;
    desc.pixel = shadow_ps;
    create_pipeline(desc, shadow_pipeline_, "Create shadow depth pipeline");
    desc.vertex = local_shadow_vs;
    create_pipeline(desc, local_shadow_pipeline_, "Create local shadow depth pipeline");

    desc.vertex = surface_vs;
    desc.NumRenderTargets = 4U;
    desc.pixel = surface_ps;
    desc.RTVFormats[0] = scene_color_format;
    desc.RTVFormats[1] = scene_color_format;
    desc.RTVFormats[2] = motion_format;
    desc.RTVFormats[3] = surface_id_format;
    create_tail(desc, surface_pipeline_, "Create point and line surface pipelines");

    auto shared_surface = desc;
    shared_surface.pixel = shared_surface_ps;
    shared_surface.NumRenderTargets = 8U;
    shared_surface.RTVFormats[4] = DXGI_FORMAT_R32G32_UINT;
    shared_surface.RTVFormats[5] = DXGI_FORMAT_R32G32B32A32_FLOAT;
    shared_surface.RTVFormats[6] = scene_color_format;
    shared_surface.RTVFormats[7] = scene_color_format;
    create_tail(shared_surface, shared_surface_pipeline_, "Create shared point and line primary pipelines");

    Description identity(geometry_pipeline);
    identity.pRootSignature = root_.Get();
    identity.vertex = visibility_vs;
    identity.pixel = visibility_identity_ps;
    identity.NumRenderTargets = 1U;
    identity.RTVFormats[0] = DXGI_FORMAT_R32G32_UINT;
    create_pipeline(identity, visibility_identity_pipeline_, "Create visibility identity and coverage pipeline");
    identity.pixel = visibility_depth_ps;
    identity.NumRenderTargets = 0U;
    identity.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
    create_pipeline(identity, visibility_depth_pipeline_, "Create camera coverage depth pipelines");

    auto resolved = desc;
    resolved.vertex = preview_vs;
    resolved.InputLayout = {};
    resolved.DepthStencilState.DepthEnable = FALSE;
    resolved.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    resolved.DSVFormat = DXGI_FORMAT_UNKNOWN;
    for (unsigned mask = 1U; mask < regular_.guides.size(); ++mask) {
        resolved.pixel = material_shader("ResolveVisibility-" + std::to_string(mask) + ".dxil");
        resolved.NumRenderTargets = 0;
        for (unsigned index = 0; index < 4; ++index) {
            if (mask & (1U << index))
                resolved.RTVFormats[resolved.NumRenderTargets++] = desc.RTVFormats[index];
        }
        for (unsigned i = resolved.NumRenderTargets; i < 4U; ++i)
            resolved.RTVFormats[i] = DXGI_FORMAT_UNKNOWN;
        create_pipeline(resolved, regular_.guides[mask], "Create visibility guide resolve");
        if (mask & 1U) {
            resolved.pixel = material_shader("ResolveVisibility-" + std::to_string(mask) + "-normal-filter.dxil");
            create_pipeline(resolved, comparison_.guides[mask], "Create normal comparison guide resolve");
        }
    }
    auto resolved_shared = shared_surface;
    resolved_shared.vertex = resolved.vertex;
    resolved_shared.pixel = visibility_resolve_shared_ps;
    resolved_shared.InputLayout = {};
    resolved_shared.DepthStencilState = resolved.DepthStencilState;
    resolved_shared.DSVFormat = DXGI_FORMAT_UNKNOWN;
    create_pipeline(resolved_shared, visibility_resolve_shared_pipeline_, "Create fullscreen shared visibility material resolve");

    shared_surface.vertex = preview_vs;
    shared_surface.InputLayout = {};
    shared_surface.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    shared_surface.pixel = material_shader("TracePrimary.dxil");
    create_pipeline(shared_surface, regular_.software_primary, "Create software primary pipeline");
    shared_surface.pixel = material_shader("TracePrimary-normal-filter.dxil");
    create_pipeline(shared_surface, comparison_.software_primary, "Create software primary normal comparison");

    desc.vertex = view_vs;
    desc.NumRenderTargets = 1U;
    desc.RTVFormats[1] = DXGI_FORMAT_UNKNOWN;
    desc.RTVFormats[2] = DXGI_FORMAT_UNKNOWN;
    desc.RTVFormats[3] = DXGI_FORMAT_UNKNOWN;
    desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL;
    desc.RTVFormats[0] = visibility_format;
    auto map_resolve = desc;
    map_resolve.vertex = preview_vs;
    map_resolve.InputLayout = {};
    map_resolve.DepthStencilState.DepthEnable = FALSE;
    map_resolve.DSVFormat = DXGI_FORMAT_UNKNOWN;
    map_resolve.pixel = material_shader("ResolveMapVisibility.dxil");
    create_pipeline(map_resolve, resolved_map_visibility_, "Create directional visibility resolve");
    create_receiver(map_resolve, receiver_resolved_map_visibility_, "ResolveMapVisibility.dxil");
    map_resolve.pixel = material_shader("ResolveMapVisibility-projected.dxil");
    create_pipeline(map_resolve, projected_map_visibility_, "Create projected directional visibility resolve");
    for (unsigned index = 0U; index < techniques.size(); ++index) {
        if (!techniques[index].shader_file) {
            continue;
        }
        auto const shader = material_shader(techniques[index].shader_file);
        auto       visibility_desc = desc;
        visibility_desc.pixel = shader;
        if (static_cast<Technique>(index) == Technique::RayTraced) {
            visibility_desc.InputLayout = {};
            visibility_desc.vertex = preview_vs;
            visibility_desc.DepthStencilState.DepthEnable = FALSE;
            visibility_desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
            layout_pipelines(visibility_desc, ray_visibility_, "RayVisibility", "Create ray visibility pipeline");
            layout_pipelines(visibility_desc, projected_ray_visibility_, "RayVisibility-projected",
                             "Create projected ray visibility pipeline");
            create_counters(visibility_desc, ray_visibility_counters_, "RayVisibilityCounters.dxil", "Create instrumented ray visibility");
            create_counters(visibility_desc, projected_ray_visibility_counters_, "RayVisibilityCounters-projected.dxil",
                            "Create instrumented projected ray visibility");
            create_receiver(visibility_desc, receiver_ray_visibility_, techniques[index].shader_file);
        } else {
            create_tail(visibility_desc, tail_visibility_[index], "Create point and line visibility pipelines");
        }
    }

    desc.RTVFormats[0] = lighting_format;
    for (unsigned i = 0; i < visibility_local_masks_.size(); ++i) {
        auto mask = desc;
        mask.RTVFormats[0] = local_shadow_mask_format;
        mask.vertex = preview_vs;
        mask.InputLayout = {};
        mask.DepthStencilState.DepthEnable = FALSE;
        mask.DSVFormat = DXGI_FORMAT_UNKNOWN;
        mask.pixel = layout_shader("VisibilityLocalShadowMask", i);
        create_pipeline(mask, visibility_local_masks_[i], "Create visibility buffer local shadow mask");
        mask.pixel = layout_shader("VisibilityLocalShadowMask-projected", i);
        create_pipeline(mask, projected_local_masks_[i], "Create projected local shadow mask");
    }
    auto const lighting_set = [&](Description lighting, auto& set, char const* extended, LightingSet* diagnostics, char const* normal,
                                  bool projected = false, bool compare = false) {
        for (unsigned outputs = 0; outputs < set.general.size(); ++outputs) {
            if (!valid_receiver_outputs(outputs)) {
                continue;
            }
            auto const            responses = outputs & (diffuse_output | specular_output);
            std::filesystem::path file = outputs ? extended : normal;
            if (outputs) {
                auto stem = file.stem().wstring();
                if (outputs & reflection_source_output)
                    stem += L"-source";
                if (responses == diffuse_output || responses == specular_output)
                    stem += responses == diffuse_output ? L"-diffuse" : L"-specular";
                file.replace_filename(stem + L".dxil");
            }
            if (projected)
                file.replace_filename(file.stem().wstring() + L"-projected.dxil");
            lighting.NumRenderTargets = lighting_target_count(outputs);
            for (unsigned slot = 1; slot < 5; ++slot) {
                lighting.RTVFormats[slot] = DXGI_FORMAT_UNKNOWN;
            }
            if (outputs & diffuse_output) {
                lighting.RTVFormats[1] = lighting_format;
                lighting.RTVFormats[2] = scene_color_format;
            }
            if (outputs & specular_output) {
                lighting.RTVFormats[specular_slot(outputs)] = scene_color_format;
            }
            if (outputs & reflection_source_output) {
                lighting.RTVFormats[specular_slot(outputs) + 1U] = lighting_format;
            }
            for (bool trace : {false, true}) {
                auto shader = file;
                if (!trace) {
                    shader.replace_filename(shader.stem().wstring() + L"-no-local-rays.dxil");
                }
                if (compare)
                    shader.replace_filename(shader.stem().wstring() + L"-normal-filter.dxil");
                lighting.pixel = material_shader(shader);
                auto& pipeline = set.select(trace)[outputs];
                if constexpr (std::is_same_v<decltype(pipeline), Variants&>) {
                    create_tail(lighting, pipeline, "Create point and line lighting pipelines");
                } else {
                    create_pipeline(lighting, pipeline, "Create surface lighting resolve");
                }
            }
            if (diagnostics) {
                create_receiver(lighting, (*diagnostics)[outputs], file);
            }
        }
    };
    lighting_set(desc, tail_lighting_, "ShadeScreenDiffuse.dxil", nullptr, "Shade.dxil");

    auto layer_desc = desc;
    layer_desc.vertex = surface_vs;

    layer_desc.NumRenderTargets = 2U;
    layer_desc.RTVFormats[1] = surface_id_format;
    layer_desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    layer_desc.BlendState.IndependentBlendEnable = TRUE;
    auto& layer_blend = layer_desc.BlendState.RenderTarget[0];
    layer_blend.BlendEnable = TRUE;
    layer_blend.SrcBlend = D3D12_BLEND_ONE;
    layer_blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    layer_blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    layer_blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;

    auto blended_refraction_desc = layer_desc;
    blended_refraction_desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL;

    auto layer_depth_desc = layer_desc;
    layer_depth_desc.pixel = view_layer_depth_ps;
    layer_depth_desc.NumRenderTargets = 0U;
    layer_depth_desc.BlendState.IndependentBlendEnable = FALSE;
    layer_depth_desc.BlendState.RenderTarget[0] = opaque_target;
    for (auto& format : layer_depth_desc.RTVFormats) {
        format = DXGI_FORMAT_UNKNOWN;
    }
    layer_depth_desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    layer_depth_desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    create_geometry(layer_depth_desc, blended_refraction_depth_pipeline_, "Create blended refractive section depth pipelines");
    // Full-coverage refraction represents the nearest boundary of a section. A
    // separate depth copy prevents an arbitrary later back face replacing it.
    // Fractional-alpha shading retains the depth-write-off pipelines above.
    auto const layer_set = [&](LayerKernels& set, auto shader) {
        layer_desc.pixel = shader;
        blended_refraction_desc.pixel = layer_desc.pixel;
        create_geometry(layer_desc, set.ordered, "Create ordered view-layer pipelines");
        create_geometry(blended_refraction_desc, set.blended, "Create nearest blended refraction pipelines");
        auto refractive = layer_desc;
        refractive.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        create_geometry(refractive, set.refractive, "Create nearest refractive view-layer pipelines");
    };
    layer_set(raster_layers_, material_shader("ShadeViewLayer-no-local-rays.dxil"));
    for (unsigned i = 0; i < layers_.size(); ++i)
        layer_set(layers_[i], layout_shader("ShadeViewLayer", i));

    auto primary = desc;
    primary.vertex = preview_vs;
    primary.InputLayout = {};
    primary.DepthStencilState.DepthEnable = FALSE;
    primary.DSVFormat = DXGI_FORMAT_UNKNOWN;
    auto resolve = primary;
    for (auto* kernels : {&regular_, &comparison_}) {
        bool const compare = kernels == &comparison_;
        layout_pipelines(primary, kernels->primary_lighting_inline, "ShadePrimary", "Create compressed primary lighting resolve", 1U,
                         compare ? "-normal-filter" : "");
        lighting_set(primary, kernels->primary_lighting, "ShadePrimaryScreenDiffuse.dxil", nullptr, "ShadePrimary.dxil", false, compare);
        lighting_set(primary, kernels->lighting, "ShadeVisibilityScreenDiffuse.dxil", compare ? nullptr : &receiver_visibility_lighting_,
                     "ShadeVisibility.dxil", false, compare);
        lighting_set(primary, kernels->projected, "ShadeVisibilityScreenDiffuse.dxil", nullptr, "ShadeVisibility.dxil", true, compare);
        std::string const suffix = compare ? "-normal-filter.dxil" : ".dxil";
        auto              material = primary;
        material.pixel = material_shader("ShadeVisibilityCompact" + suffix);
        create_pipeline(material, kernels->compact, "Create compact visibility lighting");
        material.pixel = material_shader("ShadeVisibilityCompact-projected" + suffix);
        create_pipeline(material, kernels->projected_compact, "Create projected compact visibility lighting");
        material.NumRenderTargets = 0;
        material.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
        material.pixel = material_shader("ResolveOpaqueMaterial" + suffix);
        create_pipeline(material, kernels->resolve, "Create split visibility material resolve");
        entries_.at(&kernels->resolve).recipe.instrumented = true;
    }
    resolve.pixel = material_shader("ShadeResolvedMaterial.dxil");
    create_pipeline(resolve, resolved_lighting_, "Create split visibility lighting");
    entries_.at(&resolved_lighting_).recipe.instrumented = true;
    resolve.pixel = material_shader("ShadeResolvedMaterial-projected.dxil");
    create_pipeline(resolve, projected_resolved_lighting_, "Create projected split visibility lighting");
    entries_.at(&projected_resolved_lighting_).recipe.instrumented = true;
    primary.pixel = material_shader("VisibilityMaterial.dxil");
    create_pipeline(primary, visibility_material_, "Create visibility material preview");
    primary.pixel = primary_material_ps;
    create_pipeline(primary, primary_material_pipeline_, "Create primary material preview pipeline");
    primary.RTVFormats[0] = visibility_format;
    layout_pipelines(primary, primary_visibility_, "PrimaryVisibility", "Create primary visibility pipeline");
    create_receiver(primary, receiver_primary_visibility_pipeline_, "PrimaryVisibility.dxil");

    desc.pixel = material_ps;
    create_tail(desc, material_pipeline_, "Create point and line material preview pipelines");

    desc.vertex = preview_vs;
    desc.pixel = preview_ps;
    desc.InputLayout = {};
    desc.DepthStencilState.DepthEnable = FALSE;
    desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
    desc.RTVFormats[0] = Device::color_format;
    create_pipeline(desc, preview_pipeline_, "Create preview pipeline");
    desc.pixel = assets / "BuildReceiverLights.dxil";
    desc.RTVFormats[0] = receiver_list_format;
    create_pipeline(desc, receiver_lights_pipeline_, "Create receiver list pipeline");
    desc.pixel = occlusion_ps;
    desc.RTVFormats[0] = visibility_format;
    create_pipeline(desc, occlusion_pipeline_, "Create ambient occlusion pipeline");
    layout_pipelines(desc, ray_ao_, "RayAmbientOcclusion", "Create ray AO pipeline");
    create_counters(desc, ray_ao_counters_, "RayAmbientOcclusionCounters.dxil", "Create instrumented ray AO");
    desc.pixel = sky_ps;
    desc.RTVFormats[0] = lighting_format;
    create_pipeline(desc, sky_pipeline_, "Create HDR sky pipeline");
    desc.RTVFormats[0] = scene_color_format;
    desc.pixel = assets / "SkyTransmittance.dxil";
    create_pipeline(desc, transmittance_pipeline_, "Create atmospheric transmittance pipeline");
    desc.pixel = assets / "SkyMultipleScattering.dxil";
    create_pipeline(desc, multiple_scattering_pipeline_, "Create multiple scattering pipeline");
    desc.pixel = assets / "SkyRadiance.dxil";
    create_pipeline(desc, sky_radiance_pipeline_, "Create sky radiance pipeline");
    desc.pixel = assets / "SkyFilter.dxil";
    create_pipeline(desc, sky_filter_pipeline_, "Create sky lighting pipeline");
    desc.RTVFormats[0] = lighting_format;
    desc.pixel = composition_ps;
    create_pipeline(desc, composition_pipeline_, "Create scene-linear composition pipeline");
    desc.pixel = assets / "ComposeScreenDiffuse.dxil";
    create_pipeline(desc, screen_diffuse_composition_pipeline_, "Create screen-space diffuse composition pipeline");
    desc.pixel = path_denoise_ps;
    create_pipeline(desc, path_denoise_pipeline_, "Create path display denoising pipeline");
    desc.RTVFormats[0] = reference_format;
    auto const path_stage = [&](Pipeline& destination, char const* entry, std::string const& suffix = "-compressed8") {
        desc.pixel = material_shader(std::string(entry) + suffix + ".dxil");
        create_pipeline(desc, destination, "Create path pipeline");
        entries_.at(std::addressof(destination)).recipe.compute = true;
    };
    path_stage(wave_.generate, "PathGenerate");
    path_stage(wave_.advance, "PathAdvance");
    path_stage(wave_.traverse, "PathTraverse");
    for (auto* kernels : {&wave_.shading, &inspected_shading_}) {
        auto const suffix = kernels == &wave_.shading ? "-compressed8" : "-compressed8-inspect";
        path_stage(kernels->shade, "PathShade", suffix);
        path_stage(kernels->shadow, "PathShadow", suffix);
        path_stage(kernels->mesh_light, "PathMeshLight", suffix);
        path_stage(kernels->continuation, "PathContinue", suffix);
        path_stage(kernels->accumulate, "PathAccumulate", suffix);
    }
    path_stage(inspected_without_mesh_, "TraceReferenceOpaque", "-compressed8-no-mesh-proposals-inspect");
    auto const path_variants = [&](PathKernels& paths, std::string const& suffix, bool counters) {
        auto const add = [&](Pipeline& destination, char const* entry, wchar_t const* name) {
            desc.pixel = material_shader(std::string(entry) + suffix + ".dxil");
            create_pipeline(desc, destination, counters ? "Create instrumented path pipeline" : "Create path pipeline", name);
            entries_.at(std::addressof(destination)).recipe.compute = true;
        };
        add(paths.optical, "TraceReference", L"Path transport: optical and participating media");
        add(paths.opaque, "TraceReferenceOpaque", L"Path transport: opaque vacuum");
        add(paths.thin, "TraceReferenceThin", L"Path transport: thin surface");
        add(paths.light_selection, "TraceReferenceAllHits", L"Path transport with all-hit light proposals");
    };
    for (unsigned i = 0; i < paths_.size(); ++i) {
        path_variants(paths_[i], layout_suffixes[i], false);
        path_variants(inspected_paths_[i], std::string(layout_suffixes[i]) + "-inspect", false);
    }
    desc.pixel = material_shader("TraceReferenceOpaque-compressed8-no-mesh-proposals.dxil");
    create_pipeline(desc, opaque_compressed_without_mesh_proposals_, "Create path pipeline",
                    L"Path transport: opaque vacuum without mesh proposals");
    entries_.at(&opaque_compressed_without_mesh_proposals_).recipe.compute = true;
    // The specialized BVH8 walk with counter atomics corrupted environment
    // radiance on RDNA1. The general walk decodes the same compressed nodes.
    path_variants(instrumented_paths_, "Counters", true);
    desc.pixel = probes_ps;
    desc.vertex = probes_vs;
    desc.RTVFormats[0] = lighting_format;
    create_pipeline(desc, probe_pipeline_, "Create diffuse probe pipeline");
    auto const secondary = [&](Pipeline& destination, char const* file) {
        auto recipe = desc;
        recipe.pixel = material_shader(file);
        create_pipeline(recipe, destination, "Create secondary lighting comparison pipeline");
        entries_.at(std::addressof(destination)).recipe.instrumented = true;
    };
    secondary(secondary_probes_, "UpdateDiffuseProbes-secondary.dxil");
    desc.vertex = preview_vs;
    desc.pixel = reflections_ps;
    create_pipeline(desc, reflections_pipeline_, "Create screen reflection pipeline");
    layout_pipelines(desc, ray_reflections_, "RayTracedReflections", "Create software ray reflection pipeline");
    secondary(secondary_rays_, "RayTracedReflections-secondary.dxil");
    create_counters(desc, ray_reflection_counters_, "RayTracedReflectionsCounters.dxil", "Create instrumented ray reflections");
    desc.pixel = temporal_ps;
    desc.NumRenderTargets = 2U;
    desc.RTVFormats[1] = DXGI_FORMAT_R32G32B32A32_UINT;
    create_pipeline(desc, temporal_pipeline_, "Create temporal resolve pipeline");
    desc.NumRenderTargets = 1U;
    desc.RTVFormats[1] = DXGI_FORMAT_UNKNOWN;
    desc.vertex = outline_vs;
    desc.pixel = outline_ps;
    desc.RTVFormats[0] = Device::color_format;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    create_pipeline(desc, outline_pipeline_, "Create selection outline pipeline");
    auto& overlay_blend = desc.BlendState.RenderTarget[0];
    overlay_blend.BlendEnable = TRUE;
    overlay_blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    overlay_blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    overlay_blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    overlay_blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    desc.vertex = overlay_vs;
    desc.pixel = overlay_ps;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    create_pipeline(desc, overlay_pipeline_, "Create viewport overlay pipeline");
    if (cache_)
        cache_->resize(entries_.size());
}

bool FramePipelines::wavefront(FramePlan const& plan, bool instrumented) const { return plan.effective.path_wavefront && !instrumented; }

PathWave::Shading& FramePipelines::path_shading(FramePlan const& plan) {
    return plan.effective.path_pixel ? inspected_shading_ : wave_.shading;
}

FramePipelines::Pipeline& FramePipelines::path_pipeline(FramePlan const& plan, bool instrumented) {
    auto& paths = instrumented ? instrumented_paths_ : (plan.effective.path_pixel ? inspected_paths_ : paths_)[walk_index(plan.effective)];
    if (plan.effective.light_selection == AnalyticLightSelection::WorldAllHits ||
        plan.effective.light_selection == AnalyticLightSelection::UniformAllHits) {
        return paths.light_selection;
    }
    if (plan.complex_path_transport)
        return paths.optical;
    if (plan.thin_path_transport)
        return paths.thin;
    if (!instrumented && !plan.effective.mesh_light_sampling &&
        plan.effective.ray_build.traversal == scene::RayTraversalMethod::Compressed8)
        return plan.effective.path_pixel ? inspected_without_mesh_ : opaque_compressed_without_mesh_proposals_;
    return paths.opaque;
}

FramePipelines::Pipeline& FramePipelines::local_mask_pipeline(FramePlan const& plan) {
    return (plan.can_project_receivers() ? projected_local_masks_ : visibility_local_masks_)[walk_index(plan.effective)];
}

FramePipelines::PrimaryMaterials& FramePipelines::primary_materials(FramePlan const& plan) {
    return plan.effective.normal_comparison.active() ? comparison_ : regular_;
}

FramePipelines::Pipeline& FramePipelines::primary_surface(FramePlan const& plan) {
    if (plan.effective.software_primary())
        return primary_materials(plan).software_primary;
    if (plan.shared_surfaces)
        return visibility_resolve_shared_pipeline_;
    auto const mask = plan.guide_mask();
    return (mask & 1U ? primary_materials(plan) : regular_).guides[mask];
}

FramePipelines::Pipeline& FramePipelines::lighting_pipeline(FramePlan const& plan, unsigned mask) {
    // With a dedicated local blocker mask, the mask pass owns the query.
    bool const projected = plan.can_project_receivers() && includes(plan.pass(Stage::Lighting).reads, FrameProduct::RayScene);
    if (plan.effective.split_material_resolve)
        return projected ? projected_resolved_lighting_ : resolved_lighting_;
    auto& kernels = primary_materials(plan);
    if (plan.compact_material)
        return projected ? kernels.projected_compact : kernels.compact;
    if (plan.effective.shadow_receiver) {
        return receiver_visibility_lighting_[mask];
    }
    auto& family = projected ? kernels.projected : kernels.lighting;
    return family.select(plan.inline_local_shadows() || plan.connected_sun_shadows())[mask];
}

FramePipelines::Pipeline& FramePipelines::primary_lighting_pipeline(FramePlan const& plan, unsigned mask) {
    if (mask == 0 && plan.inline_local_shadows() && walk_index(plan.effective) != 0U)
        return primary_materials(plan).primary_lighting_inline[walk_index(plan.effective)];
    return primary_materials(plan).primary_lighting.select(plan.inline_local_shadows())[mask];
}

std::string FramePipelines::lighting_shader(FramePlan const& plan) {
    auto const mask = frame_layout::receiver_outputs(plan.effective);
    auto&      pipeline = plan.effective.software_primary() ? primary_lighting_pipeline(plan, mask) : lighting_pipeline(plan, mask);
    return stage_shader(pipeline);
}

FramePipelines::Signature FramePipelines::create_ray_diagnostic_root(ID3D12Device& device, std::vector<std::byte> const& root_bytes) {
    TAJS_PROFILE_SCOPE_CATEGORY("Ray.Diagnostics.CreateRoot", diagnostics::Category::Pipeline);
    ComPtr<ID3D12RootSignatureDeserializer> decoded;
    check(D3D12CreateRootSignatureDeserializer(root_bytes.data(), root_bytes.size(), IID_PPV_ARGS(&decoded)),
          "Deserialize ray diagnostic root signature");
    auto                              description = *decoded->GetRootSignatureDesc();
    std::vector<D3D12_ROOT_PARAMETER> parameters(description.pParameters, description.pParameters + description.NumParameters);
    if (parameters.size() != ray_diagnostics_root)
        throw std::logic_error("The ray diagnostic root binding has changed.");
    D3D12_ROOT_PARAMETER counter{};
    counter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    counter.Descriptor = {.ShaderRegister = 0, .RegisterSpace = 3};
    counter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameters.push_back(counter);
    description.NumParameters = static_cast<UINT>(parameters.size());
    description.pParameters = parameters.data();
    ComPtr<ID3DBlob> serialized;
    check(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr),
          "Serialize ray diagnostic root signature");
    ComPtr<ID3D12RootSignature> root;
    check(device.CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
          "Create ray diagnostic root signature");
    return root;
}

FramePipelines::Pipeline FramePipelines::compile(Recipe const& recipe, ID3D12Device& device, bool warm, std::stop_token cancel) {
    auto const shader = load_shader(recipe.shader);
    if (recipe.compute) {
        if (cancel.stop_requested())
            return {};
        TAJS_PROFILE_SCOPE_CATEGORY("GPU.Pipeline.CreateCompute", diagnostics::Category::Pipeline);
        diagnostics::Scope const                detail(recipe.operation, diagnostics::Category::Pipeline);
        D3D12_COMPUTE_PIPELINE_STATE_DESC const desc{.pRootSignature = recipe.description.pRootSignature,
                                                     .CS = bytecode(shader),
                                                     .NodeMask = 0U,
                                                     .CachedPSO = {},
                                                     .Flags = D3D12_PIPELINE_STATE_FLAG_NONE};
        Pipeline                                result;
        check(device.CreateComputePipelineState(&desc, IID_PPV_ARGS(&result)), recipe.operation);
        if (recipe.name)
            check(result->SetName(recipe.name), "Name path compute pipeline");
        if (warm && !cancel.stop_requested())
            graphics::warm_validation_pipeline(device, *result.Get());
        return result;
    }
    auto const vertex = load_shader(recipe.vertex);
    auto       desc = recipe.description;
    desc.VS = bytecode(vertex);
    desc.PS = bytecode(shader);
    if (cancel.stop_requested())
        return {};
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Pipeline.CreateGraphics", diagnostics::Category::Pipeline);
    diagnostics::Scope const detail(recipe.operation, diagnostics::Category::Pipeline);
    Pipeline                 result;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&result)), recipe.operation);
    if (recipe.name)
        check(result->SetName(recipe.name), "Name graphics pipeline");
    if (warm && !cancel.stop_requested())
        graphics::warm_validation_pipeline(device, *result.Get());
    return result;
}

PipelinePreparation FramePipelines::prepare(FramePlan const& plan, NonTriangleTopologies nontriangles, bool refractive, bool blended,
                                            bool ray_counters, bool wait) {
    auto const& frame = plan.effective;
    if (frame.shadow_receiver && nontriangles.any()) {
        return {PipelinePreparation::State::Failed, "Shadow receiver diagnostics require triangle geometry."};
    }
    std::array<Pipeline*, 32 * 3> needed{};
    std::size_t                   count = 0;
    auto const                    add_tail = [&](Variants& variants) {
        for (std::size_t i = 0; i < variants.size(); ++i)
            if (nontriangles[i])
                needed.at(count++) = std::addressof(variants[i]);
    };
    auto const add = [&](Pipeline& pipeline) {
        auto* const destination = std::addressof(pipeline);
        needed.at(count++) = destination;
        if (nontriangles.none())
            return;
        auto& entry = entries_.at(destination);
        if (entry.recipe.geometry)
            add_tail(entry.variants);
    };
    if (plan.pass(Stage::Atmosphere).required) {
        add(transmittance_pipeline_);
        add(multiple_scattering_pipeline_);
        add(sky_radiance_pipeline_);
        add(sky_filter_pipeline_);
    }
    if (plan.pass(Stage::Shadow).required || plan.pass(Stage::LocalShadows).required) {
        add(shadow_pipeline_);
        add(local_shadow_pipeline_);
    }
    bool const depth_prepass = plan.pass(Stage::DepthPrepass).required;
    auto&      raster_surface = plan.shared_surfaces ? shared_surface_pipeline_ : surface_pipeline_;
    if (depth_prepass)
        add(frame.visibility_buffer() && !frame.depth_only ? visibility_identity_pipeline_ : visibility_depth_pipeline_);
    if (plan.pass(Stage::Surface).required) {
        add(primary_surface(plan));
        add_tail(raster_surface);
    }
    if (plan.pass(Stage::Visibility).required && frame.technique != Technique::Off) {
        add(visibility_pipeline(frame, ray_counters && plan.ray_counter_stage() == Stage::Visibility));
        if (nontriangles.any() && resolves_map_visibility(frame))
            add_tail(tail_visibility_[static_cast<unsigned>(frame.technique)]);
    }
    if (plan.pass(Stage::Occlusion).required) {
        add(occlusion_pipeline(frame, ray_counters && plan.ray_counter_stage() == Stage::Occlusion));
    } else if ((plan.uses_probes || frame.uses_screen_diffuse()) && plan.requested.ambient_occlusion &&
               plan.pass(Stage::Lighting).required) {
        // Admission can fail during recording. Warm the AO provider the
        // resolver will actually activate if both diffuse providers fail.
        auto denied = plan.availability;
        denied.screen_diffuse_supported = false;
        denied.probe_grid_valid = false;
        auto const fallback = make_frame_plan(plan.requested, denied);
        if (fallback.executes(Stage::Occlusion)) {
            add(occlusion_pipeline(fallback.effective, ray_counters && fallback.ray_counter_stage() == Stage::Occlusion));
        }
    }
    if (plan.pass(Stage::Probes).required) {
        add(probe_pipeline_);
        if (frame.secondary.active()) {
            add(secondary_probes_);
        }
    }
    if (plan.pass(Stage::ReceiverLights).required) {
        add(receiver_lights_pipeline_);
    }
    if (plan.executes(Stage::LocalShadowMask)) {
        add(local_mask_pipeline(plan));
    }
    if (plan.executes(Stage::MaterialResolve))
        add(primary_materials(plan).resolve);
    if (plan.pass(Stage::Lighting).required) {
        if (plan.pass(Stage::Sky).required) {
            add(sky_pipeline_);
        }
        // Admission can independently drop diffuse or specular. A distinct
        // source and its specular response are admitted together.
        auto const outputs = frame_layout::receiver_outputs(frame);
        for (unsigned mask = 0; mask <= outputs; ++mask) {
            if ((mask & ~outputs) || !valid_receiver_outputs(mask) ||
                ((outputs & reflection_source_output) && (mask & specular_output) && !(mask & reflection_source_output))) {
                continue;
            }
            if (frame.software_primary()) {
                add(primary_lighting_pipeline(plan, mask));
            } else {
                add(lighting_pipeline(plan, mask));
                if (nontriangles.any())
                    add_tail(tail_lighting_.select(plan.inline_local_shadows())[mask]);
            }
        }
        if (outputs & diffuse_output) {
            add(composition_pipeline_);
        }
    }
    bool const reflection_counters =
        ray_counters && plan.pass(Stage::Reflections).required && scene::traces_specular(frame.specular_indirect);
    if (plan.pass(Stage::Reflections).required) {
        if (frame.secondary.active() && scene::traces_specular(frame.specular_indirect)) {
            add(secondary_rays_);
        }
        add(reflection_pipeline(frame, reflection_counters));
    }
    if (plan.pass(Stage::Materials).required) {
        add(frame.software_primary() ? primary_material_pipeline_ : visibility_material_);
        if (frame.visibility_buffer())
            add_tail(material_pipeline_);
    }
    bool const instrument = ray_counters && plan.ray_counter_stage() != Stage::Count;
    if (plan.pass(Stage::Reference).required) {
        if (wavefront(plan, instrument)) {
            add(wave_.generate);
            add(wave_.advance);
            add(wave_.traverse);
            auto& shading = path_shading(plan);
            add(shading.shade);
            add(shading.shadow);
            if (plan.effective.mesh_light_sampling && plan.effective.reference_bounces > 1U)
                add(shading.mesh_light);
            add(shading.continuation);
            add(shading.accumulate);
        } else
            add(path_pipeline(plan, instrument));
    }
    if (plan.pass(Stage::Denoise).required)
        add(path_denoise_pipeline_);
    if (plan.pass(Stage::Composition).required)
        add(frame_layout::diffuse_inputs(frame) ? screen_diffuse_composition_pipeline_ : composition_pipeline_);
    if (plan.pass(Stage::ViewLayers).required) {
        auto& layers = layer_kernels(frame);
        add(layers.ordered);
        if (refractive)
            add(layers.refractive);
        if (blended) {
            add(blended_refraction_depth_pipeline_);
            add(layers.blended);
        }
    }
    if (plan.pass(Stage::Reconstruction).required)
        add(temporal_pipeline_);
    if (plan.available())
        add(preview_pipeline_);
    if (frame.output != Output::ShadowMap) {
        add(outline_pipeline_);
        add(overlay_pipeline_);
    }

    auto const requested = std::span(needed).first(count);
    bool const diagnostic_root =
        std::ranges::any_of(requested, [&](auto* destination) { return entries_.at(destination).recipe.instrumented; });
    if (worker_) {
        for (auto& [destination, entry] : entries_) {
            if (std::ranges::find(requested, destination) == requested.end())
                entry.job.cancel();
        }
        if (!diagnostic_root)
            ray_job_.cancel();
    }

    // Diagnostic variants use the ordinary per-view jobs and shared device cache.
    // Only the extra UAV root signature is specific to instrumentation.
    auto result = diagnostic_root ? prepare_ray_diagnostics(wait) : PipelinePreparation{};
    for (auto* destination : requested) {
        if (*destination)
            continue;
        auto& entry = entries_.at(destination);
        if (entry.recipe.instrumented && !ray_diagnostic_root_)
            continue;
        auto const publish = [&](Pipeline compiled) {
            if (entry.recipe.geometry)
                topology_pipelines_.emplace(compiled.Get(), &entry.variants);
            *destination = std::move(compiled);
        };
        if (cache_ && cache_->at(entry.cache_index)) {
            entry.job.cancel();
            publish(cache_->at(entry.cache_index));
            continue;
        }
        auto const preparation = entry.job.poll(
            worker_, wait, entry.recipe.operation,
            [recipe = entry.recipe, device = device_,
             root = entry.recipe.compute        ? path_root_
                    : entry.recipe.instrumented ? ray_diagnostic_root_
                                                : root_,
             warm = warm_validation_](std::stop_token cancel) mutable {
                recipe.description.pRootSignature = root.Get();
                return compile(recipe, *device.Get(), warm, cancel);
            },
            [&](Pipeline compiled) {
                if (cache_)
                    cache_->at(entry.cache_index) = compiled;
                publish(std::move(compiled));
            });
        if (preparation.state == PipelinePreparation::State::Failed)
            return preparation;
        if (result.state == PipelinePreparation::State::Ready)
            result = preparation;
    }
    return result;
}

PipelinePreparation FramePipelines::prepare_ray_diagnostics(bool wait) {
    if (ray_diagnostic_root_)
        return {};
    return ray_job_.poll(
        worker_, wait, "Create instrumented graphics signature",
        [device = device_, bytes = root_signature_bytes_](std::stop_token) { return create_ray_diagnostic_root(*device.Get(), bytes); },
        [&](Signature result) { ray_diagnostic_root_ = std::move(result); });
}

void FramePipelines::retry() {
    for (auto& [destination, entry] : entries_)
        entry.job.retry();
    ray_job_.retry();
}

PrimitivePipelines FramePipelines::geometry(ID3D12PipelineState* triangles) const {
    auto const& variants = *topology_pipelines_.at(triangles);
    return {variants[0].Get(), variants[1].Get(), triangles};
}
} // namespace tajs::renderer
