#include "engine/renderer/frame/renderer.h"

#include "engine/graphics/shaders/bytecode.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/geometry/indexed_mesh.h"
#include "engine/renderer/transport/ray_acceleration.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using Microsoft::WRL::ComPtr;
using graphics::check;
using graphics::create_texture_2d;
using graphics::load_shader;
using graphics::Device;
using scene::Bounds;
using scene::Camera;

bool same_mesh(const SceneInstance &left, const SceneInstance &right) {
    return left.shape == right.shape && left.mesh == right.mesh;
}

bool same_geometry(const SceneInstance &left, const SceneInstance &right) {
    return same_mesh(left, right) && std::memcmp(&left.transform, &right.transform, sizeof(left.transform)) == 0;
}

bool same_shadow_caster(const SceneInstance &left, const SceneInstance &right) {
    const auto &a = left.material;
    const auto &b = right.material;
    return same_geometry(left, right) && a.double_sided == b.double_sided && a.alpha_cutoff == b.alpha_cutoff &&
           (a.alpha_cutoff == 0 || (a.opacity == b.opacity && a.base_color_texture == b.base_color_texture));
}

bool same_instance_data(const InstanceData &left, const InstanceData &right) {
    static_assert(sizeof(InstanceData) == 160); // All fields have 4-byte alignment and leave no padding.
    return std::memcmp(&left, &right, sizeof(InstanceData)) == 0;
}

InstanceData gpu_instance(const SceneInstance &instance, const MaterialTextures::Publication &textures) {
    using graphics::TextureColorSpace;
    InstanceData data{};
    const auto transform = XMLoadFloat4x4(&instance.transform);
    const auto determinant = XMVectorGetX(XMMatrixDeterminant(transform));
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-20f) {
        throw std::invalid_argument("A mesh instance has a singular transform.");
    }
    const auto inverse_transpose = XMMatrixTranspose(XMMatrixInverse(nullptr, transform));
    for (unsigned i = 0; i < 3; ++i) {
        XMStoreFloat3(&data.axes[i], transform.r[i]);
        XMStoreFloat3(&data.normal_axes[i], inverse_transpose.r[i]);
    }
    const auto &m = instance.material;
    data.origin_orientation = {instance.transform._41, instance.transform._42, instance.transform._43,
                               determinant < 0 ? -1.0f : 1.0f};
    data.color_opacity = {m.base_color.x, m.base_color.y, m.base_color.z, m.opacity};
    data.material_factors = {m.roughness, m.metallic, m.normal_scale, m.occlusion_strength};
    data.emission_cutoff = {m.emission.x, m.emission.y, m.emission.z, m.alpha_cutoff};
    data.textures = {textures.binding(m.base_color_texture, TextureColorSpace::Srgb),
                     textures.binding(m.metallic_roughness_texture, TextureColorSpace::Linear),
                     textures.binding(m.normal_texture, TextureColorSpace::Linear),
                     textures.binding(m.occlusion_texture, TextureColorSpace::Linear),
                     textures.binding(m.emissive_texture, TextureColorSpace::Srgb)};
    data.double_sided = instance.mesh ? static_cast<std::uint32_t>(m.double_sided) : 2;
    return data;
}

constexpr unsigned shadow_size = 2048;
constexpr DXGI_FORMAT depth_format = DXGI_FORMAT_D32_FLOAT;
constexpr DXGI_FORMAT visibility_format = DXGI_FORMAT_R8_UNORM;
constexpr DXGI_FORMAT scene_color_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT lighting_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
constexpr DXGI_FORMAT reference_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
constexpr unsigned path_target_rtv = 8;
constexpr unsigned temporal_target_rtv = path_target_rtv + 2;
constexpr unsigned probe_rtv = temporal_target_rtv + 4;
constexpr unsigned temporal_phases = 8;
constexpr unsigned ray_nodes_srv = static_cast<unsigned>(outputs.size());
constexpr unsigned ray_triangles_srv = ray_nodes_srv + 1;
constexpr unsigned material_sampler_count = 9;
constexpr unsigned material_texture_srv = ray_triangles_srv + 1;
constexpr unsigned lights_srv = material_texture_srv + MaterialTextures::capacity;
constexpr unsigned ray_blas_srv = lights_srv + 1;
constexpr unsigned ray_instances_srv = lights_srv + 2;
constexpr unsigned ray_materials_srv = lights_srv + 3;
constexpr unsigned environment_srv = lights_srv + 4;
constexpr unsigned local_depth_srv = lights_srv + 5;
constexpr unsigned local_matrices_srv = lights_srv + 6;
constexpr unsigned geometric_normal_srv = lights_srv + 7;
constexpr unsigned reflection_source_srv = lights_srv + 9; // t125 in the material and scene descriptor table
constexpr unsigned probe_atlas_srv = reflection_source_srv + 1; // t126
constexpr unsigned material_table_size = probe_atlas_srv + 1 - material_texture_srv;
constexpr unsigned path_previous_srv = probe_atlas_srv + 1;
constexpr unsigned temporal_hdr_srv = probe_atlas_srv + 2;
constexpr unsigned temporal_depth_srv = probe_atlas_srv + 3;
constexpr unsigned temporal_result_srv = probe_atlas_srv + 4;
constexpr unsigned pass_constant_count = 16;
constexpr auto sampled_depth = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

constexpr float light_background[] = {0.13f, 0.26f, 0.47f, 1};
constexpr float visibility_background[] = {0.12f, 0, 0, 1};
constexpr float occlusion_background[] = {1, 0, 0, 1};
constexpr float preview_background[] = {0.06f, 0.07f, 0.08f, 1};
constexpr float empty_background[] = {0, 0, 0, 0};

struct FrameConstants {
    XMFLOAT4X4 view_projection;
    XMFLOAT4X4 light_view_projection;
    XMFLOAT4 direction_to_light;
    XMFLOAT4 camera_position;
    float reflection_distance;
    std::array<float, 3> padding{};
    XMFLOAT4 environment_controls;
    std::array<std::uint32_t, 4> path_options{};
    XMFLOAT4 ambient_controls;
    XMFLOAT4X4 previous_view_projection;
    XMFLOAT4 temporal_controls;
    XMFLOAT4 probe_origin_spacing;
    std::array<std::uint32_t, 4> probe_dimensions{};
    XMFLOAT4 probe_controls;
    XMFLOAT4 camera_clip_distances;
};

static_assert(offsetof(FrameConstants, environment_controls) == 176);
static_assert(offsetof(FrameConstants, path_options) == 192);
static_assert(offsetof(FrameConstants, ambient_controls) == 208);
static_assert(offsetof(FrameConstants, previous_view_projection) == 224);
static_assert(offsetof(FrameConstants, temporal_controls) == 288);
static_assert(offsetof(FrameConstants, probe_origin_spacing) == 304);
static_assert(offsetof(FrameConstants, probe_dimensions) == 320);
static_assert(offsetof(FrameConstants, probe_controls) == 336);
static_assert(offsetof(FrameConstants, camera_clip_distances) == 352);
constexpr unsigned frame_buffer_bytes = (sizeof(FrameConstants) + D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT - 1) &
                                       ~(D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT - 1);

float radical_inverse(unsigned value, unsigned base) {
    const auto inverse = 1.0f / static_cast<float>(base);
    float position = inverse;
    float result = 0;
    while (value != 0) {
        result += static_cast<float>(value % base) * position;
        value /= base;
        position *= inverse;
    }
    return result;
}

bool same_temporal_inputs(const FrameOptions &a, const FrameOptions &b) {
    return a.technique == b.technique && a.shadow_filter_scale == b.shadow_filter_scale &&
           a.ambient_occlusion == b.ambient_occlusion && a.ray_ambient_occlusion == b.ray_ambient_occlusion &&
           a.ao_radius == b.ao_radius && a.ao_intensity == b.ao_intensity &&
           a.diffuse_probes == b.diffuse_probes && a.probe_spacing == b.probe_spacing &&
           a.probe_radius == b.probe_radius && a.probe_strength == b.probe_strength;
}

struct PreviewConstants {
    std::uint32_t mode;
    float exposure_ev;
    std::uint32_t reflections;
    float camera_near;
    float camera_far;
    float reflection_strength;
    std::array<std::uint32_t, 10> padding{};
};
static_assert(sizeof(PreviewConstants) == pass_constant_count * sizeof(std::uint32_t));

constexpr auto per_vertex = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
constexpr auto per_instance = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
constexpr auto float2_format = DXGI_FORMAT_R32G32_FLOAT;
constexpr auto float3_format = DXGI_FORMAT_R32G32B32_FLOAT;
constexpr auto float4_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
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
    {"INSTANCE", 0, float4_format, 1, offsetof(InstanceData, origin_orientation), per_instance, 1},
    {"COLOR", 0, float4_format, 1, offsetof(InstanceData, color_opacity), per_instance, 1},
    {"MATERIAL", 0, float4_format, 1, offsetof(InstanceData, material_factors), per_instance, 1},
    {"MATERIAL", 1, float4_format, 1, offsetof(InstanceData, emission_cutoff), per_instance, 1},
    {"MATERIAL", 2, DXGI_FORMAT_R32G32B32A32_UINT, 1, offsetof(InstanceData, textures), per_instance, 1},
    {"MATERIAL", 3, DXGI_FORMAT_R32G32_UINT, 1, offsetof(InstanceData, textures) + 4 * sizeof(std::uint32_t),
     per_instance, 1}
};

