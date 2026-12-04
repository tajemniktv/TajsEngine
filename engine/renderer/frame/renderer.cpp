#include "engine/renderer/frame/renderer.h"

#include "engine/graphics/shaders/bytecode.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/geometry/indexed_mesh.h"
#include "engine/renderer/transport/ray_bvh.h"

#include <algorithm>
#include <cmath>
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

bool same_point(const XMFLOAT3 &left, const XMFLOAT3 &right) {
    return left.x == right.x && left.y == right.y && left.z == right.z;
}

bool same_transform(const SceneInstance &left, const SceneInstance &right) {
    return left.shape == right.shape && same_point(left.data.position, right.data.position) &&
           same_point(left.data.scale, right.data.scale);
}

bool same_instance(const SceneInstance &left, const SceneInstance &right) {
    const auto &a = left.data.material;
    const auto &b = right.data.material;
    return same_point(left.data.position, right.data.position) && same_point(left.data.scale, right.data.scale) &&
           same_point(a.base_color, b.base_color) && a.roughness == b.roughness && a.metallic == b.metallic;
}

constexpr unsigned shadow_size = 2048;
constexpr DXGI_FORMAT depth_format = DXGI_FORMAT_D32_FLOAT;
constexpr DXGI_FORMAT visibility_format = DXGI_FORMAT_R8_UNORM;
constexpr DXGI_FORMAT scene_color_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr unsigned ray_nodes_srv = static_cast<unsigned>(outputs.size());
constexpr unsigned ray_triangles_srv = ray_nodes_srv + 1;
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
    XMFLOAT4 reflection_controls;
};

constexpr unsigned frame_constant_count = sizeof(FrameConstants) / sizeof(std::uint32_t);
static_assert(frame_constant_count == 44);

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

constexpr D3D12_INPUT_ELEMENT_DESC vertex_layout[] = {
    {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 1, offsetof(InstanceData, position),
     D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
    {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 1, offsetof(InstanceData, scale),
     D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
    {"COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 1,
     offsetof(InstanceData, material) + offsetof(assets::SurfaceMaterial, base_color),
     D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
    {"TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT, 1,
     offsetof(InstanceData, material) + offsetof(assets::SurfaceMaterial, roughness),
     D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1}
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

void structured_view(ID3D12Device &device, ID3D12Resource &resource, unsigned count, unsigned stride,
                     D3D12_CPU_DESCRIPTOR_HANDLE handle) {
    D3D12_SHADER_RESOURCE_VIEW_DESC view{
        .Format = DXGI_FORMAT_UNKNOWN,
        .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING
    };
    view.Buffer.NumElements = count;
    view.Buffer.StructureByteStride = stride;
    device.CreateShaderResourceView(&resource, &view, handle);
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
      rtvs_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 6),
      dsvs_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 3),
      srvs_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, ray_triangles_srv + 1,
            D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) {
    make_shadow_map();
    make_primitive_meshes();
    make_pipelines(assets);
}

void Renderer::make_pipelines(const std::filesystem::path &assets) {
    auto &device = graphics_.native();
    D3D12_DESCRIPTOR_RANGE texture_ranges[4]{};
    D3D12_ROOT_PARAMETER parameters[6]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants = {0, 0, frame_constant_count};
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[2].Constants = {1, 0, pass_constant_count};
    constexpr unsigned texture_parameters[] = {1, 3, 4, 5};
    for (unsigned index = 0; index < std::size(texture_ranges); ++index) {
        texture_ranges[index] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, index, 0, 0};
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
    const D3D12_ROOT_SIGNATURE_DESC signature{static_cast<UINT>(std::size(parameters)), parameters, 1, &sampler,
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
    const auto view_vs = load_shader(assets / "ViewVertex.dxil");
    const auto lighting_ps = load_shader(assets / "Shade.dxil");
    const auto preview_vs = load_shader(assets / "PreviewVertex.dxil");
    const auto preview_ps = load_shader(assets / "PreviewPixel.dxil");
    const auto outline_vs = load_shader(assets / "OutlineVertex.dxil");
    const auto outline_ps = load_shader(assets / "OutlinePixel.dxil");
    const auto occlusion_ps = load_shader(assets / "AmbientOcclusion.dxil");
    const auto surface_ps = load_shader(assets / "SurfaceProducts.dxil");
    const auto reflections_ps = load_shader(assets / "ScreenReflections.dxil");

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
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&shadow_pipeline_)), "Create shadow depth pipeline");

    desc.VS = bytecode(view_vs);
    desc.NumRenderTargets = 1;
    desc.PS = bytecode(surface_ps);
    desc.RTVFormats[0] = scene_color_format;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&surface_pipeline_)), "Create camera surface pipeline");

    desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL;
    desc.RTVFormats[0] = visibility_format;
    for (unsigned index = 0; index < techniques.size(); ++index) {
        const auto shader = load_shader(assets / techniques[index].shader_file);
        desc.PS = bytecode(shader);
        check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&visibility_pipelines_[index])),
              "Create visibility pipeline");
    }

    desc.PS = bytecode(lighting_ps);
    desc.RTVFormats[0] = scene_color_format;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&lighting_pipeline_)), "Create lighting pipeline");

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
    desc.PS = bytecode(reflections_ps);
    desc.RTVFormats[0] = scene_color_format;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&reflections_pipeline_)), "Create screen reflection pipeline");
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
            .screen_reflections = settings.screen_reflections,
            .exposure_ev = settings.exposure_ev,
            .ao_radius = settings.ao_radius,
            .ao_intensity = settings.ao_intensity,
            .reflection_range = settings.reflection_range,
            .reflection_strength = settings.reflection_strength,
            .shadow_filter_scale = settings.shadow_filter_scale};
}

