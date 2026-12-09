#include "engine/renderer/frame/frame_pipelines.h"
#include "engine/core/diagnostics/diagnostics.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/scene.h"
#include "engine/renderer/materials/material_textures.h"

#include <limits>
#include <stdexcept>
#include <string>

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
     .InputSlot = 0U,
     .AlignedByteOffset = d3d_uint<offsetof(Vertex, uv1)>(),
     .InputSlotClass = per_vertex,
     .InstanceDataStepRate = 0U},
    {.SemanticName = "COLOR",
     .SemanticIndex = 1U,
     .Format = float4_format,
     .InputSlot = 0U,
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

FramePipelines::FramePipelines(Device& graphics, std::filesystem::path const& assets, unsigned material_capacity,
                               graphics::DescriptorHeap const& material_samplers) {
    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.Pipelines.CreateAll", diagnostics::Category::Pipeline);
    shader_directory_ = assets;
    auto&      device = graphics.native();
    auto const create_pipeline = [&](D3D12_GRAPHICS_PIPELINE_STATE_DESC const& desc, ComPtr<ID3D12PipelineState>& pipeline,
                                     char const* operation) {
        TAJS_PROFILE_SCOPE_CATEGORY("GPU.Pipeline.CreateGraphics", diagnostics::Category::Pipeline);
        diagnostics::Scope const detail(operation, diagnostics::Category::Pipeline);
        check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline)), operation);
    };
    auto const create_geometry = [&](D3D12_GRAPHICS_PIPELINE_STATE_DESC const& desc, ComPtr<ID3D12PipelineState>& triangles,
                                     char const* operation) {
        create_pipeline(desc, triangles, operation);
        auto& variants = topology_pipelines_[triangles.Get()];
        for (unsigned topology = 0; topology < variants.size(); ++topology) {
            auto variant = desc;
            variant.PrimitiveTopologyType = topology == 0 ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT : D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
            variant.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            create_pipeline(variant, variants[topology], operation);
        }
    };
    D3D12_DESCRIPTOR_RANGE texture_ranges[4]{};
    D3D12_ROOT_PARAMETER   parameters[surface_instances_root + 1U]{};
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
    bool const extended = material_capacity > MaterialTextures::tier1_capacity;
    bool const direct_bindless = extended && graphics.capabilities().direct_heap_indexing;
    material_shader_suffix_ = extended ? (direct_bindless ? "-bindless" : "-extended") : "";
    D3D12_DESCRIPTOR_RANGE const materials{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                                           .NumDescriptors = extended ? std::numeric_limits<UINT>::max() : material_capacity,
                                           .BaseShaderRegister = 0U,
                                           .RegisterSpace = 1U,
                                           .OffsetInDescriptorsFromTableStart = 0U};
    parameters[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[6].DescriptorTable = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &materials};
    parameters[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    constexpr D3D12_DESCRIPTOR_RANGE scene_views{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                                                 .NumDescriptors = scene_table_size,
                                                 .BaseShaderRegister = 116U,
                                                 .RegisterSpace = 0U,
                                                 .OffsetInDescriptorsFromTableStart = 0U};
    parameters[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[8].DescriptorTable = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &scene_views};
    // Probe update vertices read the bounded request buffer in this shared table.
    parameters[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    parameters[surface_instances_root].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[surface_instances_root].Descriptor = {.ShaderRegister = 0U, .RegisterSpace = 2U};
    parameters[surface_instances_root].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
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
    constexpr D3D12_DESCRIPTOR_RANGE material_sampler_range{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER,
                                                            .NumDescriptors = material_sampler_count,
                                                            .BaseShaderRegister = 1U,
                                                            .RegisterSpace = 0U,
                                                            .OffsetInDescriptorsFromTableStart = 0U};
    parameters[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[7].DescriptorTable = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &material_sampler_range};
    parameters[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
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
                                                       (direct_bindless ? D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                                                                              D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED
                                                                        : D3D12_ROOT_SIGNATURE_FLAG_NONE)};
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

    auto const load_material_shader = [&](std::filesystem::path file) {
        if (extended) {
            static_cast<void>(file.replace_filename(file.stem().wstring() + (direct_bindless ? L"-bindless.dxil" : L"-extended.dxil")));
        }
        return load_shader(assets / file);
    };
    auto const shadow_vs = load_shader(assets / "ShadowVertex.dxil");
    auto const shadow_ps = load_material_shader("ShadowCoverage.dxil");
    auto const local_shadow_vs = load_shader(assets / "LocalShadowVertex.dxil");
    auto const view_vs = load_shader(assets / "ViewVertex.dxil");
    auto const lighting_ps = load_material_shader("Shade.dxil");
    auto const view_layer_ps = load_material_shader("ShadeViewLayer.dxil");
    auto const view_layer_depth_ps = load_material_shader("ViewLayerDepth.dxil");
    auto const composition_ps = load_shader(assets / "ComposeRadiance.dxil");
    auto const path_denoise_ps = load_shader(assets / "DenoisePath.dxil");
    auto const preview_vs = load_shader(assets / "PreviewVertex.dxil");
    auto const preview_ps = load_shader(assets / "PreviewPixel.dxil");
    auto const outline_vs = load_shader(assets / "OutlineVertex.dxil");
    auto const outline_ps = load_shader(assets / "OutlinePixel.dxil");
    auto const overlay_vs = load_shader(assets / "OverlayVertex.dxil");
    auto const overlay_ps = load_shader(assets / "OverlayPixel.dxil");
    auto const occlusion_ps = load_shader(assets / "AmbientOcclusion.dxil");
    auto const ray_ao_ps = load_material_shader("RayAmbientOcclusion.dxil");
    auto const surface_vs = load_shader(assets / "SurfaceVertex.dxil");
    auto const surface_ps = load_material_shader("SurfaceProducts.dxil");
    auto const shared_surface_ps = load_material_shader("SurfaceProductsShared.dxil");
    auto const visibility_vs = load_shader(assets / "VisibilityVertex.dxil");
    auto const visibility_identity_ps = load_material_shader("VisibilityIdentity.dxil");
    auto const visibility_depth_ps = load_material_shader("VisibilityDepth.dxil");
    auto const visibility_resolve_ps = load_material_shader("ResolveVisibility.dxil");
    auto const visibility_resolve_shared_ps = load_material_shader("ResolveVisibilityShared.dxil");
    auto const visibility_lighting_ps = load_material_shader("ShadeVisibility.dxil");
    auto const software_primary_ps = load_material_shader("TracePrimary.dxil");
    auto const primary_lighting_ps = load_material_shader("ShadePrimary.dxil");
    auto const primary_visibility_ps = load_material_shader("PrimaryVisibility.dxil");
    auto const primary_material_ps = load_material_shader("PrimaryMaterial.dxil");
    auto const reflections_ps = load_shader(assets / "ScreenReflections.dxil");
    auto const hybrid_reflections_ps = load_material_shader("HybridReflections.dxil");
    auto const temporal_ps = load_shader(assets / "TemporalResolve.dxil");
    auto const probes_ps = load_material_shader("UpdateDiffuseProbes.dxil");
    auto const probes_vs = load_shader(assets / "ProbeUpdateVertex.dxil");
    auto const material_ps = load_material_shader("MaterialPreview.dxil");
    auto const sky_ps = load_shader(assets / "SkyPreview.dxil");
    auto const path_ps = load_material_shader("TraceReference.dxil");
    auto const path_opaque_ps = load_material_shader("TraceReferenceOpaque.dxil");

    auto desc = geometry_pipeline;
    desc.pRootSignature = root_.Get();

    desc.VS = bytecode(shadow_vs);
    desc.PS = bytecode(shadow_ps);
    create_pipeline(desc, shadow_pipeline_, "Create shadow depth pipeline");
    desc.VS = bytecode(local_shadow_vs);
    create_pipeline(desc, local_shadow_pipeline_, "Create local shadow depth pipeline");

    desc.VS = bytecode(surface_vs);
    desc.NumRenderTargets = 4U;
    desc.PS = bytecode(surface_ps);
    desc.RTVFormats[0] = scene_color_format;
    desc.RTVFormats[1] = scene_color_format;
    desc.RTVFormats[2] = motion_format;
    desc.RTVFormats[3] = surface_id_format;
    create_geometry(desc, surface_pipeline_, "Create camera surface pipelines");

    auto shared_surface = desc;
    shared_surface.PS = bytecode(shared_surface_ps);
    shared_surface.NumRenderTargets = 8U;
    shared_surface.RTVFormats[4] = DXGI_FORMAT_R32G32_UINT;
    shared_surface.RTVFormats[5] = DXGI_FORMAT_R32G32B32A32_FLOAT;
    shared_surface.RTVFormats[6] = scene_color_format;
    shared_surface.RTVFormats[7] = scene_color_format;
    create_geometry(shared_surface, shared_surface_pipeline_, "Create shared raster primary pipelines");
    auto prepassed = desc;
    prepassed.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    prepassed.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL;
    create_geometry(prepassed, surface_prepassed_pipeline_, "Create depth-tested camera surface pipelines");
    auto shared_prepassed = shared_surface;
    shared_prepassed.DepthStencilState = prepassed.DepthStencilState;
    create_geometry(shared_prepassed, shared_surface_prepassed_pipeline_, "Create depth-tested shared primary pipelines");

    auto identity = geometry_pipeline;
    identity.pRootSignature = root_.Get();
    identity.VS = bytecode(visibility_vs);
    identity.PS = bytecode(visibility_identity_ps);
    identity.NumRenderTargets = 1U;
    identity.RTVFormats[0] = DXGI_FORMAT_R32G32_UINT;
    create_pipeline(identity, visibility_identity_pipeline_, "Create visibility identity and coverage pipeline");
    identity.PS = bytecode(visibility_depth_ps);
    identity.NumRenderTargets = 0U;
    identity.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
    create_geometry(identity, visibility_depth_pipeline_, "Create camera coverage depth pipelines");

    auto resolved = desc;
    resolved.VS = bytecode(preview_vs);
    resolved.PS = bytecode(visibility_resolve_ps);
    resolved.InputLayout = {};
    resolved.DepthStencilState.DepthEnable = FALSE;
    resolved.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    resolved.DSVFormat = DXGI_FORMAT_UNKNOWN;
    create_pipeline(resolved, visibility_resolve_pipeline_, "Create fullscreen visibility material resolve");
    auto resolved_shared = shared_surface;
    resolved_shared.VS = resolved.VS;
    resolved_shared.PS = bytecode(visibility_resolve_shared_ps);
    resolved_shared.InputLayout = {};
    resolved_shared.DepthStencilState = resolved.DepthStencilState;
    resolved_shared.DSVFormat = DXGI_FORMAT_UNKNOWN;
    create_pipeline(resolved_shared, visibility_resolve_shared_pipeline_, "Create fullscreen shared visibility material resolve");

    shared_surface.VS = bytecode(preview_vs);
    shared_surface.PS = bytecode(software_primary_ps);
    shared_surface.InputLayout = {};
    shared_surface.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    create_pipeline(shared_surface, software_primary_pipeline_, "Create software primary pipeline");

    desc.VS = bytecode(view_vs);
    desc.NumRenderTargets = 1U;
    desc.RTVFormats[1] = DXGI_FORMAT_UNKNOWN;
    desc.RTVFormats[2] = DXGI_FORMAT_UNKNOWN;
    desc.RTVFormats[3] = DXGI_FORMAT_UNKNOWN;
    desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL;
    desc.RTVFormats[0] = visibility_format;
    for (unsigned index = 0U; index < techniques.size(); ++index) {
        auto const shader = load_material_shader(techniques[index].shader_file);
        auto       visibility_desc = desc;
        visibility_desc.PS = bytecode(shader);
        if (static_cast<Technique>(index) == Technique::RayTraced) {
            visibility_desc.InputLayout = {};
            visibility_desc.VS = bytecode(preview_vs);
            visibility_desc.DepthStencilState.DepthEnable = FALSE;
            visibility_desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
        }
        if (static_cast<Technique>(index) == Technique::RayTraced) {
            create_pipeline(visibility_desc, visibility_pipelines_[index], "Create ray visibility pipeline");
        } else {
            create_geometry(visibility_desc, visibility_pipelines_[index], "Create visibility pipelines");
        }
    }

    desc.PS = bytecode(lighting_ps);
    desc.RTVFormats[0] = lighting_format;
    create_geometry(desc, lighting_pipeline_, "Create lighting pipelines");

    auto layer_desc = desc;
    layer_desc.VS = bytecode(surface_vs);
    layer_desc.PS = bytecode(view_layer_ps);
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
    create_geometry(layer_desc, view_layer_pipeline_, "Create ordered view-layer pipelines");
    auto blended_refraction_desc = layer_desc;
    blended_refraction_desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL;
    create_geometry(blended_refraction_desc, blended_refraction_pipeline_, "Create nearest blended refraction pipelines");
    auto layer_depth_desc = layer_desc;
    layer_depth_desc.PS = bytecode(view_layer_depth_ps);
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
    layer_desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    create_geometry(layer_desc, refractive_layer_pipeline_, "Create nearest refractive view-layer pipelines");

    auto primary = desc;
    primary.VS = bytecode(preview_vs);
    primary.PS = bytecode(primary_lighting_ps);
    primary.InputLayout = {};
    primary.DepthStencilState.DepthEnable = FALSE;
    primary.DSVFormat = DXGI_FORMAT_UNKNOWN;
    create_pipeline(primary, primary_lighting_pipeline_, "Create primary surface lighting pipeline");
    primary.PS = bytecode(visibility_lighting_ps);
    create_pipeline(primary, visibility_lighting_pipeline_, "Create visibility lighting resolve pipeline");
    primary.PS = bytecode(primary_material_ps);
    create_pipeline(primary, primary_material_pipeline_, "Create primary material preview pipeline");
    primary.PS = bytecode(primary_visibility_ps);
    primary.RTVFormats[0] = visibility_format;
    create_pipeline(primary, primary_visibility_pipeline_, "Create primary visibility pipeline");

    desc.PS = bytecode(material_ps);
    create_geometry(desc, material_pipeline_, "Create material preview pipelines");

    desc.VS = bytecode(preview_vs);
    desc.PS = bytecode(preview_ps);
    desc.InputLayout = {};
    desc.DepthStencilState.DepthEnable = FALSE;
    desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
    desc.RTVFormats[0] = Device::color_format;
    create_pipeline(desc, preview_pipeline_, "Create preview pipeline");
    desc.PS = bytecode(occlusion_ps);
    desc.RTVFormats[0] = visibility_format;
    create_pipeline(desc, occlusion_pipeline_, "Create ambient occlusion pipeline");
    desc.PS = bytecode(ray_ao_ps);
    create_pipeline(desc, ray_ao_pipeline_, "Create ray-traced AO pipeline");
    desc.PS = bytecode(sky_ps);
    desc.RTVFormats[0] = lighting_format;
    create_pipeline(desc, sky_pipeline_, "Create HDR sky pipeline");
    desc.PS = bytecode(composition_ps);
    create_pipeline(desc, composition_pipeline_, "Create scene-linear composition pipeline");
    desc.PS = bytecode(path_denoise_ps);
    create_pipeline(desc, path_denoise_pipeline_, "Create path display denoising pipeline");
    desc.PS = bytecode(path_ps);
    desc.RTVFormats[0] = reference_format;
    ray_diagnostic_template_ = desc;
    ray_diagnostic_template_.VS = {};
    ray_diagnostic_template_.PS = {};
    create_pipeline(desc, path_pipeline_, "Create software reference pipeline");
    check(path_pipeline_->SetName(L"Path transport: optical and participating media"), "Name general path pipeline");
    desc.PS = bytecode(path_opaque_ps);
    create_pipeline(desc, path_opaque_pipeline_, "Create opaque software reference pipeline");
    check(path_opaque_pipeline_->SetName(L"Path transport: opaque vacuum"), "Name opaque path pipeline");
    desc.PS = bytecode(probes_ps);
    desc.VS = bytecode(probes_vs);
    desc.RTVFormats[0] = lighting_format;
    create_pipeline(desc, probe_pipeline_, "Create diffuse probe pipeline");
    desc.VS = bytecode(preview_vs);
    desc.PS = bytecode(reflections_ps);
    create_pipeline(desc, reflections_pipeline_, "Create screen reflection pipeline");
    desc.PS = bytecode(hybrid_reflections_ps);
    create_pipeline(desc, hybrid_reflections_pipeline_, "Create hybrid reflection pipeline");
    desc.PS = bytecode(temporal_ps);
    desc.NumRenderTargets = 2U;
    desc.RTVFormats[1] = DXGI_FORMAT_R32G32B32A32_UINT;
    create_pipeline(desc, temporal_pipeline_, "Create temporal resolve pipeline");
    desc.NumRenderTargets = 1U;
    desc.RTVFormats[1] = DXGI_FORMAT_UNKNOWN;
    desc.VS = bytecode(outline_vs);
    desc.PS = bytecode(outline_ps);
    desc.RTVFormats[0] = Device::color_format;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    create_pipeline(desc, outline_pipeline_, "Create selection outline pipeline");
    auto& overlay_blend = desc.BlendState.RenderTarget[0];
    overlay_blend.BlendEnable = TRUE;
    overlay_blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    overlay_blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    overlay_blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    overlay_blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    desc.VS = bytecode(overlay_vs);
    desc.PS = bytecode(overlay_ps);
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    create_pipeline(desc, overlay_pipeline_, "Create viewport overlay pipeline");
}

void FramePipelines::prepare_ray_diagnostics(graphics::Device& graphics) {
    if (path_counter_pipeline_ && path_opaque_counter_pipeline_)
        return;
    TAJS_PROFILE_SCOPE_CATEGORY("Ray.Diagnostics.CreatePipelines", diagnostics::Category::Pipeline);
    ComPtr<ID3D12RootSignatureDeserializer> decoded;
    check(D3D12CreateRootSignatureDeserializer(root_signature_bytes_.data(), root_signature_bytes_.size(), IID_PPV_ARGS(&decoded)),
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
    check(graphics.native().CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
          "Create ray diagnostic root signature");
    auto const vertex = load_shader(shader_directory_ / "PreviewVertex.dxil");
    auto const optical = load_shader(shader_directory_ / ("TraceReferenceCounters" + material_shader_suffix_ + ".dxil"));
    auto const opaque = load_shader(shader_directory_ / ("TraceReferenceOpaqueCounters" + material_shader_suffix_ + ".dxil"));
    auto       description_pipeline = ray_diagnostic_template_;
    description_pipeline.pRootSignature = root.Get();
    description_pipeline.VS = bytecode(vertex);
    description_pipeline.PS = bytecode(optical);
    ComPtr<ID3D12PipelineState> optical_pipeline, opaque_pipeline;
    check(graphics.native().CreateGraphicsPipelineState(&description_pipeline, IID_PPV_ARGS(&optical_pipeline)),
          "Create instrumented optical software path pipeline");
    description_pipeline.PS = bytecode(opaque);
    check(graphics.native().CreateGraphicsPipelineState(&description_pipeline, IID_PPV_ARGS(&opaque_pipeline)),
          "Create instrumented opaque software path pipeline");
    check(optical_pipeline->SetName(L"Instrumented path transport: optical and participating media"),
          "Name instrumented optical path pipeline");
    check(opaque_pipeline->SetName(L"Instrumented path transport: opaque vacuum"), "Name instrumented opaque path pipeline");
    ray_diagnostic_root_ = std::move(root);
    path_counter_pipeline_ = std::move(optical_pipeline);
    path_opaque_counter_pipeline_ = std::move(opaque_pipeline);
}

PrimitivePipelines FramePipelines::geometry(ID3D12PipelineState* triangles) const {
    auto const& variants = topology_pipelines_.at(triangles);
    return {variants[0].Get(), variants[1].Get(), triangles};
}
} // namespace tajs::renderer