D3D12_SHADER_BYTECODE bytecode(const std::vector<std::byte> &shader) {
    return {shader.data(), shader.size()};
}

D3D12_CLEAR_VALUE color_clear(DXGI_FORMAT format, const float (&color)[4]) {
    D3D12_CLEAR_VALUE clear{.Format = format};
    std::ranges::copy(color, clear.Color);
    return clear;
}

void shader_view(ID3D12Device &device, ID3D12Resource &resource, DXGI_FORMAT format,
                 D3D12_CPU_DESCRIPTOR_HANDLE handle) {
    D3D12_SHADER_RESOURCE_VIEW_DESC view{
        .Format = format,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING
    };
    view.Texture2D.MipLevels = 1;
    device.CreateShaderResourceView(&resource, &view, handle);
}

void structured_view(ID3D12Device &device, ID3D12Resource *resource, unsigned count, unsigned stride,
                     D3D12_CPU_DESCRIPTOR_HANDLE handle) {
    D3D12_SHADER_RESOURCE_VIEW_DESC view{
        .Format = DXGI_FORMAT_UNKNOWN,
        .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING
    };
    view.Buffer.NumElements = count;
    view.Buffer.StructureByteStride = stride;
    device.CreateShaderResourceView(resource, &view, handle);
}

void viewport(ID3D12GraphicsCommandList &list, unsigned width, unsigned height, unsigned left = 0,
              unsigned top = 0) {
    const D3D12_VIEWPORT view{static_cast<float>(left), static_cast<float>(top),
                              static_cast<float>(width), static_cast<float>(height), 0, 1};
    const D3D12_RECT scissor{static_cast<LONG>(left), static_cast<LONG>(top),
                            static_cast<LONG>(left + width), static_cast<LONG>(top + height)};
    list.RSSetViewports(1, &view);
    list.RSSetScissorRects(1, &scissor);
}

} // namespace

Renderer::Renderer(Device &graphics, const std::filesystem::path &assets)
    : graphics_(graphics), timestamps_(graphics, static_cast<unsigned>(timings_.milliseconds.size())),
      rtvs_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, probe_rtv + 1),
      dsvs_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 3),
      srvs_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, temporal_result_srv + 1,
            D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE),
      material_samplers_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, material_sampler_count,
                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE),
      material_textures_(graphics, srvs_, material_texture_srv),
      culling_(graphics, assets, sizeof(InstanceData)), local_shadows_(graphics) {
    auto &device = graphics.native();
    frame_buffer_ = graphics::create_buffer(device, frame_buffer_bytes,
                                            D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, L"Frame constants");
    D3D12_SHADER_RESOURCE_VIEW_DESC null_environment{
        .Format = scene_color_format,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING
    };
    null_environment.Texture2D.MipLevels = 1;
    device.CreateShaderResourceView(nullptr, &null_environment, srvs_.cpu(environment_srv));
    device.CreateShaderResourceView(nullptr, &null_environment, srvs_.cpu(probe_atlas_srv));
    structured_view(device, nullptr, 1, sizeof(AnalyticLight), srvs_.cpu(lights_srv));
    structured_view(device, nullptr, 1, sizeof(RayBvhNode), srvs_.cpu(ray_nodes_srv));
    structured_view(device, nullptr, 1, sizeof(RayGeometryTriangle), srvs_.cpu(ray_triangles_srv));
    structured_view(device, nullptr, 1, sizeof(RayBvhNode), srvs_.cpu(ray_blas_srv));
    structured_view(device, nullptr, 1, sizeof(RayGpuInstance), srvs_.cpu(ray_instances_srv));
    structured_view(device, nullptr, 1, 72, srvs_.cpu(ray_materials_srv));
    structured_view(device, nullptr, 1, sizeof(XMFLOAT4X4), srvs_.cpu(local_matrices_srv));
    local_shadows_.write_srv(srvs_.cpu(local_depth_srv));
    make_shadow_map();
    make_primitive_meshes();
    make_pipelines(assets);
}

void Renderer::make_pipelines(const std::filesystem::path &assets) {
    auto &device = graphics_.native();
    D3D12_DESCRIPTOR_RANGE texture_ranges[5]{};
    D3D12_ROOT_PARAMETER parameters[8]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[0].Descriptor = {0, 0};
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[2].Constants = {1, 0, pass_constant_count};
    constexpr unsigned texture_parameters[] = {1, 3, 4, 5, 6};
    for (unsigned index = 0; index < std::size(texture_ranges); ++index) {
        const unsigned count = index == 4 ? material_table_size : 1;
        texture_ranges[index] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, count, index, 0, 0};
        auto &texture = parameters[texture_parameters[index]];
        texture.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        texture.DescriptorTable = {1, &texture_ranges[index]};
        texture.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    const D3D12_STATIC_SAMPLER_DESC sampler{
        .Filter = D3D12_FILTER_MIN_MAG_MIP_POINT,
        .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        .MaxAnisotropy = 1,
        .ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS,
        .MaxLOD = D3D12_FLOAT32_MAX,
        .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL
    };
    const D3D12_TEXTURE_ADDRESS_MODE address_modes[] = {
        D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_MIRROR
    };
    for (unsigned index = 0; index < material_sampler_count; ++index) {
        const D3D12_SAMPLER_DESC material{
            .Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
            .AddressU = address_modes[index / 3],
            .AddressV = address_modes[index % 3],
            .AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP,
            .MaxAnisotropy = 1,
            .ComparisonFunc = D3D12_COMPARISON_FUNC_NONE,
            .MaxLOD = D3D12_FLOAT32_MAX
        };
        device.CreateSampler(&material, material_samplers_.cpu(index));
    }
    const D3D12_DESCRIPTOR_RANGE material_sampler_range{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, material_sampler_count, 1, 0, 0};
    parameters[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[7].DescriptorTable = {1, &material_sampler_range};
    parameters[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    auto environment_sampler = sampler;
    environment_sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    environment_sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    environment_sampler.ShaderRegister = 10;
    const D3D12_STATIC_SAMPLER_DESC static_samplers[] = {sampler, environment_sampler};
    const D3D12_ROOT_SIGNATURE_DESC signature{static_cast<UINT>(std::size(parameters)), parameters,
                                              static_cast<UINT>(std::size(static_samplers)), static_samplers,
                                              D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    ComPtr<ID3DBlob> serialized, errors;
    const HRESULT signature_result = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1,
                                                                 &serialized, &errors);
    if (FAILED(signature_result) && errors) {
        throw std::runtime_error(static_cast<const char *>(errors->GetBufferPointer()));
    }
    check(signature_result, "Serialize frame root signature");
    check(device.CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                     IID_PPV_ARGS(&root_)), "Create frame root signature");

    const auto shadow_vs = load_shader(assets / "ShadowVertex.dxil");
    const auto shadow_ps = load_shader(assets / "ShadowCoverage.dxil");
    const auto local_shadow_vs = load_shader(assets / "LocalShadowVertex.dxil");
    const auto view_vs = load_shader(assets / "ViewVertex.dxil");
    const auto lighting_ps = load_shader(assets / "Shade.dxil");
    const auto preview_vs = load_shader(assets / "PreviewVertex.dxil");
    const auto preview_ps = load_shader(assets / "PreviewPixel.dxil");
    const auto outline_vs = load_shader(assets / "OutlineVertex.dxil");
    const auto outline_ps = load_shader(assets / "OutlinePixel.dxil");
    const auto occlusion_ps = load_shader(assets / "AmbientOcclusion.dxil");
    const auto ray_ao_ps = load_shader(assets / "RayAmbientOcclusion.dxil");
    const auto surface_ps = load_shader(assets / "SurfaceProducts.dxil");
    const auto reflections_ps = load_shader(assets / "ScreenReflections.dxil");
    const auto hybrid_reflections_ps = load_shader(assets / "HybridReflections.dxil");
    const auto temporal_ps = load_shader(assets / "TemporalResolve.dxil");
    const auto probes_ps = load_shader(assets / "UpdateDiffuseProbes.dxil");
    const auto material_ps = load_shader(assets / "MaterialPreview.dxil");
    const auto sky_ps = load_shader(assets / "SkyPreview.dxil");
    const auto path_ps = load_shader(assets / "TraceReference.dxil");

    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root_.Get();
    desc.SampleMask = UINT_MAX;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    auto &blend = desc.BlendState.RenderTarget[0];
    blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
    blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.DepthStencilState.DepthEnable = TRUE;
    desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.InputLayout = {vertex_layout, static_cast<UINT>(std::size(vertex_layout))};
    desc.DSVFormat = depth_format;
    desc.SampleDesc = {1, 0};

    desc.VS = bytecode(shadow_vs);
    desc.PS = bytecode(shadow_ps);
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&shadow_pipeline_)), "Create shadow depth pipeline");
    desc.VS = bytecode(local_shadow_vs);
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&local_shadow_pipeline_)), "Create local shadow depth pipeline");

    desc.VS = bytecode(view_vs);
    desc.NumRenderTargets = 2;
    desc.PS = bytecode(surface_ps);
    desc.RTVFormats[0] = scene_color_format;
    desc.RTVFormats[1] = scene_color_format;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&surface_pipeline_)), "Create camera surface pipeline");

    desc.NumRenderTargets = 1;
    desc.RTVFormats[1] = DXGI_FORMAT_UNKNOWN;
    desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL;
    desc.RTVFormats[0] = visibility_format;
    for (unsigned index = 0; index < techniques.size(); ++index) {
        const auto shader = load_shader(assets / techniques[index].shader_file);
        auto visibility_desc = desc;
        visibility_desc.PS = bytecode(shader);
        if (static_cast<Technique>(index) == Technique::RayTraced) {
            visibility_desc.InputLayout = {};
            visibility_desc.VS = bytecode(preview_vs);
            visibility_desc.DepthStencilState.DepthEnable = FALSE;
            visibility_desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
        }
        check(device.CreateGraphicsPipelineState(&visibility_desc, IID_PPV_ARGS(&visibility_pipelines_[index])),
              "Create visibility pipeline");
    }

    desc.PS = bytecode(lighting_ps);
    desc.RTVFormats[0] = lighting_format;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&lighting_pipeline_)), "Create lighting pipeline");

    desc.PS = bytecode(material_ps);
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&material_pipeline_)), "Create material preview pipeline");

    desc.VS = bytecode(preview_vs);
    desc.PS = bytecode(preview_ps);
    desc.InputLayout = {};
    desc.DepthStencilState.DepthEnable = FALSE;
    desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
    desc.RTVFormats[0] = Device::color_format;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&preview_pipeline_)), "Create preview pipeline");
    desc.PS = bytecode(occlusion_ps);
    desc.RTVFormats[0] = visibility_format;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&occlusion_pipeline_)), "Create ambient occlusion pipeline");
    desc.PS = bytecode(ray_ao_ps);
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&ray_ao_pipeline_)), "Create ray-traced AO pipeline");
    desc.PS = bytecode(sky_ps);
    desc.RTVFormats[0] = lighting_format;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&sky_pipeline_)), "Create HDR sky pipeline");
    desc.PS = bytecode(path_ps);
    desc.RTVFormats[0] = reference_format;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&path_pipeline_)), "Create software reference pipeline");
    desc.PS = bytecode(probes_ps);
    desc.RTVFormats[0] = lighting_format;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&probe_pipeline_)), "Create diffuse probe pipeline");
    desc.PS = bytecode(reflections_ps);
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&reflections_pipeline_)), "Create screen reflection pipeline");
    desc.PS = bytecode(hybrid_reflections_ps);
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&hybrid_reflections_pipeline_)), "Create hybrid reflection pipeline");
    desc.PS = bytecode(temporal_ps);
    desc.NumRenderTargets = 2;
    desc.RTVFormats[1] = DXGI_FORMAT_R32_FLOAT;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&temporal_pipeline_)), "Create temporal resolve pipeline");
    desc.NumRenderTargets = 1;
    desc.RTVFormats[1] = DXGI_FORMAT_UNKNOWN;
    desc.VS = bytecode(outline_vs);
    desc.PS = bytecode(outline_ps);
    desc.RTVFormats[0] = Device::color_format;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&outline_pipeline_)), "Create selection outline pipeline");
}

