#include "tests/support/graphics.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/memory/texture_upload.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/materials/material_textures.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace tajs;
using Microsoft::WRL::ComPtr;
using Color = std::array<double, 4U>;
using Vec2 = std::array<float, 2U>;
constexpr unsigned texture_count = renderer::MaterialTextures::slot_count;
constexpr unsigned alternate_slot = texture_count - 1U;

struct Probe {
    unsigned binding;
    unsigned operation;
    Vec2     uv, dx, dy;
};
static_assert(sizeof(Probe) == 32U);

struct Fixture {
    std::vector<renderer::GpuTextureBinding> bindings{{}};
    std::vector<Probe>                       probes;
    std::vector<core::TextureMip>            mips;
    std::vector<std::uint8_t>                bytes;
    std::vector<Color>                       normal_expectations;
};

Color texel(unsigned level, unsigned x, unsigned y) {
    constexpr std::array<std::array<Color, 2U>, 4U> colors{{{{{0, .2, 1, 1}, {1, 0, .25, 1}}},
                                                            {{{.7, .4, .2, 1}, {.1, .9, .1, 1}}},
                                                            {{{.9, .8, 0, 1}, {.2, .3, .8, 1}}},
                                                            {{{.4, .2, .6, 1}, {.4, .2, .6, 1}}}}};
    return colors.at(level).at((x + y) % 2U);
}

Fixture fixture() {
    Fixture result;
    for (unsigned level = 0U; level < 4U; ++level) {
        auto const size = 8U >> level;
        result.mips.push_back({size, size, size * 16U, size, result.bytes.size()});
        for (unsigned y = 0U; y < size; ++y) {
            for (unsigned x = 0U; x < size; ++x) {
                auto const            color = texel(level, x, y);
                std::array<float, 4U> pixel{};
                std::ranges::transform(color, pixel.begin(), [](double value) { return static_cast<float>(value); });
                auto const bytes = std::as_bytes(std::span(pixel));
                auto const offset = result.bytes.size();
                result.bytes.resize(offset + bytes.size());
                std::memcpy(result.bytes.data() + offset, bytes.data(), bytes.size());
            }
        }
    }
    // The second transform includes rotation, unequal scale, and translation.
    // The oracle addresses integer texels itself; it does not implement the
    // shader's "linear sample at a snapped center" technique.
    for (unsigned transformed = 0U; transformed < 2U; ++transformed) {
        for (unsigned sampler = 0U; sampler < 9U; ++sampler) {
            for (unsigned mip = 0U; mip < 3U; ++mip) {
                for (unsigned min = 0U; min < 2U; ++min) {
                    for (unsigned mag = 0U; mag < 2U; ++mag) {
                        renderer::GpuTextureBinding binding{
                            .texture = 0U, .sampler = sampler, .filtering = mag | (min << 1U) | (mip << 2U)};
                        binding.uv_row0 = transformed ? DirectX::XMFLOAT3{1.6F, -.45F, .17F} : DirectX::XMFLOAT3{1, 0, 0};
                        binding.uv_row1 = transformed ? DirectX::XMFLOAT3{1.2F, .6F, -.29F} : DirectX::XMFLOAT3{0, 1, 0};
                        auto const index = static_cast<unsigned>(result.bindings.size());
                        result.bindings.push_back(binding);
                        for (auto const uv : std::array<Vec2, 4U>{{{.36F, .62F}, {-.15F, 1.3F}, {1.2F, -.21F}, {.03F, .98F}}}) {
                            result.probes.push_back({index, 1U, uv, {}, {}});
                            for (float lod : {-2.F, -.1F, .25F, .75F, 1.25F, 2.75F, 4.F}) {
                                auto const step = std::exp2(lod) / 8.F;
                                result.probes.push_back({index, 0U, uv, {step, 0}, {0, step}});
                            }
                        }
                    }
                }
            }
        }
    }
    // Rays in one wave can select unrelated textures. Keep some lanes on
    // the same sampler and filter to isolate divergent resource indexing.
    for (unsigned filter : {0U, 1U}) {
        auto const first = static_cast<unsigned>(result.bindings.size());
        for (auto slot : {0U, alternate_slot}) {
            renderer::GpuTextureBinding binding{.texture = slot, .filtering = filter};
            binding.uv_row0 = {1, 0, 0};
            binding.uv_row1 = {0, 1, 0};
            result.bindings.push_back(binding);
        }
        for (unsigned lane = 0; lane < 128U; ++lane) {
            result.probes.push_back({first + lane % 2U, lane / 64U, {.19F, .57F}, {.1F, 0}, {0, .1F}});
        }
    }
    return result;
}