void Renderer::make_primitive_meshes() {
    for (const auto shape : {scene::Shape::Box, scene::Shape::Column}) {
        auto &primitive = meshes_[static_cast<unsigned>(shape)];
        primitive.corners = primitive_vertices(shape);
        const auto mesh = index_mesh(primitive.corners);
        const graphics::StaticBufferUpload uploads[] = {
            {std::as_bytes(std::span(mesh.vertices)), D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, L"Primitive vertices"},
            {std::as_bytes(std::span(mesh.indices)), D3D12_RESOURCE_STATE_INDEX_BUFFER, L"Primitive indices"}
        };
        auto buffers = graphics::upload_static_buffers(graphics_, uploads);
        primitive.vertices = std::move(buffers[0]);
        primitive.indices = std::move(buffers[1]);
        primitive.vertex_view = {primitive.vertices->GetGPUVirtualAddress(),
                                 static_cast<UINT>(uploads[0].bytes.size()), sizeof(Vertex)};
        primitive.index_view = {primitive.indices->GetGPUVirtualAddress(),
                                static_cast<UINT>(uploads[1].bytes.size()), DXGI_FORMAT_R32_UINT};
    }
}

SceneUploadStats Renderer::set_scene(const scene::SceneDocument &document, bool ray_shadows) {
    auto scene = build_scene(document);
    SceneUploadStats stats;
    std::array<bool, 2> mesh_used{};
    for (const auto &instance : scene.instances) {
        mesh_used[static_cast<unsigned>(instance.shape)] = true;
    }
    stats.meshes_in_use = static_cast<unsigned>(std::ranges::count(mesh_used, true));
    const bool instance_count_changed = instances_.size() != scene.instances.size();
    const bool transforms_changed = instance_count_changed ||
                                    !std::ranges::equal(instances_, scene.instances, same_transform);
    const bool rebuild_bvh = ray_shadows && (transforms_changed || !ray_geometry_current_);
    RayBvh ray_scene;
    if (rebuild_bvh) {
        std::size_t corner_count = 0;
        for (const auto &instance : scene.instances) {
            corner_count += meshes_[static_cast<unsigned>(instance.shape)].corners.size();
        }
        std::vector<Vertex> corners;
        corners.reserve(corner_count);
        for (const auto &instance : scene.instances) {
            const auto origin = XMLoadFloat3(&instance.data.position);
            const auto scale = XMLoadFloat3(&instance.data.scale);
            for (auto vertex : meshes_[static_cast<unsigned>(instance.shape)].corners) {
                XMStoreFloat3(&vertex.position, XMLoadFloat3(&vertex.position) * scale + origin);
                corners.push_back(vertex);
            }
        }
        ray_scene = build_ray_bvh(corners);
        stats.ray_bvh_rebuilt = true;
    }

    struct InstanceUpdate {
        std::size_t first;
        std::size_t count;
    };

    std::vector<InstanceUpdate> updates;
    std::vector<InstanceData> instance_data;
    if (instance_count_changed) {
        instance_data.reserve(scene.instances.size());
        for (const auto &instance : scene.instances) {
            instance_data.push_back(instance.data);
        }
    } else {
        for (std::size_t first = 0; first < instances_.size();) {
            if (same_instance(instances_[first], scene.instances[first])) {
                ++first;
                continue;
            }
            std::size_t end = first;
            do {
                instance_data.push_back(scene.instances[end++].data);
            } while (end < instances_.size() && !same_instance(instances_[end], scene.instances[end]));
            updates.push_back({first, end - first});
            first = end;
        }
    }
    const auto instance_bytes = std::as_bytes(std::span(instance_data));
    std::vector<graphics::StaticBufferUpload> uploads;
    if (instance_count_changed && !instance_bytes.empty()) {
        uploads.push_back({instance_bytes, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, L"Scene instances"});
    }
    if (!ray_scene.nodes.empty()) {
        uploads.push_back({std::as_bytes(std::span(ray_scene.nodes)), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, L"Ray BVH nodes"});
        uploads.push_back({std::as_bytes(std::span(ray_scene.triangles)), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, L"Ray BVH triangles"});
    }
    auto buffers = graphics::upload_static_buffers(graphics_, uploads);
    if (instance_count_changed) {
        instance_buffer_ = instance_bytes.empty() ? ComPtr<ID3D12Resource>{} : std::move(buffers.front());
        stats.instance_bytes = instance_bytes.size();
    } else if (!updates.empty()) {
        auto staging = graphics_.upload(instance_bytes);
        auto &list = graphics_.begin();
        constexpr auto vertex_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
        constexpr auto copy_state = D3D12_RESOURCE_STATE_COPY_DEST;
        Device::transition(list, *instance_buffer_.Get(), vertex_state, copy_state);
        std::size_t source_offset = 0;
        for (const auto [first, count] : updates) {
            const auto length = count * sizeof(InstanceData);
            list.CopyBufferRegion(instance_buffer_.Get(), first * sizeof(InstanceData), staging.Get(), source_offset, length);
            source_offset += length;
        }
        stats.instance_bytes = instance_bytes.size();
        Device::transition(list, *instance_buffer_.Get(), copy_state, vertex_state);
        graphics_.submit();
    }

    instances_ = std::move(scene.instances);
    if (transforms_changed || rebuild_bvh) {
        ray_nodes_.Reset();
        ray_triangles_.Reset();
        ray_geometry_current_ = rebuild_bvh;
        if (!ray_scene.nodes.empty()) {
            ray_nodes_ = std::move(buffers[buffers.size() - 2]);
            ray_triangles_ = std::move(buffers.back());
            structured_view(graphics_.native(), *ray_nodes_.Get(), static_cast<unsigned>(ray_scene.nodes.size()),
                            sizeof(RayBvhNode), srvs_.cpu(ray_nodes_srv));
            structured_view(graphics_.native(), *ray_triangles_.Get(), static_cast<unsigned>(ray_scene.triangles.size()),
                            sizeof(RayTriangle), srvs_.cpu(ray_triangles_srv));
        }
    }

    const auto minimum = XMLoadFloat3(&scene.min);
    const auto maximum = XMLoadFloat3(&scene.max);
    const auto center = (minimum + maximum) * 0.5f;
    const auto light = XMLoadFloat3(&scene.direction_to_light);
    const float radius = XMVectorGetX(XMVector3Length(maximum - minimum)) * 0.5f + 0.3f;
    const auto up = std::abs(scene.direction_to_light.y) > 0.98f ? XMVectorSet(0, 0, 1, 0)
                                                               : XMVectorSet(0, 1, 0, 0);
    const auto view = XMMatrixLookAtLH(center + light * (2 * radius), center, up);
    const auto projection = XMMatrixOrthographicLH(2 * radius, 2 * radius, radius * 0.9f, radius * 3.1f);
    XMStoreFloat4x4(&light_view_projection_, view * projection);
    XMStoreFloat4(&direction_to_light_, light);
    return stats;
}