void Renderer::make_shadow_map() {
    auto &device = graphics_.native();
    D3D12_CLEAR_VALUE clear{.Format = depth_format};
    clear.DepthStencil = {1, 0};
    shadow_ = create_texture_2d(device, shadow_size, shadow_size, DXGI_FORMAT_R32_TYPELESS,
                                D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                &clear, L"Shadow depth / Shadow map");
    const D3D12_DEPTH_STENCIL_VIEW_DESC view{.Format = depth_format, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D};
    device.CreateDepthStencilView(shadow_.Get(), &view, dsvs_.cpu(0));
    shader_view(device, *shadow_.Get(), DXGI_FORMAT_R32_FLOAT, srvs_.cpu(static_cast<unsigned>(Output::ShadowMap)));
}

FrameOptions frame_options(const scene::RenderSettings &settings) {
    return {.technique = static_cast<Technique>(settings.shadow_technique),
            .ambient_occlusion = settings.ambient_occlusion,
            .ray_ambient_occlusion = settings.ray_ambient_occlusion,
            .screen_reflections = settings.screen_reflections,
            .hybrid_reflections = settings.hybrid_reflections,
            .temporal_antialiasing = settings.temporal_antialiasing,
            .exposure_ev = settings.exposure_ev,
            .ao_radius = settings.ao_radius,
            .ao_intensity = settings.ao_intensity,
            .reflection_range = settings.reflection_range,
            .reflection_strength = settings.reflection_strength,
            .shadow_filter_scale = settings.shadow_filter_scale,
            .gpu_frustum_culling = settings.gpu_frustum_culling,
            .reference_samples = settings.reference_samples,
            .reference_bounces = settings.reference_bounces,
            .diffuse_probes = settings.diffuse_probes,
            .probe_spacing = settings.probe_spacing,
            .probe_radius = settings.probe_radius,
            .probe_strength = settings.probe_strength};
}

Renderer::ResidentMesh Renderer::upload_mesh(std::span<const Vertex> vertices,
                                                std::span<const std::uint32_t> indices) {
    const auto vertex_bytes = std::as_bytes(vertices);
    const auto index_bytes = std::as_bytes(indices);
    if (vertex_bytes.size() > UINT_MAX || index_bytes.size() > UINT_MAX) {
        throw std::length_error("A mesh exceeds the D3D12 vertex or index view limit.");
    }
    const graphics::StaticBufferUpload uploads[] = {
        {vertex_bytes, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, L"Mesh vertices"},
        {index_bytes, D3D12_RESOURCE_STATE_INDEX_BUFFER, L"Mesh indices"}
    };
    auto buffers = graphics::upload_static_buffers(graphics_, uploads);
    ResidentMesh mesh;
    mesh.vertices = std::move(buffers[0]);
    mesh.indices = std::move(buffers[1]);
    mesh.vertex_view = {mesh.vertices->GetGPUVirtualAddress(), static_cast<UINT>(vertex_bytes.size()), sizeof(Vertex)};
    mesh.index_view = {mesh.indices->GetGPUVirtualAddress(), static_cast<UINT>(index_bytes.size()), DXGI_FORMAT_R32_UINT};
    return mesh;
}

void Renderer::make_primitive_meshes() {
    for (const auto shape : {scene::Shape::Box, scene::Shape::Column}) {
        auto corners = primitive_vertices(shape);
        const auto indexed = index_mesh(corners);
        auto mesh = upload_mesh(indexed.vertices, indexed.indices);
        mesh.corners = std::move(corners);
        meshes_[static_cast<unsigned>(shape)] = std::move(mesh);
    }
}