Fixture normal_fixture() {
    Fixture data;
    for (unsigned flags : {0U, 2U}) {
        renderer::GpuTextureBinding binding{.flags = flags};
        binding.uv_row0 = {1, 0, 0};
        binding.uv_row1 = {0, 1, 0};
        data.bindings.push_back(binding);
    }
    // Float storage isolates the sampler and decode from block/byte quantization.
    // The first pair reduces to its unnormalized mean. Author distinct
    // lower mips so accidental base-level sampling cannot pass.
    using Pixel = std::array<float, 4>;
    constexpr Pixel      a{.5F, .5F, 1, 1}, b{.9F, .5F, .8F, 1}, mean{.7F, .5F, .9F, 1};
    constexpr std::array row{
        a, b, Pixel{.5F, .9F, .8F, 1}, Pixel{.5F, .5F, 0, 1}, Pixel{1, 1, .5F, 1}, Pixel{0, .5F, .5F, 1}, Pixel{.5F, .5F, .5F, 1}, a};
    for (unsigned size : {8U, 4U, 2U, 1U}) {
        data.mips.push_back({size, size, size * 16U, size, data.bytes.size()});
        for (unsigned i = 0; i < size * size; ++i) {
            const auto& pixel = size == 8 ? row[i % size] : size == 4 ? mean : size == 2 ? b : a;
            auto        offset = data.bytes.size();
            data.bytes.resize(offset + sizeof(pixel));
            std::memcpy(data.bytes.data() + offset, pixel.data(), sizeof(pixel));
        }
    }
    const auto sample = [&](unsigned binding, unsigned mode, float u, float step, Color expected) {
        data.probes.push_back({binding, mode, {u, .5F}, {step, 0}, {0, step}});
        data.normal_expectations.push_back(expected);
    };
    // XYZ filters to (.4,0,.8). XY reconstructs the positive hemisphere
    // after filtering. Reconstructing per tap would give the XYZ answer.
    for (float step : {.0625F, .25F}) {
        const auto u = step < .125F ? .125F : .0625F;
        sample(1, 2, u, step, {1 / std::sqrt(5.), 0, 2 / std::sqrt(5.), 1});
        sample(2, 2, u, step, {.4, 0, std::sqrt(.84), 1});
    }
    for (unsigned binding : {1U, 2U}) {
        sample(binding, 2, .125F, .5F, {.8, 0, .6, 1});
        sample(binding, 2, .125F, 1.F, {0, 0, 1, 1});
    }
    sample(1, 2, 2.5F / 8, 0, {0, .8, .6, 1});
    sample(2, 3, 2.5F / 8, 0, {0, -.8, .6, 1});
    sample(2, 4, 1.5F / 8, 0, {2 / std::sqrt(13.), 0, 3 / std::sqrt(13.), 1});
    sample(1, 2, 3.5F / 8, 0, {0, 0, -1, 1});
    sample(2, 2, 3.5F / 8, 0, {0, 0, 1, 1});
    sample(2, 2, 4.5F / 8, 0, {std::sqrt(.5), std::sqrt(.5), 0, 1});
    sample(2, 2, 5.5F / 8, 0, {-1, 0, 0, 1});
    sample(1, 2, 6.5F / 8, 0, {0, 0, 1, 1});
    return data;
}

int address(int index, int size, unsigned mode) {
    if (mode == 1U) {
        return std::clamp(index, 0, size - 1);
    }
    auto const period = mode == 2U ? 2 * size : size;
    auto const wrapped = (index % period + period) % period;
    return mode == 2U && wrapped >= size ? period - 1 - wrapped : wrapped;
}

Color lerp(Color a, Color b, double weight) {
    for (unsigned i = 0U; i < a.size(); ++i) {
        a[i] += (b[i] - a[i]) * weight;
    }
    return a;
}

