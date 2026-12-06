#include "engine/renderer/frame/frame_pipelines.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/scene.h"
#include "engine/renderer/materials/material_textures.h"

#include <limits>
#include <stdexcept>
#include <string>

namespace tajs::renderer
    {
    namespace
        {
        using namespace DirectX;
        using namespace frame_layout;
        using graphics::check;
        using graphics::d3d_uint;
        using graphics::Device;
        using graphics::load_shader;
        using Microsoft::WRL::ComPtr;

        constexpr auto                     per_vertex      = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        constexpr auto                     per_instance    = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
        constexpr auto                     float2_format   = DXGI_FORMAT_R32G32_FLOAT;
        constexpr auto                     float3_format   = DXGI_FORMAT_R32G32B32_FLOAT;
        constexpr auto                     float4_format   = DXGI_FORMAT_R32G32B32A32_FLOAT;
        constexpr D3D12_INPUT_ELEMENT_DESC vertex_layout[] = {
                {
                .SemanticName = "POSITION",
                .SemanticIndex = 0U,
                .Format = float3_format,
                .InputSlot = 0U,
                .AlignedByteOffset = d3d_uint <offsetof(Vertex, position)>(),
                .InputSlotClass = per_vertex,
                .InstanceDataStepRate = 0U
                },
                {
                .SemanticName = "NORMAL",
                .SemanticIndex = 0U,
                .Format = float3_format,
                .InputSlot = 0U,
                .AlignedByteOffset = d3d_uint <offsetof(Vertex, normal)>(),
                .InputSlotClass = per_vertex,
                .InstanceDataStepRate = 0U
                },
                {
                .SemanticName = "TEXCOORD",
                .SemanticIndex = 0U,
                .Format = float2_format,
                .InputSlot = 0U,
                .AlignedByteOffset = d3d_uint <offsetof(Vertex, uv)>(),
                .InputSlotClass = per_vertex,
                .InstanceDataStepRate = 0U
                },
                {
                .SemanticName = "TANGENT",
                .SemanticIndex = 0U,
                .Format = float4_format,
                .InputSlot = 0U,
                .AlignedByteOffset = d3d_uint <offsetof(Vertex, tangent)>(),
                .InputSlotClass = per_vertex,
                .InstanceDataStepRate = 0U
                },
                {
                .SemanticName = "TEXCOORD",
                .SemanticIndex = 1U,
                .Format = float2_format,
                .InputSlot = 0U,
                .AlignedByteOffset = d3d_uint <offsetof(Vertex, uv1)>(),
                .InputSlotClass = per_vertex,
                .InstanceDataStepRate = 0U
                },
                {
                .SemanticName = "TRANSFORM",
                .SemanticIndex = 0U,
                .Format = float3_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, axes)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "TRANSFORM",
                .SemanticIndex = 1U,
                .Format = float3_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, axes) + sizeof(XMFLOAT3)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "TRANSFORM",
                .SemanticIndex = 2U,
                .Format = float3_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, axes) + 2U * sizeof(XMFLOAT3)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "NORMAL",
                .SemanticIndex = 1U,
                .Format = float3_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, normal_axes)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "NORMAL",
                .SemanticIndex = 2U,
                .Format = float3_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, normal_axes) + sizeof(XMFLOAT3)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "NORMAL",
                .SemanticIndex = 3U,
                .Format = float3_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, normal_axes) + 2U * sizeof(XMFLOAT3)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "INSTANCE",
                .SemanticIndex = 0U,
                .Format = float3_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, origin)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "INSTANCE",
                .SemanticIndex = 1U,
                .Format = DXGI_FORMAT_R32_UINT,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, source_row_orientation)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "COLOR",
                .SemanticIndex = 0U,
                .Format = float4_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, color_opacity)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 0U,
                .Format = float4_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, material_factors)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 1U,
                .Format = float4_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, emission_cutoff)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 2U,
                .Format = DXGI_FORMAT_R32G32B32A32_UINT,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, textures)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 3U,
                .Format = DXGI_FORMAT_R32G32_UINT,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, textures) + 4U * sizeof(std::uint32_t)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 4U,
                .Format = float4_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, dielectric)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 5U,
                .Format = float4_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, coat)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 6U,
                .Format = float4_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, sheen)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 7U,
                .Format = float4_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, transmission)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 8U,
                .Format = float4_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, attenuation)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 9U,
                .Format = float4_format,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, diffuse_transmission)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 10U,
                .Format = DXGI_FORMAT_R32G32B32A32_UINT,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, maps)>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 11U,
                .Format = DXGI_FORMAT_R32G32B32A32_UINT,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, maps) + 16U>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                {
                .SemanticName = "MATERIAL",
                .SemanticIndex = 12U,
                .Format = DXGI_FORMAT_R32G32B32A32_UINT,
                .InputSlot = 1U,
                .AlignedByteOffset = d3d_uint <offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, maps) + 32U>(),
                .InputSlotClass = per_instance,
                .InstanceDataStepRate = 1U
                },
                };

        D3D12_SHADER_BYTECODE bytecode(std::vector <std::byte> const & shader)
            {
            return {.pShaderBytecode = shader . data(), .BytecodeLength = shader . size()};
            }
        } // namespace

    FramePipelines::FramePipelines(
            Device &                         graphics,
            std::filesystem::path const &    assets,
            unsigned                         material_capacity,
            graphics::DescriptorHeap const & material_samplers
            )
        {
        auto &                 device = graphics . native();
        D3D12_DESCRIPTOR_RANGE texture_ranges[4]{};
        D3D12_ROOT_PARAMETER   parameters[surface_instances_root + 1U]{};
        parameters[0] . ParameterType           = D3D12_ROOT_PARAMETER_TYPE_CBV;
        parameters[0] . Descriptor              = {.ShaderRegister = 0U, .RegisterSpace = 0U};
        parameters[2] . ParameterType           = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[2] . Constants               = {.ShaderRegister = 1U, .RegisterSpace = 0U, .Num32BitValues = pass_constant_count};
        for (unsigned index = 0U; index < std::size(texture_ranges); ++index)
            {
            static constexpr unsigned texture_parameters[] = {1U, 3U, 4U, 5U};
            texture_ranges[index]      = {
                    .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                    .NumDescriptors = 1U,
                    .BaseShaderRegister = index,
                    .RegisterSpace = 0U,
                    .OffsetInDescriptorsFromTableStart = 0U
                    };
            auto & texture             = parameters[texture_parameters[index]];
            texture . ParameterType    = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            texture . DescriptorTable  = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &texture_ranges[index]};
            texture . ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            }
        bool const                   extended = material_capacity > MaterialTextures::tier1_capacity;
        D3D12_DESCRIPTOR_RANGE const materials{
                .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                .NumDescriptors = extended ? std::numeric_limits <UINT>::max() : material_capacity,
                .BaseShaderRegister = 0U,
                .RegisterSpace = 1U,
                .OffsetInDescriptorsFromTableStart = 0U
                };
        parameters[6] . ParameterType    = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[6] . DescriptorTable  = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &materials};
        parameters[6] . ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        constexpr D3D12_DESCRIPTOR_RANGE scene_views{
                .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                .NumDescriptors = scene_table_size,
                .BaseShaderRegister = 116U,
                .RegisterSpace = 0U,
                .OffsetInDescriptorsFromTableStart = 0U
                };
        parameters[8] . ParameterType                         = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[8] . DescriptorTable                       = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &scene_views};
        parameters[8] . ShaderVisibility                      = D3D12_SHADER_VISIBILITY_PIXEL;
        parameters[surface_instances_root] . ParameterType    = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[surface_instances_root] . Descriptor       = {.ShaderRegister = 0U, .RegisterSpace = 2U};
        parameters[surface_instances_root] . ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
        constexpr D3D12_STATIC_SAMPLER_DESC sampler{
                .Filter           = D3D12_FILTER_MIN_MAG_MIP_POINT,
                .AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                .AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                .AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                .MipLODBias        = 0.0F,
                .MaxAnisotropy    = 1U,
                .ComparisonFunc   = D3D12_COMPARISON_FUNC_ALWAYS,
                .BorderColor      = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK,
                .MinLOD           = 0.0F,
                .MaxLOD           = D3D12_FLOAT32_MAX,
                .ShaderRegister   = 0U,
                .RegisterSpace    = 0U,
                .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL
                };
        constexpr D3D12_TEXTURE_ADDRESS_MODE address_modes[] = {
                D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                D3D12_TEXTURE_ADDRESS_MODE_MIRROR
                };
        for (unsigned index = 0U; index < material_sampler_count; ++index)
            {
            D3D12_SAMPLER_DESC const material{
                    .Filter         = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
                    .AddressU       = address_modes[index / 3U],
                    .AddressV       = address_modes[index % 3U],
                    .AddressW       = D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                    .MipLODBias     = 0.0F,
                    .MaxAnisotropy  = 1U,
                    .ComparisonFunc = D3D12_COMPARISON_FUNC_NONE,
                    .BorderColor    = {},
                    .MinLOD         = 0.0F,
                    .MaxLOD         = D3D12_FLOAT32_MAX
                    };
            device . CreateSampler(&material, material_samplers . cpu(index));
            }
        constexpr D3D12_DESCRIPTOR_RANGE material_sampler_range{
                .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER,
                .NumDescriptors = material_sampler_count,
                .BaseShaderRegister = 1U,
                .RegisterSpace = 0U,
                .OffsetInDescriptorsFromTableStart = 0U
                };
        parameters[7] . ParameterType                     = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[7] . DescriptorTable                   = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &material_sampler_range};
        parameters[7] . ShaderVisibility                  = D3D12_SHADER_VISIBILITY_PIXEL;
        auto environment_sampler                          = sampler;
        environment_sampler . Filter                      = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        environment_sampler . AddressU                    = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        environment_sampler . ShaderRegister              = 10U;
        D3D12_STATIC_SAMPLER_DESC const static_samplers[] = {sampler, environment_sampler};
        D3D12_ROOT_SIGNATURE_DESC const signature{
                .NumParameters = d3d_uint <std::size(parameters)>(),
                .pParameters = parameters,
                .NumStaticSamplers = d3d_uint <std::size(static_samplers)>(),
                .pStaticSamplers = static_samplers,
                .Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
                };
        ComPtr <ID3DBlob> serialized;
        ComPtr <ID3DBlob> errors;
        HRESULT const     signature_result = D3D12SerializeRootSignature(
                                                                         &signature,
                                                                         D3D_ROOT_SIGNATURE_VERSION_1,
                                                                         &serialized,
                                                                         &errors
                                                                        );
        if (FAILED(signature_result) && errors != nullptr)
            {
            auto const * message = static_cast <char const *>(errors -> GetBufferPointer());
            auto const size = errors -> GetBufferSize();
            throw std::runtime_error(std::string(message, size));
            }
        check(signature_result, "Serialize frame root signature");
        check(
              device . CreateRootSignature(
                                           0U,
                                           serialized -> GetBufferPointer(),
                                           serialized -> GetBufferSize(),
                                           IID_PPV_ARGS(&root_)
                                          ),
              "Create frame root signature"
             );

        auto const load_material_shader = [&](std::filesystem::path file)
            {
            if (extended)
                {
                static_cast <void>(file . replace_filename(file . stem() . wstring() + L"-extended.dxil"));
                }
            return load_shader(assets / file);
            };
        auto const shadow_vs             = load_shader(assets / "ShadowVertex.dxil");
        auto const shadow_ps             = load_material_shader("ShadowCoverage.dxil");
        auto const local_shadow_vs       = load_shader(assets / "LocalShadowVertex.dxil");
        auto const view_vs               = load_shader(assets / "ViewVertex.dxil");
        auto const lighting_ps           = load_material_shader("Shade.dxil");
        auto const preview_vs            = load_shader(assets / "PreviewVertex.dxil");
        auto const preview_ps            = load_shader(assets / "PreviewPixel.dxil");
        auto const outline_vs            = load_shader(assets / "OutlineVertex.dxil");
        auto const outline_ps            = load_shader(assets / "OutlinePixel.dxil");
        auto const overlay_vs            = load_shader(assets / "OverlayVertex.dxil");
        auto const overlay_ps            = load_shader(assets / "OverlayPixel.dxil");
        auto const occlusion_ps          = load_shader(assets / "AmbientOcclusion.dxil");
        auto const ray_ao_ps             = load_material_shader("RayAmbientOcclusion.dxil");
        auto const surface_vs            = load_shader(assets / "SurfaceVertex.dxil");
        auto const surface_ps            = load_material_shader("SurfaceProducts.dxil");
        auto const reflections_ps        = load_shader(assets / "ScreenReflections.dxil");
        auto const hybrid_reflections_ps = load_material_shader("HybridReflections.dxil");
        auto const temporal_ps           = load_shader(assets / "TemporalResolve.dxil");
        auto const probes_ps             = load_material_shader("UpdateDiffuseProbes.dxil");
        auto const material_ps           = load_material_shader("MaterialPreview.dxil");
        auto const sky_ps                = load_shader(assets / "SkyPreview.dxil");
        auto const path_ps               = load_material_shader("TraceReference.dxil");

        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc . pRootSignature                     = root_ . Get();
        desc . SampleMask                         = std::numeric_limits <UINT>::max();
        desc . RasterizerState . FillMode         = D3D12_FILL_MODE_SOLID;
        desc . RasterizerState . CullMode         = D3D12_CULL_MODE_NONE;
        desc . RasterizerState . DepthClipEnable  = TRUE;
        auto & blend                              = desc . BlendState . RenderTarget[0];
        blend . SrcBlend                          = D3D12_BLEND_ONE;
        blend . SrcBlendAlpha                     = D3D12_BLEND_ONE;
        blend . DestBlend                         = D3D12_BLEND_ZERO;
        blend . DestBlendAlpha                    = D3D12_BLEND_ZERO;
        blend . BlendOp                           = D3D12_BLEND_OP_ADD;
        blend . BlendOpAlpha                      = D3D12_BLEND_OP_ADD;
        blend . LogicOp                           = D3D12_LOGIC_OP_NOOP;
        static_assert(static_cast <unsigned>(D3D12_COLOR_WRITE_ENABLE_ALL) <= static_cast <unsigned>(std::numeric_limits <UINT8>::max()));
        blend . RenderTargetWriteMask             = static_cast <UINT8>(D3D12_COLOR_WRITE_ENABLE_ALL);
        desc . DepthStencilState . DepthEnable    = TRUE;
        desc . DepthStencilState . DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        desc . DepthStencilState . DepthFunc      = D3D12_COMPARISON_FUNC_LESS;
        desc . PrimitiveTopologyType              = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc . InputLayout                        = {.pInputElementDescs = vertex_layout, .NumElements = static_cast <UINT>(std::size(vertex_layout))};
        desc . DSVFormat                          = depth_format;
        desc . SampleDesc                         = {.Count = 1U, .Quality = 0U};

        desc . VS = bytecode(shadow_vs);
        desc . PS = bytecode(shadow_ps);
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&shadow_pipeline_)), "Create shadow depth pipeline");
        desc . VS = bytecode(local_shadow_vs);
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&local_shadow_pipeline_)), "Create local shadow depth pipeline");

        desc . VS               = bytecode(surface_vs);
        desc . NumRenderTargets = 4U;
        desc . PS               = bytecode(surface_ps);
        desc . RTVFormats[0]    = scene_color_format;
        desc . RTVFormats[1]    = scene_color_format;
        desc . RTVFormats[2]    = motion_format;
        desc . RTVFormats[3]    = surface_id_format;
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&surface_pipeline_)), "Create camera surface pipeline");

        desc . VS                                 = bytecode(view_vs);
        desc . NumRenderTargets                   = 1U;
        desc . RTVFormats[1]                      = DXGI_FORMAT_UNKNOWN;
        desc . RTVFormats[2]                      = DXGI_FORMAT_UNKNOWN;
        desc . RTVFormats[3]                      = DXGI_FORMAT_UNKNOWN;
        desc . DepthStencilState . DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        desc . DepthStencilState . DepthFunc      = D3D12_COMPARISON_FUNC_EQUAL;
        desc . RTVFormats[0]                      = visibility_format;
        for (unsigned index = 0U; index < techniques . size(); ++index)
            {
            auto const shader          = load_material_shader(techniques[index] . shader_file);
            auto       visibility_desc = desc;
            visibility_desc . PS       = bytecode(shader);
            if (static_cast <Technique>(index) == Technique::RayTraced)
                {
                visibility_desc . InputLayout                     = {};
                visibility_desc . VS                              = bytecode(preview_vs);
                visibility_desc . DepthStencilState . DepthEnable = FALSE;
                visibility_desc . DSVFormat                       = DXGI_FORMAT_UNKNOWN;
                }
            check(
                  device . CreateGraphicsPipelineState(&visibility_desc, IID_PPV_ARGS(&visibility_pipelines_[index])),
                  "Create visibility pipeline"
                 );
            }

        desc . PS            = bytecode(lighting_ps);
        desc . RTVFormats[0] = lighting_format;
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&lighting_pipeline_)), "Create lighting pipeline");

        desc . PS = bytecode(material_ps);
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&material_pipeline_)), "Create material preview pipeline");

        desc . VS                              = bytecode(preview_vs);
        desc . PS                              = bytecode(preview_ps);
        desc . InputLayout                     = {};
        desc . DepthStencilState . DepthEnable = FALSE;
        desc . DSVFormat                       = DXGI_FORMAT_UNKNOWN;
        desc . RTVFormats[0]                   = Device::color_format;
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&preview_pipeline_)), "Create preview pipeline");
        desc . PS            = bytecode(occlusion_ps);
        desc . RTVFormats[0] = visibility_format;
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&occlusion_pipeline_)), "Create ambient occlusion pipeline");
        desc . PS = bytecode(ray_ao_ps);
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&ray_ao_pipeline_)), "Create ray-traced AO pipeline");
        desc . PS            = bytecode(sky_ps);
        desc . RTVFormats[0] = lighting_format;
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&sky_pipeline_)), "Create HDR sky pipeline");
        desc . PS            = bytecode(path_ps);
        desc . RTVFormats[0] = reference_format;
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&path_pipeline_)), "Create software reference pipeline");
        desc . PS            = bytecode(probes_ps);
        desc . RTVFormats[0] = lighting_format;
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&probe_pipeline_)), "Create diffuse probe pipeline");
        desc . PS = bytecode(reflections_ps);
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&reflections_pipeline_)), "Create screen reflection pipeline");
        desc . PS = bytecode(hybrid_reflections_ps);
        check(
              device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&hybrid_reflections_pipeline_)),
              "Create hybrid reflection pipeline"
             );
        desc . PS               = bytecode(temporal_ps);
        desc . NumRenderTargets = 2U;
        desc . RTVFormats[1]    = DXGI_FORMAT_R32G32B32A32_UINT;
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&temporal_pipeline_)), "Create temporal resolve pipeline");
        desc . NumRenderTargets      = 1U;
        desc . RTVFormats[1]         = DXGI_FORMAT_UNKNOWN;
        desc . VS                    = bytecode(outline_vs);
        desc . PS                    = bytecode(outline_ps);
        desc . RTVFormats[0]         = Device::color_format;
        desc . PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&outline_pipeline_)), "Create selection outline pipeline");
        desc . VS                         = bytecode(overlay_vs);
        desc . PS                         = bytecode(overlay_ps);
        desc . PrimitiveTopologyType      = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc . RasterizerState . CullMode = D3D12_CULL_MODE_NONE;
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&overlay_pipeline_)), "Create viewport overlay pipeline");
        }
    } // namespace tajs::renderer
