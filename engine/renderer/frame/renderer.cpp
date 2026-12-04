#include "engine/renderer/frame/renderer.h"

#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/geometry/indexed_mesh.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using Microsoft::WRL::ComPtr;
using graphics::check;
using graphics::load_shader;
using graphics::Device;

constexpr unsigned shadow_size = 2048;
constexpr DXGI_FORMAT depth_format = DXGI_FORMAT_D32_FLOAT;
constexpr DXGI_FORMAT visibility_format = DXGI_FORMAT_R8_UNORM;
constexpr unsigned camera_depth_srv = 4;
constexpr auto sampled_depth = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

constexpr float light_background[] = {0.37f, 0.49f, 0.60f, 1};
constexpr float visibility_background[] = {0.12f, 0, 0, 1};
constexpr float occlusion_background[] = {1, 0, 0, 1};
constexpr float preview_background[] = {0.06f, 0.07f, 0.08f, 1};

struct FrameConstants {
    XMFLOAT4X4 view_projection;
    XMFLOAT4X4 light_view_projection;
    XMFLOAT4 direction_to_light;
};

constexpr unsigned frame_constant_count = sizeof(FrameConstants) / sizeof(std::uint32_t);
static_assert(frame_constant_count == 36);

constexpr D3D12_INPUT_ELEMENT_DESC vertex_layout[] = {
    {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, color), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}
};

ComPtr<ID3D12DescriptorHeap> descriptor_heap(ID3D12Device &device, D3D12_DESCRIPTOR_HEAP_TYPE type,
                                              unsigned size, D3D12_DESCRIPTOR_HEAP_FLAGS flags) {
    const D3D12_DESCRIPTOR_HEAP_DESC desc{.Type = type, .NumDescriptors = size, .Flags = flags};
    ComPtr<ID3D12DescriptorHeap> heap;
    check(device.CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)), "Create frame descriptor heap");
    return heap;
}

D3D12_SHADER_BYTECODE bytecode(const std::vector<std::byte> &shader) {
    return {shader.data(), shader.size()};
}

ComPtr<ID3D12Resource> texture(ID3D12Device &device, unsigned width, unsigned height, DXGI_FORMAT format,
                              D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initial_state,
                              const D3D12_CLEAR_VALUE &clear, const wchar_t *name) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    const D3D12_RESOURCE_DESC desc{
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = format, .SampleDesc = {1, 0}, .Flags = flags
    };
    ComPtr<ID3D12Resource> result;
    check(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initial_state, &clear,
                                         IID_PPV_ARGS(&result)), "Create pass texture");
    result->SetName(name);
    return result;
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

Renderer::Renderer(Device &graphics, const std::filesystem::path &assets) : graphics_(graphics) {
    auto &device = graphics_.native();
    rtvs_ = descriptor_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 4, D3D12_DESCRIPTOR_HEAP_FLAG_NONE);
    dsvs_ = descriptor_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_NONE);
    srvs_ = descriptor_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 5,
                            D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
    make_shadow_map();
    make_pipelines(assets);
}

void Renderer::make_pipelines(const std::filesystem::path &assets) {
    auto &device = graphics_.native();
    const D3D12_DESCRIPTOR_RANGE input{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    const D3D12_DESCRIPTOR_RANGE occlusion_input{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, 0};
    D3D12_ROOT_PARAMETER parameters[4]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants = {0, 0, frame_constant_count};
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable = {1, &input};
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[2].Constants = {1, 0, 8};
    parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[3].DescriptorTable = {1, &occlusion_input};
    parameters[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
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
    const D3D12_ROOT_SIGNATURE_DESC signature{4, parameters, 1, &sampler,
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
    desc.RTVFormats[0] = visibility_format;
    for (unsigned index = 0; index < techniques.size(); ++index) {
        const auto shader = load_shader(assets / techniques[index].shader_file);
        desc.PS = bytecode(shader);
        check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&visibility_pipelines_[index])),
              "Create visibility pipeline");
    }

    desc.PS = bytecode(lighting_ps);
    desc.RTVFormats[0] = Device::color_format;
    desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&lighting_pipeline_)), "Create lighting pipeline");

    desc.VS = bytecode(preview_vs);
    desc.PS = bytecode(preview_ps);
    desc.InputLayout = {};
    desc.DepthStencilState.DepthEnable = FALSE;
    desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&preview_pipeline_)), "Create preview pipeline");
    desc.PS = bytecode(occlusion_ps);
    desc.RTVFormats[0] = visibility_format;
    check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&occlusion_pipeline_)), "Create ambient occlusion pipeline");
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
    shadow_ = texture(device, shadow_size, shadow_size, DXGI_FORMAT_R32_TYPELESS,
                      D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                      clear, L"Shadow depth / Shadow map");
    const D3D12_DEPTH_STENCIL_VIEW_DESC view{.Format = depth_format, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D};
    device.CreateDepthStencilView(shadow_.Get(), &view, dsv(0));
    shader_view(device, *shadow_.Get(), DXGI_FORMAT_R32_FLOAT, srvs_->GetCPUDescriptorHandleForHeapStart());
}

