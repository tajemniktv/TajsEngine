#include "engine/renderer/frame/frame_pipelines.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/scene.h"
#include "engine/renderer/materials/material_textures.h"

#include <stdexcept>
#include <string>

namespace tajs::renderer
    {
    namespace
        {
        using namespace DirectX;
        using namespace frame_layout;
        using graphics::check;
        using graphics::Device;
        using graphics::load_shader;
        using Microsoft::WRL::ComPtr;

        constexpr auto                     per_vertex      = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        constexpr auto                     per_instance    = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
        constexpr auto                     float2_format   = DXGI_FORMAT_R32G32_FLOAT;
        constexpr auto                     float3_format   = DXGI_FORMAT_R32G32B32_FLOAT;
        constexpr auto                     float4_format   = DXGI_FORMAT_R32G32B32A32_FLOAT;
        constexpr D3D12_INPUT_ELEMENT_DESC vertex_layout[] = {
                {"POSITION", 0, float3_format, 0, offsetof(Vertex, position), per_vertex, 0},
                {"NORMAL", 0, float3_format, 0, offsetof(Vertex, normal), per_vertex, 0},
                {"TEXCOORD", 0, float2_format, 0, offsetof(Vertex, uv), per_vertex, 0},
                {"TANGENT", 0, float4_format, 0, offsetof(Vertex, tangent), per_vertex, 0},
                {"TEXCOORD", 1, float2_format, 0, offsetof(Vertex, uv1), per_vertex, 0},
                {"TRANSFORM", 0, float3_format, 1, offsetof(InstanceData, axes), per_instance, 1},
                {"TRANSFORM", 1, float3_format, 1, offsetof(InstanceData, axes) + sizeof(XMFLOAT3), per_instance, 1},
                {"TRANSFORM", 2, float3_format, 1, offsetof(InstanceData, axes) + 2 * sizeof(XMFLOAT3), per_instance, 1},
                {"NORMAL", 1, float3_format, 1, offsetof(InstanceData, normal_axes), per_instance, 1},
                {"NORMAL", 2, float3_format, 1, offsetof(InstanceData, normal_axes) + sizeof(XMFLOAT3), per_instance, 1},
                {"NORMAL", 3, float3_format, 1, offsetof(InstanceData, normal_axes) + 2 * sizeof(XMFLOAT3), per_instance, 1},
                {"INSTANCE", 0, float3_format, 1, offsetof(InstanceData, origin), per_instance, 1},
                {"INSTANCE", 1, DXGI_FORMAT_R32_UINT, 1, offsetof(InstanceData, source_row_orientation), per_instance, 1},
                {"COLOR", 0, float4_format, 1, offsetof(InstanceData, color_opacity), per_instance, 1},
                {"MATERIAL", 0, float4_format, 1, offsetof(InstanceData, material_factors), per_instance, 1},
                {"MATERIAL", 1, float4_format, 1, offsetof(InstanceData, emission_cutoff), per_instance, 1},
                {"MATERIAL", 2, DXGI_FORMAT_R32G32B32A32_UINT, 1, offsetof(InstanceData, textures), per_instance, 1},
                {
                "MATERIAL",
                3,
                DXGI_FORMAT_R32G32_UINT,
                1,
                offsetof(InstanceData, textures) + 4 * sizeof(std::uint32_t),
                per_instance,
                1
                },
                {
                "MATERIAL",
                4,
                float4_format,
                1,
                offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, dielectric),
                per_instance,
                1
                },
                {"MATERIAL", 5, float4_format, 1, offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, coat), per_instance, 1},
                {"MATERIAL", 6, float4_format, 1, offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, sheen), per_instance, 1},
                {
                "MATERIAL",
                7,
                float4_format,
                1,
                offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, transmission),
                per_instance,
                1
                },
                {
                "MATERIAL",
                8,
                float4_format,
                1,
                offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, attenuation),
                per_instance,
                1
                },
                {
                "MATERIAL",
                9,
                float4_format,
                1,
                offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, diffuse_transmission),
                per_instance,
                1
                },
                {
                "MATERIAL",
                10,
                DXGI_FORMAT_R32G32B32A32_UINT,
                1,
                offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, maps),
                per_instance,
                1
                },
                {
                "MATERIAL",
                11,
                DXGI_FORMAT_R32G32B32A32_UINT,
                1,
                offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, maps) + 16,
                per_instance,
                1
                },
                {
                "MATERIAL",
                12,
                DXGI_FORMAT_R32G32B32A32_UINT,
                1,
                offsetof(InstanceData, layers) + offsetof(GpuMaterialLayers, maps) + 32,
                per_instance,
                1
                },
                };

        D3D12_SHADER_BYTECODE bytecode(const std::vector <std::byte> & shader)
            {
            return {shader . data(), shader . size()};
            }
        } // namespace

    FramePipelines::FramePipelines(
            graphics::Device &               graphics,
            const std::filesystem::path &    assets,
            unsigned                         material_capacity,
            const graphics::DescriptorHeap & material_samplers
            )
        {
        auto &                 device = graphics . native();
        D3D12_DESCRIPTOR_RANGE texture_ranges[4]{};
        D3D12_ROOT_PARAMETER   parameters[surface_instances_root + 1]{};
        parameters[0] . ParameterType           = D3D12_ROOT_PARAMETER_TYPE_CBV;
        parameters[0] . Descriptor              = {0, 0};
        parameters[2] . ParameterType           = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[2] . Constants               = {1, 0, pass_constant_count};
        constexpr unsigned texture_parameters[] = {1, 3, 4, 5};
        for (unsigned index = 0; index < std::size(texture_ranges); ++index)
            {
            texture_ranges[index]      = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, index, 0, 0};
            auto & texture             = parameters[texture_parameters[index]];
            texture . ParameterType    = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            texture . DescriptorTable  = {1, &texture_ranges[index]};
            texture . ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            }
        const bool                   extended = material_capacity > MaterialTextures::tier1_capacity;
        const D3D12_DESCRIPTOR_RANGE materials{
                D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                extended ? UINT_MAX : material_capacity,
                0,
                1,
                0
                };
        parameters[6] . ParameterType    = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[6] . DescriptorTable  = {1, &materials};
        parameters[6] . ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        const D3D12_DESCRIPTOR_RANGE scene_views{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, scene_table_size, 116, 0, 0};
        parameters[8] . ParameterType                         = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[8] . DescriptorTable                       = {1, &scene_views};
        parameters[8] . ShaderVisibility                      = D3D12_SHADER_VISIBILITY_PIXEL;
        parameters[surface_instances_root] . ParameterType    = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[surface_instances_root] . Descriptor       = {0, 2};
        parameters[surface_instances_root] . ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
        const D3D12_STATIC_SAMPLER_DESC sampler{
                .Filter           = D3D12_FILTER_MIN_MAG_MIP_POINT,
                .AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                .AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                .AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                .MipLODBias        = 0,
                .MaxAnisotropy    = 1,
                .ComparisonFunc   = D3D12_COMPARISON_FUNC_ALWAYS,
                .BorderColor      = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK,
                .MinLOD           = 0,
                .MaxLOD           = D3D12_FLOAT32_MAX,
                .ShaderRegister   = 0,
                .RegisterSpace    = 0,
                .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL
                };
        const D3D12_TEXTURE_ADDRESS_MODE address_modes[] = {
                D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                D3D12_TEXTURE_ADDRESS_MODE_MIRROR
                };
        for (unsigned index = 0; index < material_sampler_count; ++index)
            {
            const D3D12_SAMPLER_DESC material{
                    .Filter         = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
                    .AddressU       = address_modes[index / 3],
                    .AddressV       = address_modes[index % 3],
                    .AddressW       = D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                    .MipLODBias     = 0,
                    .MaxAnisotropy  = 1,
                    .ComparisonFunc = D3D12_COMPARISON_FUNC_NONE,
                    .BorderColor    = {},
                    .MinLOD         = 0,
                    .MaxLOD         = D3D12_FLOAT32_MAX
                    };
            device . CreateSampler(&material, material_samplers . cpu(index));
            }
        const D3D12_DESCRIPTOR_RANGE material_sampler_range{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, material_sampler_count, 1, 0, 0};
        parameters[7] . ParameterType                     = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[7] . DescriptorTable                   = {1, &material_sampler_range};
        parameters[7] . ShaderVisibility                  = D3D12_SHADER_VISIBILITY_PIXEL;
        auto environment_sampler                          = sampler;
        environment_sampler . Filter                      = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        environment_sampler . AddressU                    = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        environment_sampler . ShaderRegister              = 10;
        const D3D12_STATIC_SAMPLER_DESC static_samplers[] = {sampler, environment_sampler};
        const D3D12_ROOT_SIGNATURE_DESC signature{
                static_cast <UINT>(std::size(parameters)),
                parameters,
                static_cast <UINT>(std::size(static_samplers)),
                static_samplers,
                D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
                };
        ComPtr <ID3DBlob> serialized, errors;
        const HRESULT     signature_result = D3D12SerializeRootSignature(
                                                                         &signature,
                                                                         D3D_ROOT_SIGNATURE_VERSION_1,
                                                                         &serialized,
                                                                         &errors
                                                                        );
        if (FAILED(signature_result) && errors)
            {
            throw std::runtime_error(
                                     std::string(static_cast <const char *>(errors -> GetBufferPointer()), errors -> GetBufferSize())
                                    );
            }
        check(signature_result, "Serialize frame root signature");
        check(
              device . CreateRootSignature(
                                           0,
                                           serialized -> GetBufferPointer(),
                                           serialized -> GetBufferSize(),
                                           IID_PPV_ARGS(&root_)
                                          ),
              "Create frame root signature"
             );

        const auto load_material_shader = [&](std::filesystem::path file)
            {
            if (extended)
                {
                file . replace_filename(file . stem() . wstring() + L"-extended.dxil");
                }
            return load_shader(assets / file);
            };
        const auto shadow_vs             = load_shader(assets / "ShadowVertex.dxil");
        const auto shadow_ps             = load_material_shader("ShadowCoverage.dxil");
        const auto local_shadow_vs       = load_shader(assets / "LocalShadowVertex.dxil");
        const auto view_vs               = load_shader(assets / "ViewVertex.dxil");
        const auto lighting_ps           = load_material_shader("Shade.dxil");
        const auto preview_vs            = load_shader(assets / "PreviewVertex.dxil");
        const auto preview_ps            = load_shader(assets / "PreviewPixel.dxil");
        const auto outline_vs            = load_shader(assets / "OutlineVertex.dxil");
        const auto outline_ps            = load_shader(assets / "OutlinePixel.dxil");
        const auto overlay_vs            = load_shader(assets / "OverlayVertex.dxil");
        const auto overlay_ps            = load_shader(assets / "OverlayPixel.dxil");
        const auto occlusion_ps          = load_shader(assets / "AmbientOcclusion.dxil");
        const auto ray_ao_ps             = load_material_shader("RayAmbientOcclusion.dxil");
        const auto surface_vs            = load_shader(assets / "SurfaceVertex.dxil");
        const auto surface_ps            = load_material_shader("SurfaceProducts.dxil");
        const auto reflections_ps        = load_shader(assets / "ScreenReflections.dxil");
        const auto hybrid_reflections_ps = load_material_shader("HybridReflections.dxil");
        const auto temporal_ps           = load_shader(assets / "TemporalResolve.dxil");
        const auto probes_ps             = load_material_shader("UpdateDiffuseProbes.dxil");
        const auto material_ps           = load_material_shader("MaterialPreview.dxil");
        const auto sky_ps                = load_shader(assets / "SkyPreview.dxil");
        const auto path_ps               = load_material_shader("TraceReference.dxil");

        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc . pRootSignature                     = root_ . Get();
        desc . SampleMask                         = UINT_MAX;
        desc . RasterizerState . FillMode         = D3D12_FILL_MODE_SOLID;
        desc . RasterizerState . CullMode         = D3D12_CULL_MODE_NONE;
        desc . RasterizerState . DepthClipEnable  = TRUE;
        auto & blend                              = desc . BlendState . RenderTarget[0];
        blend . SrcBlend                          = blend . SrcBlendAlpha  = D3D12_BLEND_ONE;
        blend . DestBlend                         = blend . DestBlendAlpha = D3D12_BLEND_ZERO;
        blend . BlendOp                           = blend . BlendOpAlpha   = D3D12_BLEND_OP_ADD;
        blend . LogicOp                           = D3D12_LOGIC_OP_NOOP;
        blend . RenderTargetWriteMask             = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc . DepthStencilState . DepthEnable    = TRUE;
        desc . DepthStencilState . DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        desc . DepthStencilState . DepthFunc      = D3D12_COMPARISON_FUNC_LESS;
        desc . PrimitiveTopologyType              = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc . InputLayout                        = {vertex_layout, static_cast <UINT>(std::size(vertex_layout))};
        desc . DSVFormat                          = depth_format;
        desc . SampleDesc                         = {1, 0};

        desc . VS = bytecode(shadow_vs);
        desc . PS = bytecode(shadow_ps);
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&shadow_pipeline_)), "Create shadow depth pipeline");
        desc . VS = bytecode(local_shadow_vs);
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&local_shadow_pipeline_)), "Create local shadow depth pipeline");

        desc . VS               = bytecode(surface_vs);
        desc . NumRenderTargets = 4;
        desc . PS               = bytecode(surface_ps);
        desc . RTVFormats[0]    = scene_color_format;
        desc . RTVFormats[1]    = scene_color_format;
        desc . RTVFormats[2]    = motion_format;
        desc . RTVFormats[3]    = surface_id_format;
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&surface_pipeline_)), "Create camera surface pipeline");

        desc . VS                                 = bytecode(view_vs);
        desc . NumRenderTargets                   = 1;
        desc . RTVFormats[1]                      = DXGI_FORMAT_UNKNOWN;
        desc . RTVFormats[2]                      = DXGI_FORMAT_UNKNOWN;
        desc . RTVFormats[3]                      = DXGI_FORMAT_UNKNOWN;
        desc . DepthStencilState . DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        desc . DepthStencilState . DepthFunc      = D3D12_COMPARISON_FUNC_EQUAL;
        desc . RTVFormats[0]                      = visibility_format;
        for (unsigned index = 0; index < techniques . size(); ++index)
            {
            const auto shader          = load_material_shader(techniques[index] . shader_file);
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
        desc . NumRenderTargets = 2;
        desc . RTVFormats[1]    = DXGI_FORMAT_R32G32B32A32_UINT;
        check(device . CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&temporal_pipeline_)), "Create temporal resolve pipeline");
        desc . NumRenderTargets      = 1;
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