SceneUploadStats Renderer::set_scene(const scene::SceneDocument &document, bool ray_queries) {
    auto scene = build_scene(document);
    auto lights = build_lights(document);
    scene::validate_environment(document.environment);
    auto pending_environment = document.environment;
    const bool environment_changed = environment_ != pending_environment;
    const bool environment_source_changed = environment_.source != document.environment.source;
    graphics::SampledTexture next_environment;
    if (environment_source_changed && !document.environment.source.empty()) {
        const auto image = platform::read_radiance_hdr(document.environment.source);
        next_environment = graphics::upload_hdr_texture(graphics_, image, L"Scene HDR environment");
    }
    auto local_shadow_views = plan_local_shadow_matrices(lights);
    const auto light_bytes = std::as_bytes(std::span(lights));
    const auto current_light_bytes = std::as_bytes(std::span(lights_));
    const bool lights_changed = !std::ranges::equal(light_bytes, current_light_bytes);
    SceneUploadStats stats;
    std::array<bool, 2> primitive_used{};
    decltype(imported_meshes_) new_meshes;
    for (const auto &instance : scene.instances) {
        if (!instance.mesh) {
            primitive_used[static_cast<unsigned>(instance.shape)] = true;
        } else if (!new_meshes.contains(instance.mesh.get())) {
            const auto existing = imported_meshes_.find(instance.mesh.get());
            if (existing != imported_meshes_.end()) {
                new_meshes.emplace(existing->first, existing->second);
                continue;
            }
            const auto &source = *instance.mesh;
            new_meshes.emplace(&source, upload_mesh(source.vertices, source.indices));
            ++stats.mesh_uploads;
        }
    }
    stats.meshes_in_use = static_cast<unsigned>(std::ranges::count(primitive_used, true) + new_meshes.size());
    const bool geometry_changed = !std::ranges::equal(instances_, scene.instances, same_geometry);
    const bool casters_changed = !std::ranges::equal(instances_, scene.instances, same_shadow_caster);
    std::vector<CullingBounds> culling_bounds;
    std::vector<CullingBatch> batches;
    if (geometry_changed) {
        culling_bounds.reserve(scene.instances.size());
        for (const auto &instance : scene.instances) {
            culling_bounds.push_back({instance.bounds.min, instance.bounds.max});
        }
        for (std::size_t first = 0; first < scene.instances.size();) {
            std::size_t end = first + 1;
            const auto &instance = scene.instances[first];
            while (end < scene.instances.size() && same_mesh(instance, scene.instances[end])) {
                ++end;
            }
            const auto &mesh = instance.mesh ? new_meshes.at(instance.mesh.get())
                                             : meshes_[static_cast<unsigned>(instance.shape)];
            const auto index_count = static_cast<UINT>(mesh.index_view.SizeInBytes / sizeof(std::uint32_t));
            batches.push_back({static_cast<unsigned>(first), static_cast<unsigned>(end - first), index_count});
            first = end;
        }
    }
    auto textures = material_textures_.prepare(scene.instances);
    stats.texture_uploads = textures.uploads;
    std::vector<InstanceData> new_data;
    new_data.reserve(scene.instances.size());
    for (const auto &instance : scene.instances) {
        new_data.push_back(gpu_instance(instance, textures));
    }

    const bool instance_count_changed = instances_.size() != scene.instances.size();
    RayAccelerationUpdate acceleration_update;
    const bool restore_ray_buffers = !ray_gpu_current_;
    std::vector<std::byte> new_ray_materials;
    constexpr std::size_t material_offset = offsetof(InstanceData, color_opacity);
    constexpr std::size_t material_stride = sizeof(InstanceData) - material_offset;
    static_assert(material_stride == 72);
    if (ray_queries) {
        std::vector<RayInstanceInput> placements;
        placements.reserve(scene.instances.size());
        new_ray_materials.reserve(new_data.size() * material_stride);
        for (std::size_t i = 0; i < scene.instances.size(); ++i) {
            const auto &instance = scene.instances[i];
            auto &mesh = instance.mesh ? new_meshes.at(instance.mesh.get()) : meshes_[static_cast<unsigned>(instance.shape)];
            if (!mesh.blas) {
                if (instance.mesh) {
                    mesh.blas = build_ray_blas(instance.mesh->vertices, instance.mesh->indices);
                } else {
                    const auto indexed = index_mesh(mesh.corners);
                    mesh.blas = build_ray_blas(indexed.vertices, indexed.indices);
                }
            }
            placements.push_back({mesh.blas, instance.transform, instance.id});
            const auto bytes = std::as_bytes(std::span(&new_data[i], 1)).subspan(material_offset);
            new_ray_materials.insert(new_ray_materials.end(), bytes.begin(), bytes.end());
        }
        acceleration_update = acceleration_.set_instances(placements);
        ray_gpu_current_ = false;
        stats.ray_blas_uploaded = acceleration_update.blas_changed || restore_ray_buffers;
        stats.ray_tlas_rebuilt = acceleration_update.tlas_rebuilt;
        stats.ray_tlas_refitted = acceleration_update.tlas_refitted;
    }

    struct InstanceUpdate {
        std::size_t first;
        std::size_t count;
    };
    std::vector<InstanceUpdate> updates;
    std::vector<InstanceData> dirty_data;
    if (!instance_count_changed) {
        for (std::size_t first = 0; first < instance_data_.size();) {
            if (same_instance_data(instance_data_[first], new_data[first])) {
                ++first;
                continue;
            }
            std::size_t end = first;
            do {
                dirty_data.push_back(new_data[end++]);
            } while (end < instance_data_.size() && !same_instance_data(instance_data_[end], new_data[end]));
            updates.push_back({first, end - first});
            first = end;
        }
    }
    const auto instance_bytes = instance_count_changed ? std::as_bytes(std::span(new_data))
                                                       : std::as_bytes(std::span(dirty_data));
    if (new_data.size() > UINT_MAX / sizeof(InstanceData)) {
        throw std::length_error("The scene exceeds the D3D12 instance view limit.");
    }
    std::vector<graphics::StaticBufferUpload> uploads;
    if (instance_count_changed && !instance_bytes.empty()) {
        uploads.push_back({instance_bytes, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, L"Scene instances"});
    }
    const auto light_buffer_index = uploads.size();
    const auto local_shadow_bytes = std::as_bytes(std::span(local_shadow_views));
    const bool local_views_changed = !std::ranges::equal(local_shadow_bytes, std::as_bytes(local_shadows_.matrices()));
    if (lights_changed) {
        uploads.push_back({light_bytes, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, L"Scene lights"});
        if (!local_shadow_bytes.empty()) {
            uploads.push_back({local_shadow_bytes, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, L"Local shadow matrices"});
        }
    }
    struct RayUpload {
        Microsoft::WRL::ComPtr<ID3D12Resource> &resource;
        unsigned srv;
        std::span<const std::byte> bytes;
        unsigned stride;
        const wchar_t *name;
        bool changed;
    };
    const RayUpload ray_uploads[] = {
        {ray_nodes_, ray_nodes_srv, std::as_bytes(acceleration_.tlas_nodes()), sizeof(RayBvhNode), L"Ray TLAS",
         acceleration_update.tlas_rebuilt || acceleration_update.tlas_refitted || restore_ray_buffers},
        {ray_triangles_, ray_triangles_srv, std::as_bytes(acceleration_.triangles()), sizeof(RayGeometryTriangle),
         L"Ray geometry", stats.ray_blas_uploaded},
        {ray_blas_nodes_, ray_blas_srv, std::as_bytes(acceleration_.blas_nodes()), sizeof(RayBvhNode),
         L"Ray mesh BLAS nodes", stats.ray_blas_uploaded},
        {ray_instances_, ray_instances_srv, std::as_bytes(acceleration_.instances()), sizeof(RayGpuInstance),
         L"Ray mesh instances", acceleration_update.instances_changed || restore_ray_buffers},
        {ray_materials_, ray_materials_srv, new_ray_materials, static_cast<unsigned>(material_stride),
         L"Ray instance materials", new_ray_materials != ray_material_bytes_ || restore_ray_buffers}
    };
    const auto ray_buffer_start = uploads.size();
    if (ray_queries) {
        for (const auto &upload : ray_uploads) {
            if (upload.changed && !upload.bytes.empty()) {
                uploads.push_back({upload.bytes, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, upload.name});
            }
        }
    }
    auto buffers = graphics::upload_static_buffers(graphics_, uploads);
    std::optional<LocalShadowMaps> pending_atlas;
    if (std::max(1U, static_cast<unsigned>(local_shadow_views.size())) != local_shadows_.layers()) {
        pending_atlas.emplace(graphics_, std::move(local_shadow_views));
    }
    ComPtr<ID3D12Resource> dirty_upload;
    if (!updates.empty()) {
        dirty_upload = graphics_.upload(instance_bytes);
    }
    if (geometry_changed) {
        culling_.publish(culling_bounds, batches);
    }
    if (instance_count_changed) {
        instance_buffer_ = instance_bytes.empty() ? ComPtr<ID3D12Resource>{} : std::move(buffers.front());
    } else if (dirty_upload) {
        auto &list = graphics_.begin();
        constexpr auto vertex_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
        constexpr auto copy_state = D3D12_RESOURCE_STATE_COPY_DEST;
        Device::transition(list, *instance_buffer_.Get(), vertex_state, copy_state);
        std::size_t source_offset = 0;
        for (const auto [first, count] : updates) {
            const auto length = count * sizeof(InstanceData);
            list.CopyBufferRegion(instance_buffer_.Get(), first * sizeof(InstanceData), dirty_upload.Get(), source_offset, length);
            source_offset += length;
        }
        Device::transition(list, *instance_buffer_.Get(), copy_state, vertex_state);
        graphics_.submit();
    }
    stats.instance_bytes = instance_bytes.size();
    if (environment_source_changed) {
        environment_texture_ = std::move(next_environment);
        if (environment_texture_.resource) {
            environment_texture_.write_srv(graphics_.native(), srvs_.cpu(environment_srv));
        } else {
            D3D12_SHADER_RESOURCE_VIEW_DESC view{
                .Format = scene_color_format,
                .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING
            };
            view.Texture2D.MipLevels = 1;
            graphics_.native().CreateShaderResourceView(nullptr, &view, srvs_.cpu(environment_srv));
        }
    }
    environment_ = std::move(pending_environment);
    if (geometry_changed || stats.instance_bytes != 0 || lights_changed || environment_changed) {
        path_samples_ = 0;
    }

    if (geometry_changed) {
        batches_ = std::move(batches);
    }
    material_textures_.publish(std::move(textures));
    imported_meshes_ = std::move(new_meshes);
    if (lights_changed) {
        if (pending_atlas) {
            local_shadows_.swap_storage(*pending_atlas);
        } else {
            local_shadows_.publish(std::move(local_shadow_views));
        }
        light_buffer_ = std::move(buffers[light_buffer_index]);
        structured_view(graphics_.native(), light_buffer_.Get(), static_cast<unsigned>(lights.size()),
                        sizeof(AnalyticLight), srvs_.cpu(lights_srv));
        local_shadow_matrices_ = local_shadow_bytes.empty() ? ComPtr<ID3D12Resource>{}
                                                            : std::move(buffers[light_buffer_index + 1]);
        structured_view(graphics_.native(), local_shadow_matrices_.Get(),
                        std::max(1U, static_cast<unsigned>(local_shadows_.matrices().size())),
                        sizeof(XMFLOAT4X4), srvs_.cpu(local_matrices_srv));
        local_shadows_.write_srv(srvs_.cpu(local_depth_srv));
        lights_ = std::move(lights);
    }
    instances_ = std::move(scene.instances);
    instance_data_ = std::move(new_data);
    if (ray_queries) {
        auto &device = graphics_.native();
        auto index = ray_buffer_start;
        for (const auto &upload : ray_uploads) {
            if (!upload.changed) {
                continue;
            }
            upload.resource = upload.bytes.empty() ? ComPtr<ID3D12Resource>{} : std::move(buffers[index++]);
            const auto count = static_cast<unsigned>(upload.bytes.size() / upload.stride);
            structured_view(device, upload.resource.Get(), std::max(count, 1U), upload.stride, srvs_.cpu(upload.srv));
        }
        ray_material_bytes_ = std::move(new_ray_materials);
        ray_gpu_current_ = true;
    }

    const auto minimum = XMLoadFloat3(&scene.min);
    const auto maximum = XMLoadFloat3(&scene.max);
    const auto center = (minimum + maximum) * 0.5f;
    const auto light = XMLoadFloat3(&scene.direction_to_light);
    const float radius = XMVectorGetX(XMVector3Length(maximum - minimum)) * 0.5f + 6.0f * document.camera.near_distance_m;
    const auto up = std::abs(scene.direction_to_light.y) > 0.98f ? XMVectorSet(0, 0, 1, 0)
                                                               : XMVectorSet(0, 1, 0, 0);
    const auto view = XMMatrixLookAtLH(center + light * (2 * radius), center, up);
    const auto projection = XMMatrixOrthographicLH(2 * radius, 2 * radius, radius * 0.9f, radius * 3.1f);
    XMFLOAT4X4 light_view_projection;
    XMStoreFloat4x4(&light_view_projection, view * projection);
    if (casters_changed || std::memcmp(&light_view_projection_, &light_view_projection, sizeof(light_view_projection)) != 0) {
        directional_shadow_ready_ = false;
    }
    if (casters_changed || local_views_changed) {
        local_shadows_ready_ = false;
    }
    light_view_projection_ = light_view_projection;
    XMStoreFloat4(&direction_to_light_, light);
    return stats;
}