void Renderer::set_scene(const Scene &scene) {
    const auto mesh = index_mesh(scene.vertices);
    if (mesh.vertices.empty()) {
        vertices_.Reset();
        indices_.Reset();
    } else {
        vertices_ = graphics_.upload(std::as_bytes(std::span(mesh.vertices)));
        indices_ = graphics_.upload(std::as_bytes(std::span(mesh.indices)));
    }
    vertex_count_ = static_cast<unsigned>(mesh.vertices.size());
    index_count_ = static_cast<unsigned>(mesh.indices.size());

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
}

void Renderer::resize(unsigned width, unsigned height) {
    if (width == 0 || height == 0 || (width == width_ && height == height_)) {
        return;
    }
    graphics_.resize_swap_chain(width, height);
    auto &device = graphics_.native();
    D3D12_CLEAR_VALUE depth_clear{.Format = depth_format};
    depth_clear.DepthStencil = {1, 0};
    view_depth_ = texture(device, width, height, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                          D3D12_RESOURCE_STATE_DEPTH_WRITE, depth_clear, L"Camera depth");
    visibility_ = texture(device, width, height, visibility_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                          D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                          color_clear(visibility_format, visibility_background), L"Light visibility / Visibility mask");
    lighting_ = texture(device, width, height, Device::color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                        color_clear(Device::color_format, light_background), L"Final lighting / Color");
    preview_ = texture(device, width, height, Device::color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_COPY_SOURCE,
                       color_clear(Device::color_format, preview_background), L"Pass preview");
    occlusion_ = texture(device, width, height, visibility_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                         color_clear(visibility_format, occlusion_background), L"Ambient occlusion / Visibility");
    D3D12_DEPTH_STENCIL_VIEW_DESC depth_view{.Format = depth_format, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D};
    device.CreateDepthStencilView(view_depth_.Get(), &depth_view, dsv(1));
    depth_view.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
    device.CreateDepthStencilView(view_depth_.Get(), &depth_view, dsv(2));
    device.CreateRenderTargetView(visibility_.Get(), nullptr, rtv(0));
    device.CreateRenderTargetView(lighting_.Get(), nullptr, rtv(1));
    device.CreateRenderTargetView(preview_.Get(), nullptr, rtv(2));
    device.CreateRenderTargetView(occlusion_.Get(), nullptr, rtv(3));
    auto shader_handle = srvs_->GetCPUDescriptorHandleForHeapStart();
    const auto increment = device.GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    shader_handle.ptr += increment;
    shader_view(device, *visibility_.Get(), visibility_format, shader_handle);
    shader_handle.ptr += increment;
    shader_view(device, *lighting_.Get(), Device::color_format, shader_handle);
    shader_handle.ptr += increment;
    shader_view(device, *occlusion_.Get(), visibility_format, shader_handle);
    shader_handle.ptr += increment;
    shader_view(device, *view_depth_.Get(), DXGI_FORMAT_R32_FLOAT, shader_handle);
    width_ = width;
    height_ = height;
}

void Renderer::draw(const Camera &camera, FrameOptions options, const Bounds *selection) {
    auto &list = graphics_.begin();
    const auto projection = Camera::projection(static_cast<float>(width_) / height_);
    FrameConstants frame{};
    XMStoreFloat4x4(&frame.view_projection, camera.view() * projection);
    frame.light_view_projection = light_view_projection_;
    frame.direction_to_light = direction_to_light_;

    ID3D12DescriptorHeap *heaps[] = {srvs_.Get()};
    list.SetDescriptorHeaps(1, heaps);
    list.SetGraphicsRootSignature(root_.Get());
    list.SetGraphicsRoot32BitConstants(0, frame_constant_count, &frame, 0);
    list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (vertices_) {
        const D3D12_VERTEX_BUFFER_VIEW vertex_view{vertices_->GetGPUVirtualAddress(),
                                                  vertex_count_ * static_cast<UINT>(sizeof(Vertex)), sizeof(Vertex)};
        list.IASetVertexBuffers(0, 1, &vertex_view);
        const D3D12_INDEX_BUFFER_VIEW index_view{indices_->GetGPUVirtualAddress(),
                                               index_count_ * static_cast<UINT>(sizeof(std::uint32_t)),
                                               DXGI_FORMAT_R32_UINT};
        list.IASetIndexBuffer(&index_view);
    }

    draw_shadow_map(list);
    draw_visibility(list, options.technique);
    if (options.ambient_occlusion || options.output == Output::Occlusion) {
        draw_occlusion(list, projection);
    }
    draw_lighting(list, options.ambient_occlusion);
    draw_preview(list, options.output, selection);
    graphics_.copy_to_back_buffer(*preview_.Get());
    graphics_.submit(true);
}