Color level_sample(unsigned level, Vec2 uv, unsigned sampler, bool nearest) {
    auto const size = 8 >> level;
    auto const at = [&](int x, int y) {
        return texel(level, static_cast<unsigned>(address(x, size, sampler / 3U)), static_cast<unsigned>(address(y, size, sampler % 3U)));
    };
    if (nearest) {
        return at(static_cast<int>(std::floor(uv[0] * size)), static_cast<int>(std::floor(uv[1] * size)));
    }
    auto const x = static_cast<double>(uv[0]) * size - .5;
    auto const y = static_cast<double>(uv[1]) * size - .5;
    auto const ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
    return lerp(lerp(at(ix, iy), at(ix + 1, iy), x - ix), lerp(at(ix, iy + 1), at(ix + 1, iy + 1), x - ix), y - iy);
}

Color expected(Probe const& probe, renderer::GpuTextureBinding const& binding) {
    if (binding.texture == alternate_slot)
        return {0, 1, 1, 0};
    auto const transform = [&](Vec2 v, bool position) -> Vec2 {
        return {binding.uv_row0.x * v[0] + binding.uv_row0.y * v[1] + (position ? binding.uv_row0.z : 0.F),
                binding.uv_row1.x * v[0] + binding.uv_row1.y * v[1] + (position ? binding.uv_row1.z : 0.F)};
    };
    auto const uv = transform(probe.uv, true);
    bool const nearest_mag = (binding.filtering & 1U) != 0U, nearest_min = (binding.filtering & 2U) != 0U;
    auto const mip = binding.filtering >> 2U;
    auto const dx = transform(probe.dx, false), dy = transform(probe.dy, false);
    auto const length = [](Vec2 value) { return std::hypot(value[0], value[1]) * 8.F; };
    auto const lod = std::log2(std::max(std::max(length(dx), length(dy)), 1e-10F));
    auto const magnification = probe.operation || lod <= (!nearest_mag && nearest_min && mip != 2U ? .5F : 0.F);
    if (magnification || mip == 2U) {
        return level_sample(0U, uv, binding.sampler, magnification ? nearest_mag : nearest_min);
    }
    auto const level = std::clamp(lod, 0.F, 3.F);
    if (mip == 1U) {
        return level_sample(static_cast<unsigned>(std::floor(level + .5F)), uv, binding.sampler, nearest_min);
    }
    auto const low = static_cast<unsigned>(std::floor(level));
    return lerp(level_sample(low, uv, binding.sampler, nearest_min), level_sample(std::min(low + 1U, 3U), uv, binding.sampler, nearest_min),
                level - low);
}