void Renderer::draw_geometry(ID3D12GraphicsCommandList &list, bool camera_pass) const {
    if (batches_.empty()) {
        return;
    }
    const bool use_culling = camera_pass && camera_culling_;
    const D3D12_VERTEX_BUFFER_VIEW instance_view = use_culling ? culling_.vertex_view() : D3D12_VERTEX_BUFFER_VIEW{
        instance_buffer_->GetGPUVirtualAddress(), static_cast<UINT>(instances_.size() * sizeof(InstanceData)), sizeof(InstanceData)
    };
    list.IASetVertexBuffers(1, 1, &instance_view);
    for (unsigned index = 0; index < batches_.size(); ++index) {
        const auto &batch = batches_[index];
        const auto &instance = instances_[batch.first];
        const auto &mesh = instance.mesh ? imported_meshes_.at(instance.mesh.get())
                                         : meshes_[static_cast<unsigned>(instance.shape)];
        list.IASetVertexBuffers(0, 1, &mesh.vertex_view);
        list.IASetIndexBuffer(&mesh.index_view);
        if (use_culling) {
            culling_.draw(list, index);
        } else {
            list.DrawIndexedInstanced(batch.index_count, batch.count, 0, 0, batch.first);
        }
    }
}

void Renderer::resize(unsigned width, unsigned height) {
    if (width == 0 || height == 0 || (width == width_ && height == height_)) {
        return;
    }
    auto &device = graphics_.native();
    D3D12_CLEAR_VALUE depth_clear{.Format = depth_format};
    depth_clear.DepthStencil = {1, 0};
    const auto visibility_clear = color_clear(visibility_format, visibility_background);
    const auto lighting_clear = color_clear(lighting_format, light_background);
    const auto radiance_clear = color_clear(lighting_format, empty_background);
    const auto preview_clear = color_clear(Device::color_format, preview_background);
    const auto occlusion_clear = color_clear(visibility_format, occlusion_background);
    const auto surface_clear = color_clear(scene_color_format, empty_background);
    auto view_depth = create_texture_2d(device, width, height, DXGI_FORMAT_R32_TYPELESS,
                                        D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                        &depth_clear, L"Camera depth");
    auto visibility = create_texture_2d(device, width, height, visibility_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &visibility_clear, L"Light visibility");
    auto lighting = create_texture_2d(device, width, height, lighting_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &lighting_clear, L"Scene-linear lighting");
    auto preview = create_texture_2d(device, width, height, Device::color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                     D3D12_RESOURCE_STATE_COPY_SOURCE, &preview_clear, L"Display preview");
    auto occlusion = create_texture_2d(device, width, height, visibility_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &occlusion_clear, L"Ambient occlusion");
    auto normals = create_texture_2d(device, width, height, scene_color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &surface_clear, L"World normals and roughness");
    auto geometric_normals = create_texture_2d(device, width, height, scene_color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &surface_clear, L"Geometric normals");
    auto reflections = create_texture_2d(device, width, height, lighting_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &radiance_clear, L"Screen reflection hits");
    auto material_preview = create_texture_2d(device, width, height, lighting_format,
                                              D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &radiance_clear,
                                              L"Material diagnostics");
    graphics_.resize_swap_chain(width, height);
    view_depth_ = std::move(view_depth);
    visibility_ = std::move(visibility);
    lighting_ = std::move(lighting);
    preview_ = std::move(preview);
    occlusion_ = std::move(occlusion);
    normals_ = std::move(normals);
    geometric_normals_ = std::move(geometric_normals);
    reflections_ = std::move(reflections);
    material_preview_ = std::move(material_preview);
    path_history_ = {};
    path_samples_ = 0;
    temporal_history_ = {};
    temporal_frames_ = 0;
    temporal_settle_ = 0;
    temporal_resolved_ = false;

    D3D12_DEPTH_STENCIL_VIEW_DESC depth_view{.Format = depth_format, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D};
    device.CreateDepthStencilView(view_depth_.Get(), &depth_view, dsvs_.cpu(1));
    depth_view.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
    device.CreateDepthStencilView(view_depth_.Get(), &depth_view, dsvs_.cpu(2));
    device.CreateRenderTargetView(visibility_.Get(), nullptr, rtvs_.cpu(0));
    device.CreateRenderTargetView(lighting_.Get(), nullptr, rtvs_.cpu(1));
    device.CreateRenderTargetView(preview_.Get(), nullptr, rtvs_.cpu(2));
    device.CreateRenderTargetView(occlusion_.Get(), nullptr, rtvs_.cpu(3));
    device.CreateRenderTargetView(normals_.Get(), nullptr, rtvs_.cpu(4));
    device.CreateRenderTargetView(reflections_.Get(), nullptr, rtvs_.cpu(5));
    device.CreateRenderTargetView(material_preview_.Get(), nullptr, rtvs_.cpu(6));
    device.CreateRenderTargetView(geometric_normals_.Get(), nullptr, rtvs_.cpu(7));
    shader_view(device, *geometric_normals_.Get(), scene_color_format, srvs_.cpu(geometric_normal_srv));
    for (unsigned index = static_cast<unsigned>(Output::BaseColor); index <= static_cast<unsigned>(Output::Emission); ++index) {
        shader_view(device, *material_preview_.Get(), lighting_format, srvs_.cpu(index));
    }
    shader_view(device, *visibility_.Get(), visibility_format, srvs_.cpu(static_cast<unsigned>(Output::Visibility)));
    shader_view(device, *lighting_.Get(), lighting_format, srvs_.cpu(static_cast<unsigned>(Output::Lighting)));
    shader_view(device, *lighting_.Get(), lighting_format, srvs_.cpu(reflection_source_srv));
    shader_view(device, *material_preview_.Get(), lighting_format, srvs_.cpu(static_cast<unsigned>(Output::ProbeDiffuse)));
    shader_view(device, *occlusion_.Get(), visibility_format, srvs_.cpu(static_cast<unsigned>(Output::Occlusion)));
    shader_view(device, *view_depth_.Get(), DXGI_FORMAT_R32_FLOAT, srvs_.cpu(static_cast<unsigned>(Output::Depth)));
    shader_view(device, *normals_.Get(), scene_color_format, srvs_.cpu(static_cast<unsigned>(Output::Normals)));
    shader_view(device, *reflections_.Get(), lighting_format, srvs_.cpu(static_cast<unsigned>(Output::Reflections)));
    width_ = width;
    height_ = height;
}