void Renderer::draw_geometry(ID3D12GraphicsCommandList &list) const {
    if (instances_.empty()) {
        return;
    }
    const D3D12_VERTEX_BUFFER_VIEW instance_view{instance_buffer_->GetGPUVirtualAddress(),
        static_cast<UINT>(instances_.size() * sizeof(InstanceData)), sizeof(InstanceData)};
    list.IASetVertexBuffers(1, 1, &instance_view);

    // Keep scene order when two primitives cover the same depth.
    for (std::size_t first = 0; first < instances_.size();) {
        const auto shape = instances_[first].shape;
        std::size_t end = first + 1;
        while (end < instances_.size() && instances_[end].shape == shape) {
            ++end;
        }
        const auto &mesh = meshes_[static_cast<unsigned>(shape)];
        list.IASetVertexBuffers(0, 1, &mesh.vertex_view);
        list.IASetIndexBuffer(&mesh.index_view);
        const auto index_count = static_cast<UINT>(mesh.index_view.SizeInBytes / sizeof(std::uint32_t));
        list.DrawIndexedInstanced(index_count, static_cast<UINT>(end - first), 0, 0, static_cast<UINT>(first));
        first = end;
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
    const auto lighting_clear = color_clear(scene_color_format, light_background);
    const auto preview_clear = color_clear(Device::color_format, preview_background);
    const auto occlusion_clear = color_clear(visibility_format, occlusion_background);
    const auto surface_clear = color_clear(scene_color_format, empty_background);
    auto view_depth = create_texture_2d(device, width, height, DXGI_FORMAT_R32_TYPELESS,
                                        D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                        &depth_clear, L"Camera depth");
    auto visibility = create_texture_2d(device, width, height, visibility_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &visibility_clear, L"Light visibility");
    auto lighting = create_texture_2d(device, width, height, scene_color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &lighting_clear, L"Scene-linear lighting");
    auto preview = create_texture_2d(device, width, height, Device::color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                     D3D12_RESOURCE_STATE_COPY_SOURCE, &preview_clear, L"Display preview");
    auto occlusion = create_texture_2d(device, width, height, visibility_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &occlusion_clear, L"Ambient occlusion");
    auto normals = create_texture_2d(device, width, height, scene_color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &surface_clear, L"World normals and roughness");
    auto reflections = create_texture_2d(device, width, height, scene_color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &surface_clear, L"Screen reflection hits");
    graphics_.resize_swap_chain(width, height);
    view_depth_ = std::move(view_depth);
    visibility_ = std::move(visibility);
    lighting_ = std::move(lighting);
    preview_ = std::move(preview);
    occlusion_ = std::move(occlusion);
    normals_ = std::move(normals);
    reflections_ = std::move(reflections);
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
    shader_view(device, *visibility_.Get(), visibility_format, srvs_.cpu(static_cast<unsigned>(Output::Visibility)));
    shader_view(device, *lighting_.Get(), scene_color_format, srvs_.cpu(static_cast<unsigned>(Output::Lighting)));
    shader_view(device, *occlusion_.Get(), visibility_format, srvs_.cpu(static_cast<unsigned>(Output::Occlusion)));
    shader_view(device, *view_depth_.Get(), DXGI_FORMAT_R32_FLOAT, srvs_.cpu(static_cast<unsigned>(Output::Depth)));
    shader_view(device, *normals_.Get(), scene_color_format, srvs_.cpu(static_cast<unsigned>(Output::Normals)));
    shader_view(device, *reflections_.Get(), scene_color_format, srvs_.cpu(static_cast<unsigned>(Output::Reflections)));
    width_ = width;
    height_ = height;
}

void Renderer::draw(const Camera &camera, FrameOptions options, FrameDestination destination, const Bounds *selection) {
    auto &list = graphics_.begin();
    const auto projection = Camera::projection(static_cast<float>(width_) / height_);
    const auto view_projection = camera.view() * projection;
    FrameConstants frame{};
    XMStoreFloat4x4(&frame.view_projection, view_projection);
    frame.light_view_projection = light_view_projection_;
    frame.direction_to_light = direction_to_light_;
    frame.camera_position = {camera.position.x, camera.position.y, camera.position.z, 1};
    frame.reflection_controls.x = options.reflection_range;

    ID3D12DescriptorHeap *heaps[] = {srvs_.native()};
    list.SetDescriptorHeaps(1, heaps);
    list.SetGraphicsRootSignature(root_.Get());
    list.SetGraphicsRoot32BitConstants(0, frame_constant_count, &frame, 0);
    list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const bool use_shadow_map = options.technique != Technique::RayTraced || options.output == Output::ShadowMap;
    const bool use_occlusion = options.ambient_occlusion || options.output == Output::Occlusion;
    const bool use_reflections = options.output == Output::Reflections ||
                                 (options.output == Output::Lighting && options.screen_reflections);
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Shadow));
    if (use_shadow_map) {
        draw_shadow_map(list);
    }
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Surface));
    draw_surfaces(list);
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Visibility));
    draw_visibility(list, options);
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Occlusion));
    if (use_occlusion) {
        draw_occlusion(list, projection, options);
    }
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Lighting));
    draw_lighting(list, options.ambient_occlusion);
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Reflections));
    if (use_reflections) {
        draw_reflections(list, view_projection);
    }
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Preview));
    draw_preview(list, options, selection);
    timestamps_.stamp(list, static_cast<unsigned>(Stage::Count));
    Device::transition(list, *view_depth_.Get(), sampled_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    const bool present = destination == FrameDestination::Window;
    if (present) {
        graphics_.copy_to_back_buffer(*preview_.Get());
    }
    timestamps_.resolve(list);
    graphics_.submit(present);
    timestamps_.read(timings_.milliseconds);
    if (!use_shadow_map) {
        timings_.milliseconds[static_cast<unsigned>(Stage::Shadow)] = 0.0;
    }
    if (!use_occlusion) {
        timings_.milliseconds[static_cast<unsigned>(Stage::Occlusion)] = 0.0;
    }
    if (!use_reflections) {
        timings_.milliseconds[static_cast<unsigned>(Stage::Reflections)] = 0.0;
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
    draw_geometry(list);
    Device::transition(list, *shadow_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_surfaces(ID3D12GraphicsCommandList &list) {
    Device::transition(list, *normals_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    viewport(list, width_, height_);
    const auto target = rtvs_.cpu(4);
    const auto depth = dsvs_.cpu(1);
    list.OMSetRenderTargets(1, &target, FALSE, &depth);
    list.ClearRenderTargetView(target, empty_background, 0, nullptr);
    list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
    list.SetPipelineState(surface_pipeline_.Get());
    draw_geometry(list);
    Device::transition(list, *normals_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Device::transition(list, *view_depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, sampled_depth);
}

void Renderer::draw_visibility(ID3D12GraphicsCommandList &list, FrameOptions options) {
    const auto technique = options.technique;
    Device::transition(list, *visibility_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    viewport(list, width_, height_);
    const auto target = rtvs_.cpu(0);
    const auto depth = dsvs_.cpu(2);
    list.OMSetRenderTargets(1, &target, FALSE, &depth);
    list.ClearRenderTargetView(target, visibility_background, 0, nullptr);
    list.SetPipelineState(visibility_pipelines_[static_cast<unsigned>(technique)].Get());
    if (technique != Technique::RayTraced) {
        list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(static_cast<unsigned>(Output::ShadowMap)));
    } else if (ray_nodes_) {
        list.SetGraphicsRootDescriptorTable(4, srvs_.gpu(ray_nodes_srv));
        list.SetGraphicsRootDescriptorTable(5, srvs_.gpu(ray_triangles_srv));
    }
    if (technique == Technique::Filtered || technique == Technique::Soft) {
        const float parameters[pass_constant_count] = {options.shadow_filter_scale};
        list.SetGraphicsRoot32BitConstants(2, pass_constant_count, parameters, 0);
    }
    if (technique != Technique::RayTraced || ray_nodes_) {
        draw_geometry(list);
    }
    Device::transition(list, *visibility_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_occlusion(ID3D12GraphicsCommandList &list, const XMMATRIX &projection, FrameOptions options) {
    Device::transition(list, *occlusion_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto target = rtvs_.cpu(3);
    list.OMSetRenderTargets(1, &target, FALSE, nullptr);
    list.ClearRenderTargetView(target, occlusion_background, 0, nullptr);
    list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
    list.SetGraphicsRootDescriptorTable(3, srvs_.gpu(static_cast<unsigned>(Output::Normals)));
    XMFLOAT4X4 matrix;
    XMStoreFloat4x4(&matrix, projection);
    const float parameters[pass_constant_count] = {matrix._11, matrix._22, matrix._33, matrix._43,
                                                  options.ao_radius, options.ao_intensity};
    list.SetGraphicsRoot32BitConstants(2, static_cast<UINT>(std::size(parameters)), parameters, 0);
    list.SetPipelineState(occlusion_pipeline_.Get());
    list.DrawInstanced(3, 1, 0, 0);
    Device::transition(list, *occlusion_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_lighting(ID3D12GraphicsCommandList &list, bool ambient_occlusion) {
    Device::transition(list, *lighting_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto target = rtvs_.cpu(1);
    const auto depth = dsvs_.cpu(2);
    list.OMSetRenderTargets(1, &target, FALSE, &depth);
    list.ClearRenderTargetView(target, light_background, 0, nullptr);
    list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(static_cast<unsigned>(Output::Visibility)));
    list.SetGraphicsRootDescriptorTable(3, srvs_.gpu(static_cast<unsigned>(Output::Occlusion)));
    const std::uint32_t options[pass_constant_count] = {ambient_occlusion ? 1U : 0U};
    list.SetGraphicsRoot32BitConstants(2, static_cast<UINT>(std::size(options)), options, 0);
    list.SetPipelineState(lighting_pipeline_.Get());
    draw_geometry(list);
    Device::transition(list, *lighting_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_reflections(ID3D12GraphicsCommandList &list, const XMMATRIX &view_projection) {
    Device::transition(list, *reflections_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto target = rtvs_.cpu(5);
    list.OMSetRenderTargets(1, &target, FALSE, nullptr);
    list.ClearRenderTargetView(target, empty_background, 0, nullptr);
    list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
    list.SetGraphicsRootDescriptorTable(3, srvs_.gpu(static_cast<unsigned>(Output::Normals)));
    list.SetGraphicsRootDescriptorTable(4, srvs_.gpu(static_cast<unsigned>(Output::Lighting)));
    XMFLOAT4X4 inverse_view_projection;
    XMStoreFloat4x4(&inverse_view_projection, XMMatrixInverse(nullptr, view_projection));
    list.SetGraphicsRoot32BitConstants(2, pass_constant_count, &inverse_view_projection, 0);
    list.SetPipelineState(reflections_pipeline_.Get());
    list.DrawInstanced(3, 1, 0, 0);
    Device::transition(list, *reflections_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_preview(ID3D12GraphicsCommandList &list, FrameOptions options, const Bounds *selection) {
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
    list.SetGraphicsRootDescriptorTable(1, srvs_.gpu(index));
    list.SetGraphicsRootDescriptorTable(3, srvs_.gpu(static_cast<unsigned>(Output::Reflections)));
    const PreviewConstants constants{outputs[index].preview_mode, options.exposure_ev,
        output == Output::Lighting && options.screen_reflections ? 1U : 0U, Camera::near_clip, Camera::far_clip,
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

} // namespace tajs::renderer
