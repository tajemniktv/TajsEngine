#include "engine/ui/d3d12_compositor.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/ui/glyph_atlas.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::ui
    {
    using graphics::check;
    using Microsoft::WRL::ComPtr;

    namespace
        {
        constexpr unsigned      descriptors_per_frame = 512;
        constexpr std::uint32_t image_mode            = 1;
        constexpr std::uint32_t glyph_mode            = 2;
        constexpr std::uint32_t rounded_mode          = 4;

        struct Vertex
            {
            float         x, y, u, v;
            Color         color;
            std::uint32_t mode;
            float         half_width, half_height, radius;
            Color         stroke;
            float         corner_x, corner_y;
            };

        struct Batch
            {
            D3D12_RECT clip;
            unsigned   descriptor;
            unsigned   first, count;
            };

        bool same_rect(D3D12_RECT lhs, D3D12_RECT rhs)
            {
            return lhs . left == rhs . left && lhs . top == rhs . top && lhs . right == rhs . right && lhs . bottom == rhs . bottom;
            }

        D3D12_RECT scissors(Rect area, float scale, unsigned const width, unsigned const height)
            {
            auto const edge = [scale](float const value, unsigned const limit, bool const trailing)
                {
                float const pixel = value * scale;
                return static_cast <LONG>(std::clamp(trailing ? std::ceil(pixel) : std::floor(pixel), 0.0F, static_cast <float>(limit)));
                };
            return {
                    .left = edge(area . x, width, false),
                    .top = edge(area . y, height, false),
                    .right = edge(area . x + area . width, width, true),
                    .bottom = edge(area . y + area . height, height, true)
                    };
            }

        Rect intersection(Rect lhs, Rect rhs)
            {
            auto const x = std::max(lhs . x, rhs . x);
            auto const y = std::max(lhs . y, rhs . y);
            return {
                    .x = x,
                    .y = y,
                    .width = std::max(0.0F, std::min(lhs . x + lhs . width, rhs . x + rhs . width) - x),
                    .height = std::max(0.0F, std::min(lhs . y + lhs . height, rhs . y + rhs . height) - y)
                    };
            }
        } // namespace

    struct D3D12Compositor::Impl
        {
        graphics::Device &            device;
        GlyphAtlas                    atlas;
        ComPtr <ID3D12RootSignature>  root;
        ComPtr <ID3D12PipelineState>  pipeline;
        ComPtr <ID3D12DescriptorHeap> descriptors;
        unsigned                      descriptor_size = 0U;

        struct GpuAtlas
            {
            ComPtr <ID3D12Resource> texture;
            unsigned                generation = 0U;
            };

        struct VertexUpload
            {
            ComPtr <ID3D12Resource> buffer;
            std::size_t             capacity = 0ULL;
            };

        std::array <VertexUpload, graphics::CommandQueue::slot_count>                            vertex_uploads;
        std::array <std::optional <graphics::GpuTimestamps>, graphics::CommandQueue::slot_count> timers;
        std::array <bool, graphics::CommandQueue::slot_count>                                    timer_submitted{};
        CompositionStats                                                                         totals;
        bool                                                                                     profiling = false;
        std::vector <GpuAtlas>                                                                   pages;
        std::vector <Vertex>                                                                     vertices;
        std::vector <Batch>                                                                      batches;
        std::vector <GlyphAtlas::GlyphQuad>                                                      quads;

        Impl(graphics::Device & gpu, std::filesystem::path const & shaders) : device(gpu)
            {
            auto &                       native = device . native();
            constexpr D3D12_DESCRIPTOR_RANGE range{
                    .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                    .NumDescriptors = 1U,
                    .BaseShaderRegister = 0U,
                    .RegisterSpace = 0U,
                    .OffsetInDescriptorsFromTableStart = 0U
                    };
            D3D12_ROOT_PARAMETER         parameter{};
            parameter . ParameterType    = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            parameter . DescriptorTable  = {.NumDescriptorRanges = 1U, .pDescriptorRanges = &range};
            parameter . ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_STATIC_SAMPLER_DESC sampler{};
            sampler . Filter           = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            sampler . AddressU         = sampler . AddressV = sampler . AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sampler . ComparisonFunc   = D3D12_COMPARISON_FUNC_ALWAYS;
            sampler . MaxAnisotropy    = 1U;
            sampler . MaxLOD           = D3D12_FLOAT32_MAX;
            sampler . ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_ROOT_SIGNATURE_DESC const signature{
                    .NumParameters = 1U,
                    .pParameters = &parameter,
                    .NumStaticSamplers = 1U,
                    .pStaticSamplers = &sampler,
                    .Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
                    };
            ComPtr <ID3DBlob> bytes;
            check(
                  D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, bytes . GetAddressOf(), nullptr),
                  "Serialize TajsUI root signature"
                 );
            check(
                  native . CreateRootSignature(0U, bytes -> GetBufferPointer(), bytes -> GetBufferSize(), IID_PPV_ARGS(&root)),
                  "Create TajsUI root signature"
                 );
            constexpr D3D12_INPUT_ELEMENT_DESC elements[]{
                    {
                    .SemanticName = "POSITION",
                    .SemanticIndex = 0U,
                    .Format = DXGI_FORMAT_R32G32_FLOAT,
                    .InputSlot = 0U,
                    .AlignedByteOffset = graphics::d3d_uint <offsetof(Vertex, x)>(),
                    .InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
                    .InstanceDataStepRate = 0U
                    },
                    {
                    .SemanticName = "TEXCOORD",
                    .SemanticIndex = 0U,
                    .Format = DXGI_FORMAT_R32G32_FLOAT,
                    .InputSlot = 0U,
                    .AlignedByteOffset = graphics::d3d_uint <offsetof(Vertex, u)>(),
                    .InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
                    .InstanceDataStepRate = 0U
                    },
                    {
                    .SemanticName = "COLOR",
                    .SemanticIndex = 0U,
                    .Format = DXGI_FORMAT_R32G32B32A32_FLOAT,
                    .InputSlot = 0U,
                    .AlignedByteOffset = graphics::d3d_uint <offsetof(Vertex, color)>(),
                    .InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
                    .InstanceDataStepRate = 0U
                    },
                    {
                    .SemanticName = "TEXCOORD",
                    .SemanticIndex = 1U,
                    .Format = DXGI_FORMAT_R32_UINT,
                    .InputSlot = 0U,
                    .AlignedByteOffset = graphics::d3d_uint <offsetof(Vertex, mode)>(),
                    .InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
                    .InstanceDataStepRate = 0U
                    },
                    {
                    .SemanticName = "TEXCOORD",
                    .SemanticIndex = 2U,
                    .Format = DXGI_FORMAT_R32G32B32_FLOAT,
                    .InputSlot = 0U,
                    .AlignedByteOffset = graphics::d3d_uint <offsetof(Vertex, half_width)>(),
                    .InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
                    .InstanceDataStepRate = 0U
                    },
                    {
                    .SemanticName = "COLOR",
                    .SemanticIndex = 1U,
                    .Format = DXGI_FORMAT_R32G32B32A32_FLOAT,
                    .InputSlot = 0U,
                    .AlignedByteOffset = graphics::d3d_uint <offsetof(Vertex, stroke)>(),
                    .InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
                    .InstanceDataStepRate = 0U
                    },
                    {
                    .SemanticName = "TEXCOORD",
                    .SemanticIndex = 3U,
                    .Format = DXGI_FORMAT_R32G32_FLOAT,
                    .InputSlot = 0U,
                    .AlignedByteOffset = graphics::d3d_uint <offsetof(Vertex, corner_x)>(),
                    .InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
                    .InstanceDataStepRate = 0U
                    }
                    };
            auto const                         vs = graphics::load_shader(shaders / L"UiCompositeVertex.dxil");
            auto const                         ps = graphics::load_shader(shaders / L"UiCompositePixel.dxil");
            D3D12_GRAPHICS_PIPELINE_STATE_DESC state{};
            state . pRootSignature                    = root . Get();
            state . VS                                = {.pShaderBytecode = vs . data(), .BytecodeLength = vs . size()};
            state . PS                                = {.pShaderBytecode = ps . data(), .BytecodeLength = ps . size()};
            state . InputLayout                       = {.pInputElementDescs = elements, .NumElements = static_cast <UINT>(std::size(elements))};
            state . SampleMask                        = UINT_MAX;
            state . RasterizerState . FillMode        = D3D12_FILL_MODE_SOLID;
            state . RasterizerState . CullMode        = D3D12_CULL_MODE_NONE;
            state . RasterizerState . DepthClipEnable = TRUE;
            state . DepthStencilState . DepthFunc     = D3D12_COMPARISON_FUNC_ALWAYS;
            state . PrimitiveTopologyType             = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            state . NumRenderTargets                  = 1U;
            state . RTVFormats[0]                     = graphics::Device::color_format;
            state . SampleDesc . Count                = 1U;
            auto & blend                              = state . BlendState . RenderTarget[0];
            blend . BlendEnable                       = TRUE;
            blend . SrcBlend                          = D3D12_BLEND_SRC_ALPHA;
            blend . DestBlend                         = D3D12_BLEND_INV_SRC_ALPHA;
            blend . BlendOp                           = D3D12_BLEND_OP_ADD;
            blend . SrcBlendAlpha                     = D3D12_BLEND_ONE;
            blend . DestBlendAlpha                    = D3D12_BLEND_INV_SRC_ALPHA;
            blend . BlendOpAlpha                      = D3D12_BLEND_OP_ADD;
            blend . LogicOp                           = D3D12_LOGIC_OP_NOOP;
            blend . RenderTargetWriteMask             = UINT8{D3D12_COLOR_WRITE_ENABLE_ALL};
            check(native . CreateGraphicsPipelineState(&state, IID_PPV_ARGS(&pipeline)), "Create TajsUI composition pipeline");
            constexpr D3D12_DESCRIPTOR_HEAP_DESC heap{
                    .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                    .NumDescriptors = descriptors_per_frame * graphics::CommandQueue::slot_count,
                    .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                    .NodeMask = 0U
                    };
            check(native . CreateDescriptorHeap(&heap, IID_PPV_ARGS(&descriptors)), "Create TajsUI descriptor heap");
            descriptor_size = native . GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            }

        void emit(
                Rect          dest,
                Rect          uv,
                Color         color,
                std::uint32_t mode,
                unsigned      descriptor,
                D3D12_RECT    clip,
                float         x_scale,
                float         y_scale,
                float         radius = 0.0F,
                Color         stroke = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F}
                )
            {
            if (dest . width <= 0.0F || dest . height <= 0.0F || clip . left >= clip . right || clip . top >= clip . bottom)
                {
                return;
                }
            float const l      = dest . x * x_scale - 1.0F;
            float const t      = 1.0F - dest . y * y_scale;
            float const r      = l + dest . width * x_scale;
            float const b      = t - dest . height * y_scale;
            if (!std::isfinite(l) || !std::isfinite(t) || !std::isfinite(r) || !std::isfinite(b))
                {
                return;
                }
            if (constexpr auto maximum_vertices = std::numeric_limits <UINT>::max() / sizeof(Vertex); vertices . size() > maximum_vertices - 6U)
                {
                throw std::length_error("TajsUI vertex buffer exceeds the D3D12 size limit.");
                }
            auto const  first  = static_cast <unsigned>(vertices . size());
            float const uv_right  = uv . x + uv . width;
            float const uv_bottom = uv . y + uv . height;
            auto const  vertex = [&](float const x, float const y, float u, float v, float const corner_x, float const corner_y)
                {
                return Vertex{
                        .x = x,
                        .y = y,
                        .u = u,
                        .v = v,
                        .color = color,
                        .mode = mode,
                        .half_width = dest . width * .5F,
                        .half_height = dest . height * .5F,
                        .radius = radius,
                        .stroke = stroke,
                        .corner_x = corner_x,
                        .corner_y = corner_y
                        };
                };
            auto const tl = vertex(l, t, uv . x, uv . y, -1.0F, -1.0F);
            auto const tr = vertex(r, t, uv_right, uv . y, 1.0F, -1.0F);
            auto const bl = vertex(l, b, uv . x, uv_bottom, -1.0F, 1.0F);
            auto const br = vertex(r, b, uv_right, uv_bottom, 1.0F, 1.0F);
            vertices . insert(vertices . end(), {tl, tr, br, tl, br, bl});
            if (!batches . empty() && batches . back() . descriptor == descriptor && same_rect(batches . back() . clip, clip))
                {
                batches . back() . count += 6U;
                }
            else
                {
                batches . push_back({.clip = clip, .descriptor = descriptor, .first = first, .count = 6U});
                }
            }

        std::vector <ComPtr <ID3D12Resource>> upload_atlas(ID3D12GraphicsCommandList & commands)
            {
            auto const cpu_pages = atlas . pages();
            pages . resize(cpu_pages . size());
            std::vector <ComPtr <ID3D12Resource>> uploads;
            for (std::size_t i = 0ULL; i < pages . size(); ++i)
                {
                auto &       gpu = pages[i];
                auto const & cpu = cpu_pages[i];
                if (gpu . generation == cpu . generation)
                    {
                    continue;
                    }
                if (!gpu . texture)
                    {
                    gpu . texture = graphics::create_texture_2d(
                                                                device . native(),
                                                                GlyphAtlas::side,
                                                                GlyphAtlas::side,
                                                                DXGI_FORMAT_R8_UNORM,
                                                                D3D12_RESOURCE_FLAG_NONE,
                                                                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                                nullptr,
                                                                L"TajsUI glyph atlas"
                                                               );
                    }
                // Include previously used rows because the current row can gain glyphs
                // without changing the occupied height of the page.
                auto const                  row_count = cpu . bottom;
                auto const                  data      = std::as_bytes(std::span(cpu . coverage) . first(row_count * GlyphAtlas::side));
                auto                        upload    = device . upload(data);
                D3D12_TEXTURE_COPY_LOCATION source{};
                source . pResource                   = upload . Get();
                source . Type                        = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                source . PlacedFootprint . Footprint = {
                        .Format = DXGI_FORMAT_R8_UNORM,
                        .Width = GlyphAtlas::side,
                        .Height = row_count,
                        .Depth = 1U,
                        .RowPitch = GlyphAtlas::side
                        };
                D3D12_TEXTURE_COPY_LOCATION target{};
                target . pResource = gpu . texture . Get();
                target . Type      = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                graphics::Device::transition(
                                             commands,
                                             *gpu . texture . Get(),
                                             D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                             D3D12_RESOURCE_STATE_COPY_DEST
                                            );
                commands . CopyTextureRegion(&target, 0U, 0U, 0U, &source, nullptr);
                graphics::Device::transition(
                                             commands,
                                             *gpu . texture . Get(),
                                             D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
                                            );
                gpu . generation = cpu . generation;
                uploads . push_back(std::move(upload));
                }
            return uploads;
            }

        void record(
                ID3D12GraphicsCommandList &    commands,
                D3D12_CPU_DESCRIPTOR_HANDLE    dest,
                unsigned const                 width,
                unsigned const                 height,
                float const                    scale,
                DrawList const &               list,
                std::span <ImageBinding const> images
                )
            {
            if (width == 0U || height == 0U || !std::isfinite(scale) || scale <= 0.0F)
                {
                return;
                }
            if (width > graphics::max_texture_2d_extent || height > graphics::max_texture_2d_extent)
                {
                throw std::invalid_argument("TajsUI destination exceeds the D3D12 texture size limit.");
                }
            auto const begin = std::chrono::steady_clock::now();
            auto const slot  = device . command_slot();
            auto &     timer = timers[slot];
            if (profiling && !timer)
                {
                timer . emplace(device, 1);
                }
            if (timer && timer_submitted[slot])
                {
                std::array < double, 1 > elapsed{};
                std::array < bool, 1 > available{};
                timer -> read(elapsed, available);
                if (available . front())
                    {
                    ++totals . gpu_samples;
                    totals . gpu_ms += elapsed . front();
                    }
                }
            if (timer)
                {
                timer -> stamp(commands, 0U);
                }
            constexpr float clear[]{0.10F, 0.10F, 0.157F, 1.0F};
            commands . ClearRenderTargetView(dest, clear, 0U, nullptr);
            vertices . clear();
            batches . clear();
            auto const x_scale = 2.0F * scale / static_cast <float>(width);
            auto const y_scale = 2.0F * scale / static_cast <float>(height);
            if (images . size() >= descriptors_per_frame)
                {
                throw std::length_error("Too many TajsUI images in a frame.");
                }
            for (auto const & draw : list . commands())
                {
                if (draw . type == DrawType::Text)
                    {
                    auto const clip = scissors(intersection(draw . clip, draw . bounds), scale, width, height);
                    if (clip . left >= clip . right || clip . top >= clip . bottom)
                        {
                        continue;
                        }
                    atlas . shape(draw, scale, quads);
                    for (auto const & quad : quads)
                        {
                        emit(
                             quad . bounds,
                             quad . uv,
                             draw . color,
                             glyph_mode,
                             1U + static_cast <unsigned>(images . size()) + quad . page,
                             clip,
                             x_scale,
                             y_scale
                            );
                        }
                    }
                else if (draw . type == DrawType::Image)
                    {
                    if (auto const binding = std::ranges::find(images, draw . texture, &ImageBinding::id);
                        binding != images . end() && binding -> resource != nullptr)
                        {
                        auto const mode = binding -> format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? 3U : image_mode;
                        // Keep sampled subrect UVs independent of the rectangle's corner shape.
                        emit(
                             draw . bounds,
                             draw . uv,
                             draw . color,
                             mode,
                             1U + static_cast <unsigned>(binding - images . begin()),
                             scissors(draw . clip, scale, width, height),
                             x_scale,
                             y_scale,
                             draw . radius
                            );
                        }
                    }
                else
                    {
                    emit(
                         draw . bounds,
                         {.x = 0.0F, .y = 0.0F, .width = 1.0F, .height = 1.0F},
                         draw . color,
                         draw . radius > 0.0F || draw . stroke . a > 0.0F ? rounded_mode : 0U,
                         0U,
                         scissors(draw . clip, scale, width, height),
                         x_scale,
                         y_scale,
                         draw . radius,
                         draw . stroke
                        );
                    }
                }
            if (vertices . empty())
                {
                if (timer)
                    {
                    finish_stats(commands, *timer, slot, begin);
                    }
                return;
                }
            if (1ULL + images . size() + atlas . pages() . size() > descriptors_per_frame)
                {
                throw std::length_error("TajsUI descriptor capacity exceeded.");
                }
            auto const uploads       = upload_atlas(commands);
            auto const data          = std::as_bytes(std::span(vertices));
            auto &     vertex_upload = vertex_uploads[slot];
            if (vertex_upload . capacity < data . size())
                {
                auto const capacity    = std::bit_ceil(std::max <std::size_t>(64 * 1024, data . size()));
                vertex_upload . buffer = graphics::create_buffer(
                                                                 device . native(),
                                                                 capacity,
                                                                 D3D12_HEAP_TYPE_UPLOAD,
                                                                 D3D12_RESOURCE_STATE_GENERIC_READ,
                                                                 L"TajsUI vertices"
                                                                );
                vertex_upload . capacity = capacity;
                }
            constexpr D3D12_RANGE read_range{.Begin = 0ULL, .End = 0ULL};
            void *            mapped = nullptr;
            check(vertex_upload . buffer -> Map(0U, &read_range, &mapped), "Map TajsUI vertices");
            static_cast <void>(std::ranges::copy(data, static_cast <std::byte *>(mapped)));
            D3D12_RANGE const write_range{.Begin = 0ULL, .End = data . size()};
            vertex_upload . buffer -> Unmap(0U, &write_range);
            auto const base       = slot * descriptors_per_frame;
            auto const cpu        = descriptors -> GetCPUDescriptorHandleForHeapStart();
            auto const gpu        = descriptors -> GetGPUDescriptorHandleForHeapStart();
            auto const descriptor = [&](unsigned const index, ID3D12Resource * resource, DXGI_FORMAT format)
                {
                D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
                srv . Format                  = format;
                srv . ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
                srv . Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                srv . Texture2D . MipLevels   = 1U;
                device . native() . CreateShaderResourceView(resource, &srv, {cpu . ptr + (base + index) * static_cast <SIZE_T>(descriptor_size)});
                };
            std::vector <ID3D12Resource *> keep{vertex_upload . buffer . Get()};
            for (auto & upload : uploads)
                {
                keep . push_back(upload . Get());
                }
            descriptor(0U, nullptr, DXGI_FORMAT_R8G8B8A8_UNORM);
            unsigned index = 1U;
            for (auto const & image : images)
                {
                descriptor(index++, image . resource, image . format);
                if (image . resource)
                    {
                    keep . push_back(image . resource);
                    }
                }
            for (auto const & page : pages)
                {
                descriptor(index++, page . texture . Get(), DXGI_FORMAT_R8_UNORM);
                }
            device . retain_upload_targets(keep);

            D3D12_VIEWPORT const           viewport{
                    .TopLeftX = 0.0F,
                    .TopLeftY = 0.0F,
                    .Width = static_cast <float>(width),
                    .Height = static_cast <float>(height),
                    .MinDepth = 0.0F,
                    .MaxDepth = 1.0F
                    };
            D3D12_VERTEX_BUFFER_VIEW const buffer{
                    .BufferLocation = vertex_upload . buffer -> GetGPUVirtualAddress(),
                    .SizeInBytes = static_cast <UINT>(data . size()),
                    .StrideInBytes = graphics::d3d_uint <sizeof(Vertex)>()
                    };
            ID3D12DescriptorHeap * heap = descriptors . Get();
            commands . SetDescriptorHeaps(1U, &heap);
            commands . SetGraphicsRootSignature(root . Get());
            commands . SetPipelineState(pipeline . Get());
            commands . OMSetRenderTargets(1U, &dest, FALSE, nullptr);
            commands . RSSetViewports(1U, &viewport);
            commands . IASetVertexBuffers(0U, 1U, &buffer);
            commands . IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            for (auto const & batch : batches)
                {
                commands . RSSetScissorRects(1U, &batch . clip);
                commands . SetGraphicsRootDescriptorTable(0U, {gpu . ptr + (base + batch . descriptor) * static_cast <UINT64>(descriptor_size)});
                commands . DrawInstanced(batch . count, 1U, batch . first, 0U);
                }
            if (timer)
                {
                finish_stats(commands, *timer, slot, begin);
                }
            }

        void finish_stats(
                ID3D12GraphicsCommandList &           commands,
                graphics::GpuTimestamps &             timer,
                unsigned const                        slot,
                std::chrono::steady_clock::time_point begin
                )
            {
            timer . stamp(commands, 1U);
            timer . resolve(commands);
            timer_submitted[slot] = true;
            ++totals . frames;
            totals . cpu_ms      += std::chrono::duration <double, std::milli>(std::chrono::steady_clock::now() - begin) . count();
            totals . atlas_pages = atlas . pages() . size();
            totals . glyphs      = atlas . glyph_count();
            totals . batches     = batches . size();
            }
        };

    D3D12Compositor::D3D12Compositor(graphics::Device & device, std::filesystem::path const & shaders)
        : impl_(std::make_unique <Impl>(device, shaders)) {}

    D3D12Compositor::~D3D12Compositor()
        {
        auto & device = impl_ -> device;
        try
            {
            if (!device . submission_complete(device . last_submission()))
                {
                device . wait_idle();
                }
            }
        catch (...)
            {
            // Explicit shutdown reports graphics errors.
            }
        }

    void D3D12Compositor::record(
            ID3D12GraphicsCommandList &    commands,
            D3D12_CPU_DESCRIPTOR_HANDLE    destination,
            unsigned const                 width,
            unsigned const                 height,
            float const                    dpi_scale,
            DrawList const &               draw_list,
            std::span <ImageBinding const> images
            )
        {
        impl_ -> record(commands, destination, width, height, dpi_scale, draw_list, images);
        }

    CompositionStats D3D12Compositor::stats() const { return impl_ -> totals; }
    void             D3D12Compositor::enable_profiling() { impl_ -> profiling = true; }
    } // namespace tajs::ui