void Renderer::draw(const Camera &camera, FrameOptions options, FrameDestination destination, const Bounds *selection) {
    auto projection = camera.projection(static_cast<float>(width_) / height_);
    const auto camera_view = camera.view();
    const bool temporal = options.temporal_antialiasing && options.output == Output::Lighting;
    if (temporal) {
        ensure_temporal_history();
        XMFLOAT4X4 stable_view;
        XMStoreFloat4x4(&stable_view, camera_view * projection);
        if (!same_temporal_inputs(options, temporal_inputs_)) {
            temporal_frames_ = 0;
        }
        if (temporal_frames_ == 0 || std::memcmp(&stable_view, &temporal_camera_, sizeof(stable_view)) != 0) {
            temporal_settle_ = temporal_phases;
            temporal_camera_ = stable_view;
        }
        const auto phase = temporal_frames_ % temporal_phases + 1;
        XMFLOAT4X4 matrix;
        XMStoreFloat4x4(&matrix, projection);
        matrix._31 += 2.0f * (radical_inverse(phase, 2) - 0.5f) / static_cast<float>(width_);
        matrix._32 += 2.0f * (radical_inverse(phase, 3) - 0.5f) / static_cast<float>(height_);
        projection = XMLoadFloat4x4(&matrix);
    } else if (options.output == Output::Lighting) {
        temporal_frames_ = 0;
        temporal_settle_ = 0;
    }
    const auto view_projection = camera_view * projection;
    const auto inverse_view = XMMatrixInverse(nullptr, view_projection);
    FrameConstants frame{};
    XMStoreFloat4x4(&frame.view_projection, view_projection);
    frame.light_view_projection = light_view_projection_;
    frame.direction_to_light = direction_to_light_;
    frame.camera_position = {camera.position.x, camera.position.y, camera.position.z, 1};
    frame.reflection_distance = options.reflection_range;
    frame.camera_clip_distances = {camera.near_distance_m, camera.far_distance_m, 0, 0};
    const float yaw = XMConvertToRadians(environment_.yaw_degrees);
    frame.environment_controls = {std::cos(yaw), std::sin(yaw), environment_.strength,
                                  environment_texture_.resource ? 1.0f : 0.0f};
    const bool reference = options.output == Output::PathReference;
    if (reference) {
        ensure_path_history();
        if (std::memcmp(&frame.view_projection, &path_view_, sizeof(path_view_)) != 0 ||
            path_bounces_ != options.reference_bounces) {
            path_view_ = frame.view_projection;
            path_bounces_ = options.reference_bounces;
            path_samples_ = 0;
        }
    }
    frame.path_options = {path_samples_, options.reference_bounces, ray_nodes_ ? 1U : 0U, 0U};
    frame.ambient_controls = {options.ao_radius, options.ao_intensity, 0, 0};
    const bool accumulate = reference && path_samples_ < options.reference_samples;
    frame.previous_view_projection = temporal_previous_view_;
    frame.temporal_controls.x = temporal_frames_ != 0 ? 1.0f : 0.0f;
    const bool use_probes = !reference && (options.diffuse_probes || options.output == Output::ProbeDiffuse);
    if (use_probes) {
        prepare_probes(options);
        frame.probe_origin_spacing = probe_origin_spacing_;
        frame.probe_dimensions = {probe_dimensions_[0], probe_dimensions_[1], probe_dimensions_[2], 1U};
        frame.probe_controls = {probe_radius_, options.probe_strength, 0, 0};
    }
    const bool update_probes = use_probes && !probes_valid_;

    const D3D12_RANGE no_read{0, 0};
    void *mapped{};
    check(frame_buffer_->Map(0, &no_read, &mapped), "Map frame constants");
    std::memcpy(mapped, &frame, sizeof(frame));
    const D3D12_RANGE written{0, sizeof(frame)};
    frame_buffer_->Unmap(0, &written);

    auto &list = graphics_.begin();
    camera_culling_ = !reference && options.gpu_frustum_culling && instance_buffer_.Get() != nullptr;
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Culling));
    if (camera_culling_) {
        culling_.record(list, frame.view_projection, *instance_buffer_.Get());
    }

    ID3D12DescriptorHeap *heaps[] = {srvs_.native(), material_samplers_.native()};
    list.SetDescriptorHeaps(static_cast<UINT>(std::size(heaps)), heaps);
    list.SetGraphicsRootSignature(root_.Get());
    list.SetGraphicsRootConstantBufferView(0, frame_buffer_->GetGPUVirtualAddress());
    list.SetGraphicsRootDescriptorTable(6, srvs_.gpu(material_texture_srv));
    list.SetGraphicsRootDescriptorTable(7, material_samplers_.gpu(0));
    list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const bool use_shadow_map = options.technique != Technique::RayTraced || options.output == Output::ShadowMap;
    const bool use_occlusion = options.ambient_occlusion || options.output == Output::Occlusion;
    const bool use_reflections = options.output == Output::Reflections ||
                                 (options.output == Output::Lighting && options.screen_reflections);
    const bool update_directional_shadow = !reference && use_shadow_map && !directional_shadow_ready_;
    const bool update_local_shadows = !reference && options.technique != Technique::RayTraced &&
                                      !local_shadows_ready_ && !local_shadows_.matrices().empty();
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Shadow));
    if (update_directional_shadow) {
        draw_shadow_map(list);
    }
    if (update_local_shadows) {
        draw_local_shadow_maps(list);
    }
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Surface));
    if (!reference) {
        draw_surfaces(list);
    }
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Visibility));
    if (!reference) {
        draw_visibility(list, options, view_projection);
    }
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Occlusion));
    if (!reference && use_occlusion) {
        draw_occlusion(list, projection, inverse_view, options);
    }
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Probes));
    if (update_probes) {
        draw_probes(list);
    }
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Lighting));
    if (!reference) {
        draw_lighting(list, options, inverse_view);
    }
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Reflections));
    if (!reference && use_reflections) {
        draw_reflections(list, view_projection, options.hybrid_reflections && ray_nodes_);
    }
    const bool inspect_material = options.output >= Output::BaseColor && options.output <= Output::Emission;
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Materials));
    if (inspect_material) {
        draw_material_preview(list, options.output);
    }
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Reference));
    if (accumulate) {
        draw_reference(list, inverse_view);
    }
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Reconstruction));
    if (temporal) {
        draw_temporal(list, inverse_view);
    }
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Preview));
    viewport(list, width_, height_);
    draw_preview(list, options, selection, temporal, camera);
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Count));
    if (!reference) {
        Device::transition(list, *view_depth_.Get(), sampled_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    }
    const bool present = destination == FrameDestination::Window;
    if (present) {
        graphics_.copy_to_back_buffer(*preview_.Get());
    }
    timestamps_.resolve(list);
    graphics_.submit(present);
    directional_shadow_ready_ |= update_directional_shadow;
    local_shadows_ready_ |= update_local_shadows;
    if (accumulate) {
        ++path_samples_;
    }
    if (update_probes) {
        probes_valid_ = true;
    }
    temporal_resolved_ = temporal;
    if (temporal) {
        temporal_previous_view_ = frame.view_projection;
        temporal_inputs_ = options;
        ++temporal_frames_;
        if (temporal_settle_ != 0) {
            --temporal_settle_;
        }
    }
    timestamps_.read(timings_.milliseconds);
    if (!camera_culling_) {
        timings_.milliseconds[static_cast<unsigned>(Stage::Culling)] = 0.0;
    }
    if (!update_directional_shadow && !update_local_shadows) {
        timings_.milliseconds[static_cast<unsigned>(Stage::Shadow)] = 0.0;
    }
    if (!use_occlusion || reference) {
        timings_.milliseconds[static_cast<unsigned>(Stage::Occlusion)] = 0.0;
    }
    if (!use_reflections || reference) {
        timings_.milliseconds[static_cast<unsigned>(Stage::Reflections)] = 0.0;
    }
    if (!inspect_material) {
        timings_.milliseconds[static_cast<unsigned>(Stage::Materials)] = 0.0;
    }
    if (!update_probes) {
        timings_.milliseconds[static_cast<unsigned>(Stage::Probes)] = 0.0;
    }
    if (reference) {
        timings_.milliseconds[static_cast<unsigned>(Stage::Surface)] = 0.0;
        timings_.milliseconds[static_cast<unsigned>(Stage::Visibility)] = 0.0;
        timings_.milliseconds[static_cast<unsigned>(Stage::Lighting)] = 0.0;
    }
    if (!accumulate) {
        timings_.milliseconds[static_cast<unsigned>(Stage::Reference)] = 0.0;
    }
    if (!temporal) {
        timings_.milliseconds[static_cast<unsigned>(Stage::Reconstruction)] = 0.0;
    }
}