void Renderer::draw_shadow_map(ID3D12GraphicsCommandList &list) {
    Device::transition(list, *shadow_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_DEPTH_WRITE);
    viewport(list, shadow_size, shadow_size);
    const auto depth = dsv(0);
    list.OMSetRenderTargets(0, nullptr, FALSE, &depth);
    list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
    list.SetPipelineState(shadow_pipeline_.Get());
    if (index_count_) {
        list.DrawIndexedInstanced(index_count_, 1, 0, 0, 0);
    }
    Device::transition(list, *shadow_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_visibility(ID3D12GraphicsCommandList &list, Technique technique) {
    Device::transition(list, *visibility_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    viewport(list, width_, height_);
    const auto target = rtv(0);
    const auto depth = dsv(1);
    list.OMSetRenderTargets(1, &target, FALSE, &depth);
    list.ClearRenderTargetView(target, visibility_background, 0, nullptr);
    list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
    list.SetGraphicsRootDescriptorTable(1, srv(static_cast<unsigned>(Output::ShadowMap)));
    list.SetPipelineState(visibility_pipelines_[static_cast<unsigned>(technique)].Get());
    if (index_count_) {
        list.DrawIndexedInstanced(index_count_, 1, 0, 0, 0);
    }
    Device::transition(list, *visibility_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Device::transition(list, *view_depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, sampled_depth);
}

void Renderer::draw_occlusion(ID3D12GraphicsCommandList &list, const XMMATRIX &projection) {
    Device::transition(list, *occlusion_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto target = rtv(3);
    list.OMSetRenderTargets(1, &target, FALSE, nullptr);
    list.ClearRenderTargetView(target, occlusion_background, 0, nullptr);
    list.SetGraphicsRootDescriptorTable(1, srv(camera_depth_srv));
    XMFLOAT4X4 matrix;
    XMStoreFloat4x4(&matrix, projection);
    const float parameters[8] = {matrix._11, matrix._22, matrix._33, matrix._43};
    list.SetGraphicsRoot32BitConstants(2, static_cast<UINT>(std::size(parameters)), parameters, 0);
    list.SetPipelineState(occlusion_pipeline_.Get());
    list.DrawInstanced(3, 1, 0, 0);
    Device::transition(list, *occlusion_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_lighting(ID3D12GraphicsCommandList &list, bool ambient_occlusion) {
    Device::transition(list, *lighting_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto target = rtv(1);
    const auto depth = dsv(2);
    list.OMSetRenderTargets(1, &target, FALSE, &depth);
    list.ClearRenderTargetView(target, light_background, 0, nullptr);
    list.SetGraphicsRootDescriptorTable(1, srv(static_cast<unsigned>(Output::Visibility)));
    list.SetGraphicsRootDescriptorTable(3, srv(static_cast<unsigned>(Output::Occlusion)));
    const std::uint32_t options[8] = {ambient_occlusion ? 1U : 0U};
    list.SetGraphicsRoot32BitConstants(2, static_cast<UINT>(std::size(options)), options, 0);
    list.SetPipelineState(lighting_pipeline_.Get());
    if (index_count_) {
        list.DrawIndexedInstanced(index_count_, 1, 0, 0, 0);
    }
    Device::transition(list, *lighting_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Device::transition(list, *view_depth_.Get(), sampled_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
}

void Renderer::draw_preview(ID3D12GraphicsCommandList &list, Output output, const Bounds *selection) {
    Device::transition(list, *preview_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto target = rtv(2);
    list.OMSetRenderTargets(1, &target, FALSE, nullptr);
    list.ClearRenderTargetView(target, preview_background, 0, nullptr);
    if (output == Output::ShadowMap) {
        const unsigned side = std::min(width_, height_);
        viewport(list, side, side, (width_ - side) / 2, (height_ - side) / 2);
    }
    const auto index = static_cast<unsigned>(output);
    list.SetPipelineState(preview_pipeline_.Get());
    list.SetGraphicsRootDescriptorTable(1, srv(index));
    const std::uint32_t preview_constants[8] = {outputs[index].preview_mode};
    list.SetGraphicsRoot32BitConstants(2, static_cast<UINT>(std::size(preview_constants)), preview_constants, 0);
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

D3D12_CPU_DESCRIPTOR_HANDLE Renderer::rtv(unsigned slot) const {
    auto handle = rtvs_->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += slot * graphics_.native().GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE Renderer::dsv(unsigned slot) const {
    auto handle = dsvs_->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += slot * graphics_.native().GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE Renderer::srv(unsigned slot) const {
    auto handle = srvs_->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += slot * graphics_.native().GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return handle;
}

} // namespace tajs::renderer