void verify(graphics::Device& device, std::filesystem::path const& assets, Fixture const& data) {
    auto const               label = "Bindless";
    auto const               shader = "TextureSampling.dxil";
    graphics::DescriptorHeap views(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, texture_count + 1U,
                                   D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, L"Sampler regression views");
    graphics::DescriptorHeap samplers(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 9U, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                                      L"Sampler regression address modes");
    constexpr std::array     alternate_mips{core::TextureMip{1U, 1U, 4U, 1U, 0U}};
    constexpr std::array<std::uint8_t, 4U> alternate{0, 255, 255, 0};
    std::array const                       requests{
        graphics::SampledTextureUpload{DXGI_FORMAT_R32G32B32A32_FLOAT, data.mips, data.bytes, L"Checker and authored mip colors"},
        graphics::SampledTextureUpload{DXGI_FORMAT_R8G8B8A8_UNORM, alternate_mips, alternate, L"Alternate material"}};
    auto textures = graphics::upload_sampled_textures(device, requests);
    for (unsigned index = 0U; index < texture_count; ++index) {
        textures[index == alternate_slot ? 1U : 0U].write_srv(device.native(), views.cpu(index));
    }
    constexpr std::array modes{D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_MIRROR};
    for (unsigned index = 0U; index < 9U; ++index) {
        D3D12_SAMPLER_DESC const sampler{.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
                                         .AddressU = modes[index / 3U],
                                         .AddressV = modes[index % 3U],
                                         .AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                                         .MipLODBias = 0,
                                         .MaxAnisotropy = 1,
                                         .ComparisonFunc = D3D12_COMPARISON_FUNC_NONE,
                                         .BorderColor = {},
                                         .MinLOD = 0,
                                         .MaxLOD = D3D12_FLOAT32_MAX};
        device.native().CreateSampler(&sampler, samplers.cpu(index));
    }
    auto bindings = device.upload(std::as_bytes(std::span(data.bindings)));
    auto probes = device.upload(std::as_bytes(std::span(data.probes)));
    // Both descriptor bases are zero. All other Frame constants are irrelevant
    // to the shared texture sampler; extra storage accommodates appended fields.
    std::array<std::byte, 1024U> zero_frame{};
    auto                         constants = device.upload(zero_frame);
    auto output = graphics::create_texture_2d(device.native(), static_cast<unsigned>(data.probes.size()), 1, DXGI_FORMAT_R32G32B32A32_FLOAT,
                                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                              L"Sampler regression results");
    D3D12_UNORDERED_ACCESS_VIEW_DESC output_view{.Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
    device.native().CreateUnorderedAccessView(output.Get(), nullptr, &output_view, views.cpu(texture_count));
    D3D12_DESCRIPTOR_RANGE const output_range{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 1, .BaseShaderRegister = 0};
    std::array<D3D12_ROOT_PARAMETER, 5U> parameters{
        {{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV, .Descriptor = {.ShaderRegister = 0}},
         {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV, .Descriptor = {.ShaderRegister = 144}},
         {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV, .Descriptor = {.ShaderRegister = 0, .RegisterSpace = 2}},
         {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1U, &output_range}},
         {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
          .Constants = {.ShaderRegister = 1U, .RegisterSpace = 0U, .Num32BitValues = 1U}}}};
    D3D12_ROOT_SIGNATURE_DESC root_description{.NumParameters = static_cast<unsigned>(parameters.size()),
                                               .pParameters = parameters.data(),
                                               .Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                                                        D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED};
    ComPtr<ID3DBlob>          serialized, error;
    graphics::check(D3D12SerializeRootSignature(&root_description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error),
                    "Serialize texture sampling root");
    ComPtr<ID3D12RootSignature> root;
    graphics::check(
        device.native().CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
        "Create texture sampling root");
    auto const            pipeline = tajs::test::compute_pipeline(device, *root.Get(), assets / shader);
    auto&                 list = device.begin();
    ID3D12DescriptorHeap* heaps[]{views.native(), samplers.native()};
    list.SetDescriptorHeaps(2U, heaps);
    list.SetComputeRootSignature(root.Get());
    list.SetComputeRootConstantBufferView(0U, constants->GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(1U, bindings->GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(2U, probes->GetGPUVirtualAddress());
    list.SetComputeRootDescriptorTable(3U, views.gpu(texture_count));
    list.SetComputeRoot32BitConstant(4U, static_cast<unsigned>(data.probes.size()), 0U);
    list.SetPipelineState(pipeline.Get());
    list.Dispatch((static_cast<unsigned>(data.probes.size()) + 63U) / 64U, 1U, 1U);
    device.submit(true);
    auto const pixels = device.read_texture_2d(*output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (pixels.size() != data.probes.size() * 16U) {
        throw std::runtime_error("Texture sampler readback size mismatch.");
    }
    double maximum_error = 0;
    for (std::size_t i = 0U; i < data.probes.size(); ++i) {
        auto const  actual = tajs::test::read_pixel<std::array<float, 4U>>(pixels, i);
        auto const& probe = data.probes[i];
        auto const& binding = data.bindings.at(probe.binding);
        auto const  wanted = data.normal_expectations.empty() ? expected(probe, binding) : data.normal_expectations.at(i);
        for (unsigned c = 0U; c < actual.size(); ++c) {
            auto const difference = std::abs(actual[c] - wanted[c]);
            maximum_error = std::max(maximum_error, difference);
            if (!std::isfinite(actual[c]) || difference > (data.normal_expectations.empty() ? .004 : .00001)) {
                throw std::runtime_error(std::format("{} texture sample {} channel {}, wrap {}, filtering {}: got {}, expected {}.", label,
                                                     i, c, binding.sampler, binding.filtering, actual[c], wanted[c]));
            }
        }
    }
    std::cout << label << " texture sampling: " << data.probes.size() << " transformed-UV/wrap/min/mag/mip cases, maximum linear error "
              << maximum_error << '\n';
}
} // namespace

TEST(RendererTextureSamplingGpu, DirectHeapIndexing) {
    graphics::Device device(tajs::test::validation());
    ASSERT_TRUE(device.capabilities().direct_heap_indexing);
    EXPECT_GE(device.capabilities().resource_binding, D3D12_RESOURCE_BINDING_TIER_3);
    verify(device, tajs::test::shader_assets(), fixture());
}

TEST(RendererTextureSamplingGpu, L0NormalDecodeAndFiltering) {
    graphics::Device device(tajs::test::validation());
    verify(device, tajs::test::shader_assets(), normal_fixture());
}