void Renderer::draw_shadow_map(ID3D12GraphicsCommandList &list) {
    Device::transition(list, *shadow_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_DEPTH_WRITE);
    viewport(list, shadow_size, shadow_size);
    const auto depth = dsvs_.cpu(0);
    list.OMSetRenderTargets(0, nullptr, FALSE, &depth);
    list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
    list.SetPipelineState(shadow_pipeline_.Get());
    draw_geometry(list, false);
    Device::transition(list, *shadow_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_local_shadow_maps(ID3D12GraphicsCommandList &list) {
    local_shadows_.begin_depth(list);
    viewport(list, LocalShadowMaps::extent, LocalShadowMaps::extent);
    list.SetPipelineState(local_shadow_pipeline_.Get());
    const auto matrices = local_shadows_.matrices();
    for (unsigned index = 0; index < matrices.size(); ++index) {
        const auto depth = local_shadows_.dsv(index);
        list.OMSetRenderTargets(0, nullptr, FALSE, &depth);
        list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        list.SetGraphicsRoot32BitConstants(2, pass_constant_count, &matrices[index], 0);
        draw_geometry(list, false);
    }
    local_shadows_.end_depth(list);
}

void Renderer::draw_surfaces(ID3D12GraphicsCommandList &list) {
    Device::transition(list, *normals_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    Device::transition(list, *geometric_normals_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    viewport(list, width_, height_);
    const D3D12_CPU_DESCRIPTOR_HANDLE targets[] = {rtvs_.cpu(4), rtvs_.cpu(7)};
    const auto depth = dsvs_.cpu(1);
    list.OMSetRenderTargets(static_cast<UINT>(std::size(targets)), targets, FALSE, &depth);
    for (const auto target : targets) {
        list.ClearRenderTargetView(target, empty_background, 0, nullptr);
    }
    list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
    list.SetPipelineState(surface_pipeline_.Get());
    draw_geometry(list);
    Device::transition(list, *normals_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Device::transition(list, *geometric_normals_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Device::transition(list, *view_depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, sampled_depth);
}

void Renderer::draw_visibility(ID3D12GraphicsCommandList &list, FrameOptions options, const XMMATRIX &view_projection) {
    const auto technique = options.technique;
    Device::transition(list, *visibility_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    viewport(list, width_, height_);
    const auto target = rtvs_.cpu(0);
    const auto depth = dsvs_.cpu(2);
    const bool ray_traced = technique == Technique::RayTraced;
    list.OMSetRenderTargets(1, &target, FALSE, ray_traced ? nullptr : &depth);
    list.ClearRenderTargetView(target, visibility_background, 0, nullptr);
    list.SetPipelineState(visibility_pipelines_[static_cast<unsigned>(technique)].Get());
    if (ray_traced) {
        if (ray_nodes_) {
            XMFLOAT4X4 inverse;
            XMStoreFloat4x4(&inverse, XMMatrixInverse(nullptr, view_projection));
            list.SetGraphicsRoot32BitConstants(2, pass_constant_count, &inverse, 0);
            list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
            list.SetGraphicsRootDescriptorTable(4, srvs_.gpu(ray_nodes_srv));
            list.SetGraphicsRootDescriptorTable(5, srvs_.gpu(ray_triangles_srv));
            list.DrawInstanced(3, 1, 0, 0);
        }
    } else {
        list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(static_cast<unsigned>(Output::ShadowMap)));
        if (technique == Technique::Filtered || technique == Technique::Soft) {
            const float parameters[pass_constant_count] = {options.shadow_filter_scale};
            list.SetGraphicsRoot32BitConstants(2, pass_constant_count, parameters, 0);
        }
        draw_geometry(list);
    }
    Device::transition(list, *visibility_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_occlusion(ID3D12GraphicsCommandList &list, const XMMATRIX &projection,
                              const XMMATRIX &inverse_view, FrameOptions options) {
    Device::transition(list, *occlusion_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto target = rtvs_.cpu(3);
    list.OMSetRenderTargets(1, &target, FALSE, nullptr);
    list.ClearRenderTargetView(target, occlusion_background, 0, nullptr);
    list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
    if (options.ray_ambient_occlusion && ray_nodes_) {
        XMFLOAT4X4 matrix;
        XMStoreFloat4x4(&matrix, inverse_view);
        list.SetGraphicsRoot32BitConstants(2, pass_constant_count, &matrix, 0);
        list.SetGraphicsRootDescriptorTable(4, srvs_.gpu(ray_nodes_srv));
        list.SetGraphicsRootDescriptorTable(5, srvs_.gpu(ray_triangles_srv));
        list.SetPipelineState(ray_ao_pipeline_.Get());
    } else {
        list.SetGraphicsRootDescriptorTable(3, srvs_.gpu(static_cast<unsigned>(Output::Normals)));
        XMFLOAT4X4 matrix;
        XMStoreFloat4x4(&matrix, projection);
        const float parameters[pass_constant_count] = {matrix._11, matrix._22, matrix._33, matrix._43,
                                                     options.ao_radius, options.ao_intensity};
        list.SetGraphicsRoot32BitConstants(2, static_cast<UINT>(std::size(parameters)), parameters, 0);
        list.SetPipelineState(occlusion_pipeline_.Get());
    }
    list.DrawInstanced(3, 1, 0, 0);
    Device::transition(list, *occlusion_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_lighting(ID3D12GraphicsCommandList &list, FrameOptions frame, const XMMATRIX &inverse_view) {
    const bool show_probes = frame.output == Output::ProbeDiffuse;
    auto &color = show_probes ? *material_preview_.Get() : *lighting_.Get();
    Device::transition(list, color, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto target = rtvs_.cpu(show_probes ? 6 : 1);
    const auto depth = dsvs_.cpu(2);
    list.OMSetRenderTargets(1, &target, FALSE, &depth);
    list.ClearRenderTargetView(target, frame.output == Output::ProbeDiffuse ? empty_background : light_background, 0, nullptr);
    if (environment_texture_.resource && frame.output != Output::ProbeDiffuse) {
        list.OMSetRenderTargets(1, &target, FALSE, nullptr);
        draw_sky(list, inverse_view);
        list.OMSetRenderTargets(1, &target, FALSE, &depth);
    }
    list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(static_cast<unsigned>(Output::Visibility)));
    list.SetGraphicsRootDescriptorTable(3, srvs_.gpu(static_cast<unsigned>(Output::Occlusion)));
    list.SetGraphicsRootDescriptorTable(4, srvs_.gpu(ray_nodes_srv));
    list.SetGraphicsRootDescriptorTable(5, srvs_.gpu(ray_triangles_srv));
    const std::uint32_t options[pass_constant_count] = {
        frame.ambient_occlusion ? 1U : 0U,
        frame.technique == Technique::RayTraced && ray_nodes_ ? 1U : 0U,
        frame.technique == Technique::Hard ? 0U : 1U,
        frame.technique == Technique::RayTraced ? 0U : 1U,
        frame.output == Output::ProbeDiffuse ? 1U : 0U
    };
    list.SetGraphicsRoot32BitConstants(2, static_cast<UINT>(std::size(options)), options, 0);
    list.SetPipelineState(lighting_pipeline_.Get());
    draw_geometry(list);
    Device::transition(list, color, D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::prepare_probes(FrameOptions options) {
    constexpr std::array<unsigned, 3> maximum_dimensions{8, 6, 8};
    XMFLOAT3 extent;
    XMStoreFloat3(&extent, XMLoadFloat3(&world_bounds_.max) - XMLoadFloat3(&world_bounds_.min));
    const float spacing = std::max({options.probe_spacing,
        extent.x / static_cast<float>(maximum_dimensions[0] - 2),
        extent.y / static_cast<float>(maximum_dimensions[1] - 2),
        extent.z / static_cast<float>(maximum_dimensions[2] - 2)});
    const XMFLOAT4 origin_spacing{world_bounds_.min.x - 0.5f * spacing,
                                  world_bounds_.min.y - 0.5f * spacing,
                                  world_bounds_.min.z - 0.5f * spacing, spacing};
    const std::array<unsigned, 3> dimensions{
        std::clamp(static_cast<unsigned>(std::ceil(extent.x / spacing)) + 2, 2U, maximum_dimensions[0]),
        std::clamp(static_cast<unsigned>(std::ceil(extent.y / spacing)) + 2, 2U, maximum_dimensions[1]),
        std::clamp(static_cast<unsigned>(std::ceil(extent.z / spacing)) + 2, 2U, maximum_dimensions[2])
    };
    if (!probe_atlas_ || dimensions != probe_dimensions_) {
        const auto clear = color_clear(lighting_format, empty_background);
        auto &device = graphics_.native();
        probe_atlas_ = create_texture_2d(device, dimensions[0] * dimensions[1], dimensions[2] * 6,
                                         lighting_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear, L"World diffuse probes");
        device.CreateRenderTargetView(probe_atlas_.Get(), nullptr, rtvs_.cpu(probe_rtv));
        shader_view(device, *probe_atlas_.Get(), lighting_format, srvs_.cpu(probe_atlas_srv));
        probe_dimensions_ = dimensions;
        probes_valid_ = false;
    }
    if (std::memcmp(&origin_spacing, &probe_origin_spacing_, sizeof(origin_spacing)) != 0 ||
        probe_radius_ != options.probe_radius) {
        probe_origin_spacing_ = origin_spacing;
        probe_radius_ = options.probe_radius;
        probes_valid_ = false;
    }
}

void Renderer::draw_probes(ID3D12GraphicsCommandList &list) {
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto target_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    Device::transition(list, *probe_atlas_.Get(), sampled, target_state);
    viewport(list, probe_dimensions_[0] * probe_dimensions_[1], probe_dimensions_[2] * 6);
    const auto view = rtvs_.cpu(probe_rtv);
    list.OMSetRenderTargets(1, &view, FALSE, nullptr);
    list.SetGraphicsRootDescriptorTable(4, srvs_.gpu(ray_nodes_srv));
    list.SetGraphicsRootDescriptorTable(5, srvs_.gpu(ray_triangles_srv));
    list.SetPipelineState(probe_pipeline_.Get());
    list.DrawInstanced(3, 1, 0, 0);
    Device::transition(list, *probe_atlas_.Get(), target_state, sampled);
    viewport(list, width_, height_);
}

void Renderer::draw_sky(ID3D12GraphicsCommandList &list, const XMMATRIX &inverse_view) {
    XMFLOAT4X4 matrix;
    XMStoreFloat4x4(&matrix, inverse_view);
    list.SetGraphicsRoot32BitConstants(2, pass_constant_count, &matrix, 0);
    list.SetPipelineState(sky_pipeline_.Get());
    list.DrawInstanced(3, 1, 0, 0);
}

void Renderer::ensure_path_history() {
    if (path_history_.front()) {
        return;
    }
    auto &device = graphics_.native();
    const auto clear = color_clear(reference_format, empty_background);
    std::array<ComPtr<ID3D12Resource>, 2> histories;
    for (unsigned index = 0; index < histories.size(); ++index) {
        histories[index] = create_texture_2d(device, width_, height_, reference_format,
                      D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                      &clear, L"Reference path history");
        device.CreateRenderTargetView(histories[index].Get(), nullptr, rtvs_.cpu(path_target_rtv + index));
    }
    path_history_ = std::move(histories);
}

void Renderer::draw_reference(ID3D12GraphicsCommandList &list, const XMMATRIX &inverse_view) {
    const unsigned next = path_samples_ % 2;
    auto &target = *path_history_[next].Get();
    auto &previous = *path_history_[1 - next].Get();
    auto &device = graphics_.native();
    constexpr unsigned history_srv = static_cast<unsigned>(Output::PathReference);
    shader_view(device, previous, reference_format, srvs_.cpu(path_previous_srv));
    shader_view(device, target, reference_format, srvs_.cpu(history_srv));
    list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(path_previous_srv));
    list.SetGraphicsRootDescriptorTable(4, srvs_.gpu(ray_nodes_srv));
    list.SetGraphicsRootDescriptorTable(5, srvs_.gpu(ray_triangles_srv));
    XMFLOAT4X4 matrix;
    XMStoreFloat4x4(&matrix, inverse_view);
    list.SetGraphicsRoot32BitConstants(2, pass_constant_count, &matrix, 0);
    Device::transition(list, target, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto rtv = rtvs_.cpu(path_target_rtv + next);
    list.OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    viewport(list, width_, height_);
    list.SetPipelineState(path_pipeline_.Get());
    list.DrawInstanced(3, 1, 0, 0);
    Device::transition(list, target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_reflections(ID3D12GraphicsCommandList &list, const XMMATRIX &view_projection, bool hybrid) {
    Device::transition(list, *reflections_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto target = rtvs_.cpu(5);
    list.OMSetRenderTargets(1, &target, FALSE, nullptr);
    list.ClearRenderTargetView(target, empty_background, 0, nullptr);
    list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
    list.SetGraphicsRootDescriptorTable(3, srvs_.gpu(static_cast<unsigned>(Output::Normals)));
    list.SetGraphicsRootDescriptorTable(4, srvs_.gpu(hybrid ? ray_nodes_srv : static_cast<unsigned>(Output::Lighting)));
    if (hybrid) {
        list.SetGraphicsRootDescriptorTable(5, srvs_.gpu(ray_triangles_srv));
    }
    XMFLOAT4X4 inverse_view_projection;
    XMStoreFloat4x4(&inverse_view_projection, XMMatrixInverse(nullptr, view_projection));
    list.SetGraphicsRoot32BitConstants(2, pass_constant_count, &inverse_view_projection, 0);
    list.SetPipelineState(hybrid ? hybrid_reflections_pipeline_.Get() : reflections_pipeline_.Get());
    list.DrawInstanced(3, 1, 0, 0);
    Device::transition(list, *reflections_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::ensure_temporal_history() {
    if (temporal_history_.front().color) {
        return;
    }
    auto &device = graphics_.native();
    constexpr auto render_target = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    std::array<TemporalHistory, 2> histories;
    for (unsigned index = 0; index < histories.size(); ++index) {
        auto &history = histories[index];
        history.color = create_texture_2d(device, width_, height_, lighting_format, render_target, sampled,
                                          nullptr, L"Temporal scene-linear history");
        history.depth = create_texture_2d(device, width_, height_, DXGI_FORMAT_R32_FLOAT, render_target, sampled,
                                          nullptr, L"Temporal depth history");
        device.CreateRenderTargetView(history.color.Get(), nullptr, rtvs_.cpu(temporal_target_rtv + index * 2));
        device.CreateRenderTargetView(history.depth.Get(), nullptr, rtvs_.cpu(temporal_target_rtv + index * 2 + 1));
    }
    temporal_history_ = std::move(histories);
}

void Renderer::draw_temporal(ID3D12GraphicsCommandList &list, const XMMATRIX &inverse_view) {
    const unsigned next = temporal_frames_ % 2;
    const auto &target = temporal_history_[next];
    const auto &previous = temporal_history_[1 - next];
    auto &device = graphics_.native();
    shader_view(device, *previous.color.Get(), lighting_format, srvs_.cpu(temporal_hdr_srv));
    shader_view(device, *previous.depth.Get(), DXGI_FORMAT_R32_FLOAT, srvs_.cpu(temporal_depth_srv));
    shader_view(device, *target.color.Get(), lighting_format, srvs_.cpu(temporal_result_srv));
    list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(static_cast<unsigned>(Output::Lighting)));
    list.SetGraphicsRootDescriptorTable(3, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
    list.SetGraphicsRootDescriptorTable(4, srvs_.gpu(temporal_hdr_srv));
    list.SetGraphicsRootDescriptorTable(5, srvs_.gpu(temporal_depth_srv));
    XMFLOAT4X4 inverse;
    XMStoreFloat4x4(&inverse, inverse_view);
    list.SetGraphicsRoot32BitConstants(2, pass_constant_count, &inverse, 0);
    constexpr auto render_target = D3D12_RESOURCE_STATE_RENDER_TARGET;
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    Device::transition(list, *target.color.Get(), sampled, render_target);
    Device::transition(list, *target.depth.Get(), sampled, render_target);
    const D3D12_CPU_DESCRIPTOR_HANDLE views[] = {
        rtvs_.cpu(temporal_target_rtv + next * 2), rtvs_.cpu(temporal_target_rtv + next * 2 + 1)
    };
    list.OMSetRenderTargets(static_cast<UINT>(std::size(views)), views, FALSE, nullptr);
    viewport(list, width_, height_);
    list.SetPipelineState(temporal_pipeline_.Get());
    list.DrawInstanced(3, 1, 0, 0);
    Device::transition(list, *target.color.Get(), render_target, sampled);
    Device::transition(list, *target.depth.Get(), render_target, sampled);
}

void Renderer::draw_material_preview(ID3D12GraphicsCommandList &list, Output output) {
    Device::transition(list, *material_preview_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto target = rtvs_.cpu(6);
    const auto depth = dsvs_.cpu(2);
    list.OMSetRenderTargets(1, &target, FALSE, &depth);
    list.ClearRenderTargetView(target, empty_background, 0, nullptr);
    const std::uint32_t parameters[pass_constant_count] = {
        static_cast<unsigned>(output) - static_cast<unsigned>(Output::BaseColor)
    };
    list.SetGraphicsRoot32BitConstants(2, pass_constant_count, parameters, 0);
    list.SetPipelineState(material_pipeline_.Get());
    draw_geometry(list);
    Device::transition(list, *material_preview_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_preview(ID3D12GraphicsCommandList &list, FrameOptions options,
                            const Bounds *selection, bool temporal, const Camera &camera) {
    const auto output = options.output;
    Device::transition(list, *preview_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto target = rtvs_.cpu(2);
    list.OMSetRenderTargets(1, &target, FALSE, nullptr);
    list.ClearRenderTargetView(target, preview_background, 0, nullptr);
    if (output == Output::ShadowMap) {
        const unsigned side = std::min(width_, height_);
        viewport(list, side, side, (width_ - side) / 2, (height_ - side) / 2);
    }
    const auto index = static_cast<unsigned>(output);
    list.SetPipelineState(preview_pipeline_.Get());
    list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(temporal ? temporal_result_srv : index));
    list.SetGraphicsRootDescriptorTable(3, srvs_.gpu(static_cast<unsigned>(Output::Reflections)));
    const PreviewConstants constants{outputs[index].preview_mode, options.exposure_ev,
        output == Output::Lighting && options.screen_reflections ? 1U : 0U, camera.near_distance_m, camera.far_distance_m,
        options.reflection_strength};
    list.SetGraphicsRoot32BitConstants(2, pass_constant_count, &constants, 0);
    list.DrawInstanced(3, 1, 0, 0);
    if (selection && output == Output::Lighting) {
        const float bounds[] = {selection->min.x, selection->min.y, selection->min.z, 0,
                                selection->max.x, selection->max.y, selection->max.z, 0};
        list.SetPipelineState(outline_pipeline_.Get());
        list.SetGraphicsRoot32BitConstants(2, static_cast<UINT>(std::size(bounds)), bounds, 0);
        list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST);
        list.DrawInstanced(24, 1, 0, 0);
    }
    Device::transition(list, *preview_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
}

std::vector<std::uint8_t> Renderer::capture() {
    return graphics_.read_rgba(*preview_.Get());
}

platform::LinearImage Renderer::capture_linear(Output output) {
    const auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    if (output == Output::PathReference && path_samples_ != 0) {
        return graphics::read_hdr_texture(graphics_, *path_history_[(path_samples_ - 1) % 2].Get(), sampled);
    }
    if (output == Output::Lighting) {
        auto *image = temporal_resolved_ ? temporal_history_[(temporal_frames_ - 1) % 2].color.Get() : lighting_.Get();
        return graphics::read_hdr_texture(graphics_, *image, sampled);
    }
    throw std::invalid_argument("No scene-linear capture is available for this output.");
}

} // namespace tajs::renderer
