#include "tests/support/graphics.h"
#include "tests/support/imported_panel.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"
#include "tests/support/tm1_specular.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/memory/texture_upload.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/materials/material_textures.h"
#include "engine/renderer/materials/material_mips.h"
#include "engine/graphics/diagnostics/adapter_identity.h"
#include "engine/renderer/materials/texture_product_upload.h"
#include "engine/assets/asset_database.h"
#include "engine/assets/texture_product.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <iostream>
#include <numbers>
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
    // An asymmetric alpha pattern detects swapped gather lanes and UV axes.
    auto color = colors.at(level).at((x + y) % 2U);
    color[3] = ((3U * x + 5U * y + x * y) % 17U) / 16.;
    return color;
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
                            result.probes.push_back({index, 8U, uv, {}, {}});
                            for (float lod : {-2.F, -.1F, .25F, .75F, 1.25F, 2.75F, 4.F}) {
                                auto const step = std::exp2(lod) / 8.F;
                                result.probes.push_back({index, 0U, uv, {step, 0}, {0, step}});
                            }
                            // Oblique, unequal axes like a foreshortened chart. A (2,1)
                            // texel derivative spans sqrt(5). Check both major
                            // axes against the independent isotropic mip weights.
                            if (binding.filtering == 0U) {
                                result.probes.push_back({index, 0U, uv, {.25F, .125F}, {0, .21875F}});
                                result.probes.push_back({index, 0U, uv, {.1875F, 0}, {-.125F, .25F}});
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
        for (unsigned lane = 0; lane < 192U; ++lane) {
            result.probes.push_back({first + lane % 2U, lane < 128U ? lane / 64U : 8U, {.19F, .57F}, {.1F, 0}, {0, .1F}});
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

std::vector<std::uint8_t> sample_texture(graphics::Device& device, std::filesystem::path const& assets, Fixture const& data,
                                         graphics::SampledTextureUpload texture) {
    auto const               shader = "TextureSampling.dxil";
    graphics::DescriptorHeap views(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, texture_count + 1U,
                                   D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, L"Sampler regression views");
    graphics::DescriptorHeap samplers(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 9U, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                                      L"Sampler regression address modes");
    constexpr std::array     alternate_mips{core::TextureMip{1U, 1U, 4U, 1U, 0U}};
    constexpr std::array<std::uint8_t, 4U> alternate{0, 255, 255, 0};
    std::array const requests{texture,
                              graphics::SampledTextureUpload{DXGI_FORMAT_R8G8B8A8_UNORM, alternate_mips, alternate, L"Alternate material"}};
    auto             textures = graphics::upload_sampled_textures(device, requests);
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
    auto records = data.bindings;
    for (auto& binding : std::span(records).subspan(1)) {
        if (!binding.product_extent) {
            auto const& level = requests[binding.texture == alternate_slot ? 1U : 0U].mips.front();
            binding.set_product_extent(level.width, level.height);
        }
    }
    auto bindings = device.upload(std::as_bytes(std::span(records)));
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
    auto pixels = device.read_texture_2d(*output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (pixels.size() != data.probes.size() * 16U) {
        throw std::runtime_error("Texture sampler readback size mismatch.");
    }
    return pixels;
}

void verify(graphics::Device& device, std::filesystem::path const& assets, Fixture const& data) {
    auto const label = "Bindless";
    auto const pixels =
        sample_texture(device, assets, data, {DXGI_FORMAT_R32G32B32A32_FLOAT, data.mips, data.bytes, L"Checker and authored mip colors"});
    double maximum_error = 0;
    for (std::size_t i = 0U; i < data.probes.size(); ++i) {
        auto const   actual = tajs::test::read_pixel<std::array<float, 4U>>(pixels, i);
        auto const&  probe = data.probes[i];
        auto const&  binding = data.bindings.at(probe.binding);
        auto const   wanted = data.normal_expectations.empty() ? expected(probe, binding) : data.normal_expectations.at(i);
        bool const   coverage = probe.operation == 8U;
        double const tolerance = coverage ? .000003 : (data.normal_expectations.empty() ? .004 : .00001);
        for (unsigned c = 0U; c < actual.size(); ++c) {
            auto const reference = coverage ? wanted[3] : wanted[c];
            auto const difference = std::abs(actual[c] - reference);
            maximum_error = std::max(maximum_error, difference);
            if (!std::isfinite(actual[c]) || difference > tolerance) {
                throw std::runtime_error(std::format("{} texture sample {} channel {}, wrap {}, filtering {}: got {}, expected {}.", label,
                                                     i, c, binding.sampler, binding.filtering, actual[c], reference));
            }
        }
    }
    std::cout << label << " texture sampling: " << data.probes.size() << " transformed-UV/wrap/min/mag/mip cases, maximum linear error "
              << maximum_error << '\n';
}

constexpr unsigned   product_width = 129, product_height = 32, product_levels = 8;
constexpr std::array gradients{.022F, .04F, .05F, .008F};

constexpr std::uint8_t mip_code(unsigned i) { return static_cast<std::uint8_t>(32 + 28 * i); }

// Distinct linear UNORM8 colors at every product level. A suffix has its
// own allocation with resource mip zero at the first included product mip.
assets::TextureProduct mip_chart(unsigned base) {
    assets::TextureProduct chart;
    for (unsigned i = base; i < product_levels; ++i) {
        auto const w = product_width >> i, h = std::max(1U, product_height >> i);
        chart.mips.push_back({w, h, 4 * w, h, chart.bytes.size()});
        for (unsigned pixel = 0; pixel < w * h; ++pixel)
            chart.bytes.insert(chart.bytes.end(), {0, mip_code(i), 0, 255});
    }
    return chart;
}

unsigned nearest_product(float dx, unsigned base) {
    auto const lambda = std::log2(129.0 * std::abs(double(dx)));
    return static_cast<unsigned>(std::floor(std::clamp(lambda, double(base), 7.) + .5));
}

bool matches_mip(long code, float dx, unsigned base) { return code == mip_code(nearest_product(dx, base)); }

void check_mip(float green, float dx, unsigned base) {
    ASSERT_TRUE(std::isfinite(green));
    auto const code = std::lround(255. * green);
    auto const level = (code - 32) / 28;
    std::cout << std::format("dx={} base={} actual={} product={} view={} expected={}\n", dx, base, code, level,
                             level - static_cast<long>(base), mip_code(nearest_product(dx, base)));
    EXPECT_TRUE(matches_mip(code, dx, base)) << "dx=" << dx << " base=" << base << " code=" << code;
}
// Integrate a piecewise constant source on an integer subpixel grid. Each
// destination pixel spans source.width x source.height little rectangles.
// This counts repeated samples instead of using the cooker's overlap weights.
core::RgbaImage area_reference(core::RgbaImage const& source) {
    core::RgbaImage next{std::max(source.width / 2, 1U), std::max(source.height / 2, 1U), {}};
    unsigned const  count = source.width * source.height;
    for (unsigned y = 0; y < next.height; ++y) {
        for (unsigned x = 0; x < next.width; ++x) {
            std::array<unsigned, 4> sum{};
            for (unsigned i = 0; i < count; ++i) {
                unsigned const sx = (x * source.width + i % source.width) / next.width;
                unsigned const sy = (y * source.height + i / source.width) / next.height;
                for (unsigned c = 0; c < 4; ++c)
                    sum[c] += source.pixels.at(4 * (sy * source.width + sx) + c);
            }
            for (auto total : sum)
                next.pixels.push_back(static_cast<std::uint8_t>((total + count / 2) / count));
        }
    }
    return next;
}
} // namespace

TEST(RendererTextureSamplingGpu, ImportedPanelTrilinear) {
    auto       expected_level = test::panel_image(test::Panel::Odd, 1);
    auto const product = assets::build_texture_product(expected_level, {}, {.enabled = false});
    ASSERT_EQ(product.mips.size(), 8U);
    ASSERT_EQ(product.bytes.size(), 21980U);
    for (auto const& level : product.mips) {
        ASSERT_EQ(level.width, expected_level.width);
        ASSERT_EQ(level.height, expected_level.height);
        ASSERT_LE(level.offset + expected_level.pixels.size(), product.bytes.size());
        ASSERT_TRUE(std::ranges::equal(std::span(product.bytes).subspan(level.offset, expected_level.pixels.size()), expected_level.pixels))
            << level.width;
        expected_level = area_reference(expected_level);
    }
    graphics::Device device(test::validation());
    Fixture          data;
    data.bindings.push_back({.sampler = 4U});
    data.bindings.back().set_product_extent(129, 32);
    // Independent taps at uv*extent - 0.5, clamped per neighbor. At (0,0)
    // green mixes 216 and 119, then 119 and 73. Neither nearest nor a
    // constant level can give both answers. Outside UVs distinguish wrap.
    struct Tap {
        Vec2  uv;
        float lod;
        Color full, suffix;
    };
    constexpr Tap taps[]{
        // Magnification halfway between four texels at the first corner.
        {{1.F / 129, 1.F / 32}, -1.F, {30, 120, 34.5, 255}, {30, 119, 35, 255}},
        {{0, 0}, .5F, {25, 167.5, 33.5, 255}, {30, 119, 35, 255}},
        {{0, 0}, 1.5F, {40, 96, 37.5, 255}, {40, 96, 37.5, 255}},
        {{.5F, .375F}, .5F, {185.5, 144, 89.75, 255}, {185.5, 72, 90, 255}},
        {{-.01F, .129F}, .5F, {68.914, 167.5, 50.39, 255}, {70.664, 119, 50.64, 255}},
        {{1.01F, .8F}, .5F, {160.55, 167.5, 157.75, 255}, {158.8, 119, 158, 255}},
        {{.007F, .93F}, .5F, {187.5405, 128.812, 178.55, 255}, {187.88, 119, 178.8, 255}},
    };
    for (auto const& tap : taps)
        data.probes.push_back({1, 0, tap.uv, {std::exp2(tap.lod) / 129, 0}, {}});
    auto       suffix = product;
    auto const skip = product.mips[1].offset;
    suffix.mips.erase(suffix.mips.begin());
    suffix.bytes.erase(suffix.bytes.begin(), suffix.bytes.begin() + skip);
    for (auto& mip : suffix.mips)
        mip.offset -= skip;
    for (bool coarse : {false, true, false}) {
        auto const pixels =
            sample_texture(device, test::shader_assets(), data, renderer::texture_product_upload(coarse ? suffix : product, L"Panel ORM"));
        for (unsigned i = 0; i < std::size(taps); ++i) {
            auto const  actual = test::read_pixel<std::array<float, 4>>(pixels, i);
            auto const& expected = coarse ? taps[i].suffix : taps[i].full;
            std::cout << std::format("tap={} base={} rgb={} {} {} expected={} {} {}\n", i, int(coarse), actual[0] * 255, actual[1] * 255,
                                     actual[2] * 255, expected[0], expected[1], expected[2]);
            for (unsigned c = 0; c < 4; ++c)
                EXPECT_NEAR(actual[c] * 255, expected[c], 2) << i << "/" << c;
        }
    }
    data.probes.clear();
    for (float u : {.359375F, .375F, .390625F})
        data.probes.push_back({1, 8, {u, .5F}, {}, {}});
    data.bindings.back().set_product_extent(16, 8);
    auto const mask = assets::build_texture_product(test::panel_image(test::Panel::Original, 0),
                                                    {.color_space = assets::TextureColorSpace::SRgb}, {.enabled = false});
    auto const alpha = sample_texture(device, test::shader_assets(), data, renderer::texture_product_upload(mask, L"Panel mask"));
    for (unsigned i = 0; i < 3; ++i) {
        auto value = test::read_pixel<std::array<float, 4>>(alpha, i);
        EXPECT_EQ(value[0], .75F - .25F * i);
    }
}

TEST(RendererTextureSamplingGpu, ImportedPanelChannels) {
    graphics::Device device(test::validation());
    Fixture          data;
    data.bindings.push_back({.sampler = 4U});
    auto const sample = [&](assets::TextureProduct const& product) {
        return sample_texture(device, test::shader_assets(), data, renderer::texture_product_upload(product, L"Panel channels"));
    };
    // Top/bottom and left/right have independent G/B. Only R changes
    // between this and the original. Check the actual occlusion evaluator.
    for (float v : {.1875F, .8125F})
        for (float u : {.09375F, .90625F})
            for (unsigned op : {0U, 9U})
                data.probes.push_back({1, op, {u, v}, {.01F, 0}, {0, .01F}});
    auto const orm = assets::build_texture_product(test::panel_image(test::Panel::Occlusion, 1), {}, {.enabled = false});
    auto const packed = sample(orm);
    using Sample = std::array<float, 4>;
    constexpr unsigned red[]{40, 131, 105, 196};
    for (unsigned i = 0; i < 4; i++) {
        auto const raw = test::read_pixel<Sample>(packed, 2 * i);
        auto const ao = test::read_pixel<Sample>(packed, 2 * i + 1);
        EXPECT_NEAR(raw[0] * 255, red[i], .001);
        EXPECT_NEAR(raw[1] * 255, i < 2 ? 52 : 202, .001);
        EXPECT_NEAR(raw[2] * 255, i % 2 ? 35 : 183, .001);
        EXPECT_NEAR(ao[0] * 255, red[i], .001);
    }
    // Constant 4x4 blocks are a lossless XY control. The encoded Z
    // component differs from the one reconstructed on the unit sphere.
    auto const normal = test::panel_image(test::Panel::Normal, 2);
    auto const plain = assets::build_texture_product(normal, {}, {.enabled = false});
    auto const bc = assets::build_texture_product(normal, {.compression = assets::TextureCompression::BC5}, {.enabled = false});
    ASSERT_GE(plain.bytes.size(), normal.pixels.size());
    ASSERT_TRUE(std::ranges::equal(std::span(plain.bytes).first(normal.pixels.size()), normal.pixels));
    for (auto& probe : data.probes)
        if (probe.operation == 9)
            probe.operation = 6;
    auto const rgb = sample(plain);
    data.bindings.back().flags = 2;
    auto const xy = sample(bc);
    double     loss = 0, reconstruction = 0;
    for (unsigned i = 0; i < 4; i++) {
        auto const   src = test::read_pixel<Sample>(rgb, 2 * i);
        auto const   codes = test::read_pixel<Sample>(xy, 2 * i);
        auto const   decoded = test::read_pixel<Sample>(xy, 2 * i + 1);
        auto const   original = test::read_pixel<Sample>(rgb, 2 * i + 1);
        double const x = (i % 2 ? -59. : 61.) / 255, y = i < 2 ? .6 : -.6;
        for (unsigned c = 0; c < 2; ++c)
            loss = std::max(loss, 255. * std::abs(src[c] - codes[c]));
        EXPECT_NEAR(decoded[0], x, 1e-5);
        EXPECT_NEAR(decoded[1], y, 1e-5);
        EXPECT_NEAR(decoded[2], std::sqrt(1 - x * x - y * y), 1e-5);
        EXPECT_NEAR(original[2], 195. / 255, 1e-5);
        reconstruction = std::max(reconstruction, double(std::abs(decoded[2] - original[2])));
    }
    std::cout << std::format("normal rgba={} bc5={} xy_codes={} raw_z_delta={}\n", plain.bytes.size(), bc.bytes.size(), loss,
                             reconstruction);
    EXPECT_LT(loss, .001);
    EXPECT_GT(reconstruction, .001);
}

TEST(RendererTextureSamplingGpu, OddWidthProductMipSelection) {
    graphics::Device device(test::validation());
    ASSERT_TRUE(device.capabilities().direct_heap_indexing);
    auto const info = graphics::adapter_identity(device.native().GetAdapterLuid());
    std::cout << std::format("device={} driver={}\n", info.at("device"), info.at("driver"));
    Fixture data;
    data.bindings.push_back({.filtering = 7U});
    data.bindings.back().set_product_extent(product_width, product_height);
    for (auto dx : gradients)
        data.probes.push_back({1, 0, {.375F, .625F}, {dx, 0}, {}});
    // Keep an unrelated 1x1 cyan texture in the same dispatch.
    data.bindings.push_back({.texture = alternate_slot, .filtering = 7U});
    data.probes.push_back({2, 0, {.375F, .625F}, {.022F, 0}, {}});
    EXPECT_FALSE(matches_mip(60, .022F, 1)); // View-relative result.
    EXPECT_FALSE(matches_mip(88, .05F, 1));  // Stuck at product level 2.
    for (unsigned base : {0U, 1U}) {
        auto const chart = mip_chart(base);
        for (auto dx : gradients)
            std::cout << std::format("before width={} height={} count={} base={} nearest dx={} dy=0 expected={}\n",
                                     chart.mips.front().width, chart.mips.front().height, chart.mips.size(), base, dx,
                                     mip_code(nearest_product(dx, base)));
        auto const result =
            sample_texture(device, test::shader_assets(), data, renderer::texture_product_upload(chart, L"Odd width mip chart"));
        for (unsigned i = 0; i < gradients.size(); ++i) {
            auto const value = test::read_pixel<std::array<float, 4>>(result, i);
            check_mip(value[1], gradients[i], base);
        }
        auto const cyan = test::read_pixel<std::array<float, 4>>(result, gradients.size());
        EXPECT_EQ(cyan, (std::array{0.F, 1.F, 1.F, 0.F}));
    }
}

TEST(RendererTextureSamplingGpu, OddWidthMipEvictionAndPromotion) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    auto             world = test::world();
    auto             box = test::section(1);
    auto             mesh = std::make_shared<assets::MeshAsset>(*box.mesh);
    // The front face spans 32 pixels at this orthographic scale. Only U varies.
    for (auto& vertex : mesh->vertices)
        vertex.uv = {.5F + vertex.position.x * 32.F * gradients.front(), .5F};
    box.mesh = mesh;
    world.bounds = box.bounds = test::bounds(box);
    auto& camera = world.camera;
    camera.position = {0, 0, -6};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = camera.orthographic_height_m = 2.F;
    box.material.roughness = 1.F;
    auto& binding = box.material.metallic_roughness_texture;
    binding.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    // Supply authored per-level colors at the cooked-product boundary.
    // Preparation, demand, transfers, descriptors and drawing are the real view's.
    auto stream = std::make_shared<MaterialMipStream>();
    stream->product = mip_chart(0);
    binding.image = std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png(
        {product_width, product_height,
         std::vector<std::uint8_t>(stream->product.bytes.begin(), stream->product.bytes.begin() + stream->product.mips[1].offset)})});
    RenderTextureKey const key{binding.image.get(), assets::TextureColorSpace::Linear, assets::TextureCompression::None, true};
    auto const             tail = mip_chart(1);
    auto const             upload = texture_product_upload(tail, L"Odd width resident suffix");
    stream->coarse = std::make_shared<RenderTexture const>(
        RenderTexture{binding.image, key, graphics::upload_sampled_textures(device, {&upload, 1}).front(), tail.bytes.size()});
    stream->resident = stream->coarse;
    resources->remember_stream(key, stream);
    Renderer view(device, test::shader_assets(), resources);
    view.resize(64, 64);
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false, .capture_guides = true};
    frame.material_mip_upload_kib = 64;
    world.sections = {box};
    auto const initial = view.set_interactive_world(world, frame);
    std::cout << std::format("setup suffix={} texture_uploads={} bindings={}\n", tail.bytes.size(), initial.texture_uploads,
                             initial.material_bindings_generated);
    ASSERT_EQ(initial.material_bindings_generated, 1U);
    ASSERT_EQ(initial.texture_uploads, 0U);
    auto       publication = view.geometry_publication();
    auto const inspect = [&](std::string_view step, unsigned base, unsigned requested, unsigned pending) {
        EXPECT_EQ(view.geometry_publication(), publication);
        auto const& m = view.material_mips();
        auto const  textures = view.footprints().textures;
        ASSERT_EQ(textures.size(), 1U);
        auto const& t = textures.front();
        ASSERT_TRUE(t.stream);
        auto const completed = view.latest_completed_frame();
        std::cout << std::format("{} slot={} width={} height={} resource_base={} levels={} requested={} merged={} admitted={} resident={} "
                                 "shared={} pinned={} pending={} uploaded={} copied={} reused={} last_frame={} submission={}\n",
                                 step, t.slot, t.width, t.height, t.first_mip, t.levels, m.requested_mip, m.merged_mip, m.admitted_mip,
                                 m.resident_mip, m.shared, m.pinned, m.pending, m.uploaded_bytes, m.copied_bytes, m.reused_bytes,
                                 completed ? completed->frame_id : 0, device.last_submission());
        EXPECT_EQ(m.shared + m.pinned, 0U);
        EXPECT_EQ(m.streamed, 1U);
        EXPECT_EQ(m.requested_mip, requested);
        EXPECT_EQ(m.merged_mip, requested);
        EXPECT_EQ(m.admitted_mip, requested);
        EXPECT_EQ(t.stream->resident, base);
        EXPECT_EQ(t.pin, MaterialMipPin::None);
        EXPECT_EQ(t.height >> t.first_mip, product_height >> base);
        EXPECT_EQ(t.levels, product_levels - base);
        EXPECT_EQ(t.width >> t.first_mip, product_width >> base);
        EXPECT_EQ(m.pending, pending);
    };
    auto const read = [&](std::string_view step, unsigned base, unsigned pending) {
        std::cout << std::format("before {} dx=.022 dy=0 base={} expected={}\n", step, base, mip_code(nearest_product(.022F, base)));
        view.draw(camera, frame);
        ASSERT_TRUE(test::visibility_buffer.matches(view.frame_plan()));
        ASSERT_NO_FATAL_FAILURE(inspect(step, base, 0, pending));
        ASSERT_EQ(view.capture_source_hits().at(32 * 64 + 32).entity, box.id);
        auto const image = view.capture_linear(Output::Normals);
        check_mip(image.pixels.at(4 * (32 * 64 + 32) + 3), .022F, base);
    };
    view.prepare(camera, frame);
    ASSERT_NO_FATAL_FAILURE(inspect("warm", 1, 0, 1));
    device.wait_idle();
    ASSERT_NO_FATAL_FAILURE(read("full", 0, 0));
    auto away = camera;
    away.position.x = 10;
    view.prepare(away, frame);
    ASSERT_NO_FATAL_FAILURE(inspect("evict", 1, 1, 0));
    ASSERT_NO_FATAL_FAILURE(read("suffix", 1, 1));
    ASSERT_NO_FATAL_FAILURE(read("restored", 0, 0));
    auto const& traffic = view.material_mips();
    EXPECT_EQ(traffic.uploaded_bytes, 2U * product_width * product_height * 4U);
    EXPECT_EQ(traffic.copied_bytes + traffic.reused_bytes, 2U * tail.bytes.size());

    // Now keep a ray shadow on the same streamed receiver. Move both ray
    // readers behind camera-only rows while mip zero is absent. Reusing the
    // binding must not leave the demand attached to the old, offscreen row.
    frame.technique = Technique::RayTraced;
    frame.ray_build.asynchronous = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.shadow_receiver = ShadowReceiverRequest{32, 32, 1};
    auto& light = world.lights.emplace_back();
    light.entity = 40;
    light.kind = scene::LightKind::Point;
    light.position = {4, 0, -4.5F};
    light.properties.range = 32;
    light.properties.intensity = 120;
    light.properties.shadows = true;
    box.casts_shadows = false;
    auto blocker = test::section(2);
    test::set_translation(blocker, {2, 0, -2.5F});
    blocker.bounds = test::bounds(blocker);
    blocker.material.double_sided = true;
    blocker.material.alpha_cutoff = .5F;
    auto hidden = blocker;
    hidden.id = 3;
    hidden.readers = {true, false, false};
    hidden.material.opacity = 0;
    test::set_translation(hidden, {-4, 0, 0});
    hidden.bounds = test::bounds(hidden);
    auto other = hidden;
    other.id = 4;
    test::set_translation(other, {-6, 0, 0});
    other.bounds = test::bounds(other);
    world.bounds = {{-7, -1, -3}, {3, 1, 1}};
    world.sections = {box, blocker, hidden, other};
    auto const publish = [&] {
        auto const stats = view.set_interactive_world(world, frame);
        publication = view.geometry_publication();
        std::cout << std::format(
            "surface_bytes={} map={} instances={} tlas={} rebuilt={} refit={} blas={} bindings={} textures={} fallback={}\n",
            stats.instance_bytes, stats.ray_surface_row_upload_bytes, stats.ray_instance_upload_bytes, stats.ray_tlas_upload_bytes,
            stats.ray_tlas_rebuilt, stats.ray_tlas_refitted, stats.ray_blas_builds, stats.material_bindings_generated,
            stats.texture_uploads, stats.ray_gpu_fallback_meshes);
        return stats;
    };
    auto const check_shadow = [&](bool blocked) {
        ASSERT_EQ(view.frame_plan().visibility.effective, FrameProvider::RayTracedShadows);
        ASSERT_EQ(view.frame_plan().visibility.fallback, FrameFallback::None);
        ASSERT_EQ(view.frame_plan().primary.fallback, FrameFallback::None);
        auto const result = view.shadow_receiver(*frame.shadow_receiver);
        ASSERT_TRUE(result && result->receiver);
        std::cout << std::format("receiver={} caster={} visibility={}\n", result->receiver->entity,
                                 result->caster ? result->caster->entity : 0U, result->sample.visibility);
        EXPECT_EQ(result->receiver->entity, box.id);
        EXPECT_EQ(result->source, ReceiverSource::Ray);
        EXPECT_EQ(result->sample.visibility, blocked ? 0.F : 1.F);
        ASSERT_EQ(result->caster.has_value(), blocked);
        if (blocked) {
            EXPECT_EQ(result->caster->entity, blocker.id);
        }
    };
    ASSERT_TRUE(publish().ray_tlas_rebuilt);
    ASSERT_NO_FATAL_FAILURE(read("combined full", 0, 0));
    ASSERT_NO_FATAL_FAILURE(check_shadow(true));
    auto const before = traffic.uploaded_bytes;
    view.prepare(away, frame);
    ASSERT_NO_FATAL_FAILURE(inspect("combined evict", 1, 1, 0));
    world.sections = {hidden, other, box, blocker};
    auto const shifted = publish();
    EXPECT_FALSE(shifted.ray_tlas_rebuilt || shifted.ray_tlas_refitted || shifted.ray_blas_uploaded);
    EXPECT_EQ(shifted.ray_blas_builds + shifted.ray_blas_refits, 0U);
    EXPECT_EQ(shifted.ray_tlas_upload_bytes + shifted.ray_instance_upload_bytes, 0U);
    EXPECT_EQ(shifted.ray_surface_row_upload_bytes, 2 * sizeof(unsigned));
    EXPECT_EQ(shifted.material_bindings_generated + shifted.texture_uploads, 0U);
    ASSERT_NO_FATAL_FAILURE(read("combined suffix", 1, 1));
    ASSERT_NO_FATAL_FAILURE(check_shadow(true));
    ASSERT_NO_FATAL_FAILURE(read("combined restored", 0, 0));
    ASSERT_NO_FATAL_FAILURE(check_shadow(true));
    EXPECT_EQ(traffic.uploaded_bytes - before, product_width * product_height * 4U);

    // Only the caster mask changes. A stale material lookup would miss this.
    world.sections.back().material.opacity = 0;
    auto const masked = publish();
    EXPECT_EQ(masked.ray_surface_row_upload_bytes + masked.ray_instance_upload_bytes + masked.ray_tlas_upload_bytes, 0U);
    EXPECT_EQ(masked.material_bindings_generated + masked.texture_uploads, 0U);
    ASSERT_NO_FATAL_FAILURE(read("combined transparent", 0, 0));
    ASSERT_NO_FATAL_FAILURE(check_shadow(false));
}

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

namespace {
void verify_perspective_roughness(graphics::Device& device, bool mapped) {
    using namespace renderer;
    using test::tm1::Vec;
    SCOPED_TRACE(mapped);
    constexpr unsigned   size = 192, extent = 512;
    constexpr double     focal = size / 2., distance = .3125, slope = .375;
    constexpr std::array rows{40U, 96U, 152U};
    constexpr unsigned   first_column = 32, end_column = 160;
    // Keep the mirror direction between sampled rows. Even the smoothest
    // bands then have a bounded response to filter-weight quantization.
    auto const incident = test::tm1::unit({slope, .3, -1.});
    auto       world = test::world();
    auto&      light = world.lights.front().properties;
    light.shadows = false;
    light.color = {1, 1, 1};
    light.intensity = 1;
    light.direction = {float(incident[0]), float(incident[1]), float(incident[2])};
    auto& box = world.sections.emplace_back(test::section(1));
    auto  mesh = std::make_shared<assets::MeshAsset>(*box.mesh);
    for (auto& vertex : mesh->vertices) {
        vertex.uv1 = {vertex.uv.x, vertex.uv.y + vertex.uv.x - .5F};
    }
    mesh->texcoord_mask = 3U;
    box.mesh = mesh;
    box.transform._13 = slope;
    world.bounds = box.bounds = test::bounds(box);
    world.camera.position = {0, 0, -.5F - distance};
    world.camera.vertical_fov_degrees = 90;
    box.material.base_color = {0, 0, 0};
    box.material.metallic = 0;
    box.material.index_of_refraction = 1.5F;
    box.material.specular_factor = 1.F;
    box.material.roughness = 1.F;
    auto& binding = box.material.metallic_roughness_texture;
    binding.texcoord = 1;
    // V contributes to the oblique footprint even though the signal only
    // varies in U. Aligned reductions of these linear bytes are all integral.
    auto const                green = [](unsigned x) { return 8U + 12U * (x % 16U) + 48U * (x % 2U); };
    auto const                red = [](unsigned x) { return 216U - 12U * (x % 16U) + 32U * (x % 2U); };
    std::vector<std::uint8_t> pixels(extent * extent * 4U, 255);
    for (unsigned i = 0; i < extent * extent; ++i) {
        if (mapped) {
            pixels[i * 4] = static_cast<std::uint8_t>(red(i % extent));
        }
        pixels[i * 4 + 1] = static_cast<std::uint8_t>(green(i % extent));
    }
    binding.image =
        std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png({extent, extent, std::move(pixels)})});
    // Both bindings read the same linear product. Blue is +Z, green
    // supplies both roughness and normal Y. Keep the tilt off the mirror.
    constexpr float normal_scale = 1.F / 16.F;
    if (mapped) {
        box.material.normal_texture = binding;
        box.material.normal_scale = normal_scale;
    }
    // Integrate the original columns directly. No product, sampler or
    // visibility helper supplies the expected texels or interpolation weights.
    auto const sample = [&](auto channel, double u, double lod) {
        auto const level = [&](unsigned mip) {
            unsigned const count = 1U << mip;
            auto const     at = [&](unsigned column) {
                unsigned sum = 0;
                for (unsigned i = 0; i < count; ++i) {
                    sum += channel(column * count + i);
                }
                return sum / (255. * count);
            };
            double const texel_x = u * extent / count - .5;
            auto const   left = static_cast<unsigned>(texel_x);
            return std::lerp(at(left), at(left + 1), texel_x - left);
        };
        auto const low = static_cast<unsigned>(lod);
        return std::lerp(level(low), level(low + 1), lod - low);
    };

    // Holding V = x - y + .5 constant along increasing U gives (1,1,s).
    // Increasing V points down, so cross(N,T) has positive handedness.
    Vec const  plane = test::tm1::unit({slope, 0, -1});
    Vec const  tangent = test::tm1::unit({1, 1, slope});
    Vec const  bitangent = test::tm1::unit({1, -1 - slope * slope, slope});
    auto const normal_at = [&](double u, double lod, double g) {
        if (!mapped) {
            return plane;
        }
        double const x = normal_scale * (2 * sample(red, u, lod) - 1);
        double const y = normal_scale * (2 * g - 1);
        Vec          n = plane;
        for (unsigned c = 0; c < 3; ++c) {
            n[c] += tangent[c] * x + bitangent[c] * y;
        }
        return test::tm1::unit(n);
    };

    Renderer view(device, test::shader_assets());
    view.resize(size, size);
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false, .capture_guides = true};
    // Keep the interactive Lighting output so the tested suffix stays bound.
    // The only nonzero contribution is direct dielectric reflection (F0=.04).
    frame.direct_diffuse = frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
    frame.transmission = frame.participating_media = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    auto const camera_at = [&](unsigned phase) {
        auto camera = world.camera;
        camera.position.x = static_cast<float>(phase * .25 * distance / focal);
        return camera;
    };
    std::array<platform::LinearImage, 5> pinned;
    view.set_world(world, false);
    for (unsigned phase = 0; phase < pinned.size(); ++phase) {
        view.draw(camera_at(phase), frame);
        ASSERT_EQ(view.material_mips().streamed, 0U);
        pinned[phase] = view.capture_linear(Output::Normals);
    }
    frame.material_mip_upload_kib = 64;
    view.set_interactive_world(world, frame);
    for (unsigned base : {3U, 2U, 1U, 0U}) {
        SCOPED_TRACE(base);
        if (base < 3) {
            // Admit exactly one level, then hold the suffix fixed throughout
            // the same five quarter-pixel poses as the pinned control.
            frame.material_mip_upload_kib = 4U * (extent >> base) * (extent >> base) / 1024U;
            device.set_optional_resources_enabled(true);
            view.prepare(world.camera, frame);
            ASSERT_EQ(view.material_mips().pending, 1U);
            device.wait_idle();
        }
        device.set_optional_resources_enabled(false);
        unsigned wrong = 0, changed = 0;
        double   worst = 0;
        struct Previous {
            double radiance;
            Vec    residual, normal, normal_residual;
        };
        std::array<Previous, rows.size() * (end_column - first_column)> previous{};
        auto const                                                      square = [](double x) { return x * x; };
        double energy = 0, error = 0, wrong_energy = 0, motion = 0, motion_error = 0;
        double wrong_normal = 0, normal_motion = 0, normal_motion_error = 0;
        for (unsigned phase = 0; phase < pinned.size(); ++phase) {
            SCOPED_TRACE(phase);
            auto const camera = camera_at(phase);
            view.draw(camera, frame);
            ASSERT_TRUE(test::visibility_buffer.matches(view.frame_plan()));
            ASSERT_EQ(view.material_mips().streamed, 1U);
            ASSERT_EQ(view.material_mips().requested_mip, 0U);
            ASSERT_EQ(view.material_mips().resident_mip, base);
            ASSERT_EQ(view.material_mips().pending, 0U);
            auto const hits = view.capture_source_hits();
            auto const image = view.capture_linear(Output::Normals);
            auto const lighting = view.capture_linear(Output::Lighting);
            // Intersect a pixel ray with the front plane z = -.5 + slope*x.
            // Its chart is (x + .5, x - y + .5). Use the two actual quad
            // centers for dx. The depth is constant down a screen column.
            auto const world_x = [&](unsigned column) {
                double const ray = (column + .5 - focal) / focal;
                return (camera.position.x + ray * distance) / (1. - slope * ray);
            };
            std::size_t probe = 0;
            for (unsigned y : rows) {
                for (unsigned x = first_column; x < end_column; ++x) {
                    auto const index = y * size + x;
                    ASSERT_EQ(hits.at(index).entity, 1U);
                    double const position = world_x(x);
                    double const dx = world_x(x | 1U) - world_x(x & ~1U);
                    double const dv = dx * (1. + slope * (y + .5 - focal) / focal);
                    double const dy = (distance + slope * position) / focal;
                    double const lod = std::log2(extent * std::max(std::hypot(dx, dv), dy));
                    // For powers of two the product-space LOD is the original
                    // footprint clamped to the first resident product level.
                    double const value = image.pixels.at(4 * index + 3);
                    double const level = std::max(double(base), lod);
                    double const wanted = sample(green, position + .5, level);
                    // Allow two 1/256 filter-weight steps and FP16 storage.
                    ASSERT_NEAR(value, wanted, .008) << x << "," << y << " lod=" << lod;
                    worst = std::max(worst, std::abs(value - wanted));
                    // A source-sized derivative applied to a suffix adds its
                    // offset twice. At full residency challenge a base read.
                    double const wrong_lod = base ? lod + base : 0.;
                    double const wrong_level = sample(green, position + .5, wrong_lod);
                    wrong += std::abs(value - wrong_level) > .025;
                    double const reference = pinned[phase].pixels.at(4 * index + 3);
                    changed += std::abs(value - reference) > .025;
                    if (!base) {
                        ASSERT_NEAR(value, reference, .001);
                    }

                    // This checks shading of the selected samples. Integrating
                    // subpixel lobes is a different reference.
                    auto const shade = [&](Vec normal, double roughness) {
                        return test::tm1::specular(normal, {focal - x - .5, y + .5 - focal, -focal}, incident, roughness);
                    };
                    Vec const    normal = normal_at(position + .5, level, wanted);
                    double const expected = shade(normal, wanted);
                    auto&        prior = previous[probe++];
                    energy += square(expected);
                    // Challenge each reader while holding the other correct.
                    wrong_energy += square(shade(normal, wrong_level) - expected);
                    if (mapped) {
                        wrong_normal += square(shade(normal_at(position + .5, wrong_lod, wrong_level), wanted) - expected);
                    }
                    if (phase) {
                        motion += square(expected - prior.radiance);
                    }
                    prior.radiance = expected;
                    for (unsigned c = 0; c < 3; ++c) {
                        // Signed XYZ. Two filter steps scaled by 1/16, plus FP16.
                        double const guide = image.pixels.at(4 * index + c);
                        ASSERT_NEAR(guide, normal[c], .0025) << x << "," << y << " channel=" << c << " lod=" << lod;
                        double const normal_residual = guide - normal[c];
                        if (phase) {
                            normal_motion += square(normal[c] - prior.normal[c]);
                            normal_motion_error += square(normal_residual - prior.normal_residual[c]);
                        }
                        prior.normal[c] = normal[c];
                        prior.normal_residual[c] = normal_residual;
                        double const actual = lighting.pixels.at(4 * index + c);
                        ASSERT_NEAR(actual, expected, .005) << x << "," << y << " channel=" << c << " lod=" << lod;
                        double const residual = actual - expected;
                        error += square(residual);
                        if (phase) {
                            motion_error += square(residual - prior.residual[c]);
                        }
                        prior.residual[c] = residual;
                    }
                }
            }
        }
        // Normalize against the whole signal and its consecutive differences,
        // avoiding ratios at dark pixels or stationary samples.
        ASSERT_GT(energy, square(.01) * previous.size() * pinned.size());
        ASSERT_GT(motion, square(.04) * energy);
        double const nrmse = std::sqrt(error / (3 * energy));
        double const motion_nrmse = std::sqrt(motion_error / (3 * motion));
        double const wrong_nrmse = std::sqrt(wrong_energy / energy);
        std::cout << "Perspective roughness base=" << base << " worst=" << worst << " wrong_lod=" << wrong << " vs_pinned=" << changed
                  << " GGX_NRMSE=" << nrmse << " motion_NRMSE=" << motion_nrmse << " wrong_lod_NRMSE=" << wrong_nrmse
                  << " mapped=" << mapped << '\n';
        EXPECT_LT(nrmse, .025);
        EXPECT_LT(motion_nrmse, .25);
        EXPECT_GT(wrong_nrmse, .15);
        if (mapped) {
            ASSERT_GT(normal_motion, square(.002) * previous.size() * pinned.size());
            double const normal_motion_nrmse = std::sqrt(normal_motion_error / normal_motion);
            double const wrong_normal_nrmse = std::sqrt(wrong_normal / energy);
            std::cout << "Normal base=" << base << " motion_NRMSE=" << normal_motion_nrmse
                      << " wrong_normal_lod_NRMSE=" << wrong_normal_nrmse << '\n';
            EXPECT_LT(normal_motion_nrmse, .25);
            EXPECT_GT(wrong_normal_nrmse, .08);
        }
        EXPECT_GT(wrong, 100U);
        if (base == 3) {
            EXPECT_GT(changed, 100U);
        }
    }
}
} // namespace

TEST(RendererTextureSamplingGpu, PerspectiveRoughnessAcrossMipPromotions) {
    graphics::Device device(test::validation());
    ASSERT_NO_FATAL_FAILURE(verify_perspective_roughness(device, false));
    device.set_optional_resources_enabled(true);
    verify_perspective_roughness(device, true);
}

TEST(RendererTextureSamplingGpu, SignedDirectionAndTraceFootprint) {
    graphics::Device device(test::validation());
    auto             data = normal_fixture();
    data.probes.clear();
    data.normal_expectations.clear();
    // Encode two opposite Z signs and twice the first vector in FP32.
    // The lower mip is deliberately different from the base at this location.
    using Pixel = std::array<float, 4>;
    std::array const row{Pixel{.8F, .5F, .9F, 1}, Pixel{.8F, .5F, .1F, 1}, Pixel{1.1F, .5F, 1.3F, 1}};
    for (unsigned y = 0; y < 8; ++y)
        std::memcpy(data.bytes.data() + y * 8 * sizeof(Pixel), row.data(), sizeof(row));
    auto probe = [&](unsigned binding, unsigned mode, unsigned x, Color expected, float step = 0) {
        data.probes.push_back({binding, mode, {(float(x) + .5F) / 8, .5F}, {step, 0}, {0, step}});
        data.normal_expectations.push_back(expected);
    };
    probe(1, 6, 0, {.6, 0, .8, 1});
    probe(1, 6, 1, {.6, 0, -.8, 1});
    probe(1, 6, 2, {1.2, 0, 1.6, 2});
    probe(1, 2, 2, {.6, 0, .8, 1});
    probe(2, 2, 0, {.6, 0, .8, 1});
    probe(2, 2, 1, {.6, 0, .8, 1});
    // A secondary hit without screen derivatives samples the base even when
    // supplied unrelated gradients that would select the coarsest mip.
    probe(1, 2, 1, {0, 0, 1, 1}, 1);
    probe(1, 5, 1, {.6, 0, -.8, 1}, 1);
    verify(device, test::shader_assets(), data);
}

TEST(RendererTextureSamplingGpu, MetricBumpRamp) {
    graphics::Device device(test::validation());
    auto             data = normal_fixture();
    data.probes.clear();
    data.normal_expectations.clear();
    // Red is height in metres. At x = 2 the value is 0.5 with slope 1/4.
    for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x) {
            float h = (float(x) + .5F) / 8;
            std::memcpy(data.bytes.data() + (8 * y + x) * 4 * sizeof(float), &h, sizeof(h));
        }
    auto check = [&](Vec2 dx, Vec2 dy, Color normal) {
        data.probes.push_back({1, 7, {.5F, .5F}, dx, dy});
        data.normal_expectations.push_back(normal);
    };
    double k = 1 / std::sqrt(17.);
    check({1, 0}, {0, 1}, {-k, 0, 4 * k, 1});
    check({.125F, .0625F}, {.0625F, -.125F}, {-k, 0, 4 * k, 1});
    check({.125F, 0}, {.25F, 0}, {0, 0, 1, 1});
    verify(device, test::shader_assets(), data);
}

TEST(RendererTextureSamplingGpu, AutomaticNormalProductRetainsBothHemispheres) {
    using namespace assets;
    graphics::Device device(test::validation());
    core::RgbaImage  image{16, 16, {}};
    for (unsigned i = 0; i < 256; ++i)
        image.pixels.insert(image.pixels.end(), {204, 128, static_cast<std::uint8_t>(i == 255 ? 25 : 230), 255});
    Texture2DAsset texture{.image = std::make_shared<ImageAsset const>(ImageAsset{platform::encode_texture_png(image)})};
    apply_texture_import_policy(texture, TextureGroup::Normal);
    auto const product = cached_texture_product(texture.image->bytes(), {.compression = texture.compression}, {.enabled = false});
    Fixture    data;
    renderer::GpuTextureBinding binding{};
    binding.flags = texture.compression == TextureCompression::BC5 ? 2U : 0U;
    binding.uv_row0 = {1, 0, 0};
    binding.uv_row1 = {0, 1, 0};
    data.bindings.push_back(binding);
    for (float uv : {.5F / 16, 15.5F / 16})
        data.probes.push_back({1, 2, {uv, uv}, {}, {}});
    auto const pixels = sample_texture(device, test::shader_assets(), data, renderer::texture_product_upload(product, L"Signed normals"));
    // UNORM decode and normalization cancel the common denominator of 255.
    double const length = std::sqrt(153. * 153 + 1 + 205. * 205);
    for (unsigned i = 0; i < 2; ++i) {
        auto const n = test::read_pixel<std::array<float, 4>>(pixels, i);
        EXPECT_NEAR(n[0], 153 / length, 1e-5);
        EXPECT_NEAR(n[1], 1 / length, 1e-5);
        EXPECT_NEAR(n[2], (i ? -205 : 205) / length, 1e-5);
    }
}

TEST(RendererTextureSamplingGpu, SignalProducersAndMixedImageUse) {
    using namespace assets;
    AssetDatabase database;
    auto const    parent = database.create("Parent", MaterialAsset{});
    auto const    instance = database.create("Instance", MaterialInstanceAsset{.parent = parent});
    auto const    expression = database.create("Expression", MaterialAsset{});
    ASSERT_TRUE(database.set_material_parameter(instance, "roughness", ".25"));
    ASSERT_TRUE(database.set_material_parameter(expression, "roughness",
                                                R"({"version":1,"nodes":[{"constant":0.5},{"constant":0.5},{"scale":[0,1]}]})"));
    constexpr float constant = .25F;
    EXPECT_EQ(database.resolve_material(instance).roughness, constant);
    EXPECT_EQ(database.resolve_material(expression).roughness, constant);

    graphics::Device device(test::validation());
    auto const       shaders = test::shader_assets();
    Fixture          data;
    for (unsigned sampler : {0U, 4U}) {
        renderer::GpuTextureBinding binding{};
        binding.sampler = sampler;
        binding.uv_row0 = {1, 0, 0};
        binding.uv_row1 = {0, 1, 0};
        data.bindings.push_back(binding);
        data.probes.push_back({static_cast<unsigned>(data.bindings.size() - 1), 1, {.375F, .625F}, {}, {}});
    }
    auto sample = [&](TextureProduct const& product) {
        return sample_texture(device, shaders, data, renderer::texture_product_upload(product, L"Signal producer"));
    };
    core::LinearImage floating{4, 4, std::vector<float>(64, constant)};
    core::RgbaImage   packed{4, 4, {}};
    for (unsigned i = 0; i < 16; ++i)
        packed.pixels.insert(packed.pixels.end(), {64, 128, 255, 0});
    auto const source = packed.pixels;
    auto const exact = sample(build_hdr_texture_product(floating, true));
    auto const linear = sample(build_texture_product(
        packed, {.color_space = TextureColorSpace::Linear, .compression = TextureCompression::None}, {.enabled = false}));
    auto const color = sample(build_texture_product(
        packed, {.color_space = TextureColorSpace::SRgb, .compression = TextureCompression::None}, {.enabled = false}));
    EXPECT_EQ(packed.pixels, source);
    using Pixel = std::array<float, 4>;
    for (unsigned i = 0; i < data.probes.size(); ++i) {
        SCOPED_TRACE(i);
        auto const raw = test::read_pixel<Pixel>(linear, i);
        auto const rgb = test::read_pixel<Pixel>(color, i);
        EXPECT_EQ(test::read_pixel<Pixel>(exact, i)[0], constant);
        EXPECT_NEAR(raw[0] - constant, 64. / 255. - .25, 1e-7);
        EXPECT_NEAR(raw[1], 128. / 255., 1e-7);
        // Same green code, now sampled through an sRGB view. Allow device
        // transfer precision while preserving straight RGB under zero alpha.
        EXPECT_NEAR(rgb[0], .05126945837404324, .002);
        EXPECT_NEAR(rgb[1], .21586050011389926, .002);
        EXPECT_EQ(rgb[2], 1.F);
        EXPECT_EQ(rgb[3], 0.F);
        EXPECT_EQ(raw[3], 0.F);
    }
}

TEST(RendererTextureSamplingGpu, L1ProductsAtEveryMip) {
    using namespace assets;
    graphics::Device            device(test::validation());
    const auto                  shaders = test::shader_assets();
    Fixture                     data;
    renderer::GpuTextureBinding binding{};
    binding.uv_row0 = {1, 0, 0};
    binding.uv_row1 = {0, 1, 0};
    data.bindings.push_back(binding);
    // Two aligned blocks per axis. The first three mips retain both halves,
    // the 1x1 tail is their equal-weight mean. Probe every texel center.
    for (unsigned size : {8U, 4U, 2U, 1U}) {
        const float step = 1.F / size;
        for (unsigned y = 0; y < size; ++y)
            for (unsigned x = 0; x < size; ++x)
                data.probes.push_back({1, 0, {(x + .5F) * step, (y + .5F) * step}, {step, 0}, {0, step}});
    }
    const auto check = [&](TextureProduct const& product, DXGI_FORMAT format, auto expected, double tolerance) {
        const auto upload = renderer::texture_product_upload(product, L"L1 texture product");
        ASSERT_EQ(upload.format, format);
        ASSERT_EQ(upload.mips.size(), 4U);
        const auto pixels = sample_texture(device, shaders, data, upload);
        unsigned   i = 0;
        for (unsigned size : {8U, 4U, 2U, 1U}) {
            for (unsigned y = 0; y < size; ++y)
                for (unsigned x = 0; x < size; ++x) {
                    const auto actual = test::read_pixel<std::array<float, 4>>(pixels, i++);
                    const auto wanted = expected(size, x, y);
                    for (unsigned channel = 0; channel < 4; ++channel)
                        ASSERT_NEAR(actual[channel], wanted[channel], tolerance)
                            << format << " size " << size << " at " << x << "," << y << " channel " << channel;
                }
        }
    };
    core::RgbaImage   packed{8, 8, {}};
    core::LinearImage hdr{8, 8, {}};
    for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x) {
            packed.pixels.insert(packed.pixels.end(),
                                 {static_cast<std::uint8_t>(x < 4 ? 32 : 224), static_cast<std::uint8_t>(y < 4 ? 64 : 192), 96, 160});
            hdr.pixels.insert(hdr.pixels.end(), {float(x) - 3.5F, float(y), 8.F, .25F});
        }
    check(
        build_hdr_texture_product(hdr, true), DXGI_FORMAT_R32G32B32A32_FLOAT,
        [](unsigned n, unsigned x, unsigned y) { return Color{(x + .5) * 8 / n - 4, (y + .5) * 8 / n - .5, 8, .25}; }, 1e-6);
    const auto encoded = platform::encode_texture_png(packed);
    using enum TextureCompression;
    for (auto codec : {None, BC4, BC5, BC5MetallicRoughness}) {
        const auto product = cached_texture_product(encoded, {.compression = codec}, {.enabled = false});
        const auto format = codec == None ? DXGI_FORMAT_R8G8B8A8_UNORM : codec == BC4 ? DXGI_FORMAT_BC4_UNORM : DXGI_FORMAT_BC5_UNORM;
        check(
            product, format,
            [&](unsigned size, unsigned x, unsigned y) {
                const double r = (size == 1 ? 128. : x < size / 2 ? 32. : 224.) / 255;
                const double g = (size == 1 ? 128. : y < size / 2 ? 64. : 192.) / 255;
                // Physical planes before the material descriptor restores G/B.
                if (codec == BC5MetallicRoughness)
                    return Color{g, 96. / 255, 0, 1};
                if (codec == BC5)
                    return Color{r, g, 0, 1};
                if (codec == BC4)
                    return Color{r, 0, 0, 1};
                return Color{r, g, 96. / 255, 160. / 255};
            },
            1e-5);
    }
    // Constant sRGB isolates hardware transfer from encoder quality. Alpha
    // remains linear. BC1 uses opaque input and exact RGB565 endpoints.
    for (auto codec : {None, BC1, BC3, BC7}) {
        const auto      alpha = static_cast<std::uint8_t>(codec == BC1 ? 255 : 73);
        core::RgbaImage color{8, 8, {}};
        for (unsigned i = 0; i < 64; i++)
            color.pixels.insert(color.pixels.end(), {132, 65, 198, alpha});
        const auto product =
            build_texture_product(color, {.color_space = TextureColorSpace::SRgb, .compression = codec}, {.enabled = false});
        const auto format = codec == None  ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
                            : codec == BC1 ? DXGI_FORMAT_BC1_UNORM_SRGB
                            : codec == BC3 ? DXGI_FORMAT_BC3_UNORM_SRGB
                                           : DXGI_FORMAT_BC7_UNORM_SRGB;
        const auto linear = [](double code) { return std::pow((code / 255 + .055) / 1.055, 2.4); };
        check(
            product, format, [&](unsigned, unsigned, unsigned) { return Color{linear(132), linear(65), linear(198), alpha / 255.}; },
            codec == None ? .002 : .009);
    }
}

TEST(RendererTextureSamplingGpu, MovingNormalFootprint) {
    using namespace test::tm1;
    graphics::Device            device(test::validation());
    Fixture                     data;
    renderer::GpuTextureBinding binding{};
    binding.uv_row0 = {1, 0, 0};
    binding.uv_row1 = {0, 1, 0};
    data.bindings.push_back(binding);
    // Two texels per stripe. The final two mips contain the unnormalized
    // mean. Analytical FP32 data bypasses importer and compression.
    using Pixel = std::array<float, 4>;
    double const       tilt = 4 * std::numbers::pi / 180;
    double const       x = std::sin(tilt), z = std::cos(tilt);
    std::vector<Pixel> texels;
    for (unsigned size : {8U, 4U, 2U, 1U}) {
        data.mips.push_back({size, size, size * 16, size, texels.size() * sizeof(Pixel)});
        for (unsigned i = 0; i < size * size; ++i) {
            double const slope = size <= 2 ? 0 : (i % (size / 2) < size / 4 ? x : -x);
            texels.push_back({float(.5 + .5 * slope), .5F, float(.5 + .5 * z), 1});
        }
    }
    data.bytes.resize(texels.size() * sizeof(Pixel));
    std::memcpy(data.bytes.data(), texels.data(), data.bytes.size());
    // Move one full period. The last two cases have identical maximum
    // gradients but very different coverage along the stripe axis.
    constexpr unsigned steps = 32;
    std::array const   footprints{Vec2{std::sqrt(8.F), std::sqrt(8.F)}, Vec2{4, 1}, Vec2{1, 4}};
    for (auto extent : footprints)
        for (unsigned i = 0; i <= steps; ++i)
            data.probes.push_back({1, 2, {float(i) * 4 / (8 * steps), .5F}, {extent[0] / 8, 0}, {0, extent[1] / 8}});
    auto const pixels = sample_texture(device, test::shader_assets(), data,
                                       {DXGI_FORMAT_R32G32B32A32_FLOAT, data.mips, data.bytes, L"Moving normal signal"});
    // Integral of the periodic indicator for the positive slope.
    auto const area = [](double t) {
        double const period = std::floor(t / 4);
        return 2 * period + std::min(t - 4 * period, 2.);
    };
    Vec const  light{std::sin(2 * tilt), 0, std::cos(2 * tilt)};
    auto const shade = [&](Vec n) { return specular(n, {0, 0, 1}, light, .25); };
    for (unsigned f = 0; f < footprints.size(); ++f) {
        double const width = footprints[f][0];
        double       energy = 0, error = 0, delta = 0, previous = 0;
        for (unsigned i = 0; i <= steps; ++i) {
            auto const   normal = test::read_pixel<Pixel>(pixels, f * (steps + 1) + i);
            double const t = double(i) * 4 / steps;
            double const positive = (area(t + width / 2) - area(t - width / 2)) / width;
            double const reference = std::lerp(shade({-x, 0, z}), shade({x, 0, z}), positive);
            // At LOD 1.5 the linear interpolation of mip 1 has a triangle
            // profile. Mip 2 contributes zero X for both long footprints.
            double const profile = std::clamp(2. - std::abs(t - 1.), 0., 2.) - 1.;
            double const slope = f == 0 ? .5 * x * (t < 3 ? profile : t - 4) : 0.;
            Vec const    expected = unit({slope, 0, z});
            for (unsigned c = 0; c < 3; ++c)
                ASSERT_NEAR(normal[c], expected[c], .003) << f << " step " << i;
            double const residual = shade({normal[0], normal[1], normal[2]}) - reference;
            if (i < steps) {
                energy += reference * reference;
                error += residual * residual;
            }
            if (i > 0)
                delta += (residual - previous) * (residual - previous);
            previous = residual;
        }
        std::cout << "TM1 moving " << width << "x" << footprints[f][1] << " NRMSE=" << std::sqrt(error / energy)
                  << " delta=" << std::sqrt(delta / energy) << '\n';
        EXPECT_TRUE(std::isfinite(error));
        if (f == 1)
            EXPECT_LT(delta, 1e-10);
        if (f == 2)
            EXPECT_GT(delta, .001 * energy);
    }
}

TEST(RendererTextureSamplingGpu, NormalXYHardwareControl) {
    using namespace assets;
    graphics::Device            device(test::validation());
    Fixture                     data;
    renderer::GpuTextureBinding binding{.flags = 2U};
    binding.uv_row0 = {1, 0, 0};
    binding.uv_row1 = {0, 1, 0};
    data.bindings.push_back(binding);
    // Sixteen different X codes in each block force a lossy BC4 palette.
    // XY always lies inside the disk. Use exactly the stored RG bytes at
    // every mip so this measurement excludes positive-Z reconstruction loss.
    core::RgbaImage image{8, 8, {}};
    for (unsigned i = 0; i < 64; ++i) {
        auto const index = i % 4 + 4 * (i / 8 % 4);
        image.pixels.insert(image.pixels.end(), {static_cast<std::uint8_t>(68 + 8 * index), 128, 255, 255});
    }
    auto const raw = build_texture_product(image, {TextureColorSpace::Linear, TextureCompression::None, true}, {.enabled = false});
    auto const bc = build_texture_product(image, {TextureColorSpace::Linear, TextureCompression::BC5, true}, {.enabled = false});
    std::vector<core::TextureMip> mips;
    std::vector<std::uint8_t>     rg;
    for (auto const& level : raw.mips) {
        auto const size = level.width;
        mips.push_back({size, size, size * 2, size, rg.size()});
        float const step = 1.F / size;
        for (unsigned y = 0; y < size; ++y)
            for (unsigned x = 0; x < size; ++x) {
                auto const offset = level.offset + level.row_bytes * y + 4 * x;
                rg.push_back(raw.bytes.at(offset));
                rg.push_back(raw.bytes.at(offset + 1));
                for (unsigned op : {0U, 2U})
                    data.probes.push_back({1, op, {(x + .5F) * step, (y + .5F) * step}, {step, 0}, {0, step}});
            }
    }
    auto const shaders = test::shader_assets();
    auto const control = sample_texture(device, shaders, data, {DXGI_FORMAT_R8G8_UNORM, mips, rg, L"TM1 RG8 control"});
    auto const encoded = sample_texture(device, shaders, data, renderer::texture_product_upload(bc, L"TM1 BC5"));
    using Pixel = std::array<float, 4>;
    for (auto const& level : mips) {
        double peak = 0, sum = 0;
        for (unsigned i = 0; i < level.width * level.height; ++i) {
            unsigned const sample = static_cast<unsigned>(level.offset) + 2 * i;
            auto const     xy = test::read_pixel<Pixel>(control, sample);
            for (unsigned c = 0; c < 2; ++c)
                ASSERT_NEAR(xy[c], rg.at(sample + c) / 255., 1e-5);
            for (auto const* pixels : {&control, &encoded}) {
                auto const   code = test::read_pixel<Pixel>(*pixels, sample);
                auto const   n = test::read_pixel<Pixel>(*pixels, sample + 1);
                double const x = 2. * code[0] - 1, y = 2. * code[1] - 1;
                ASSERT_NEAR(n[0], x, 1e-5);
                ASSERT_NEAR(n[1], y, 1e-5);
                ASSERT_NEAR(n[2], std::sqrt(1 - x * x - y * y), 1e-5);
            }
            auto const   a = test::read_pixel<Pixel>(control, sample + 1);
            auto const   b = test::read_pixel<Pixel>(encoded, sample + 1);
            double const chord = std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
            double const degrees = 360 * std::asin(chord * .5) / std::numbers::pi;
            peak = std::max(peak, degrees);
            sum += degrees;
        }
        std::cout << "TM1 RG8 vs BC5 size=" << level.width << " mean_deg=" << sum / (level.width * level.height) << " peak_deg=" << peak
                  << '\n';
        if (level.width == 8)
            EXPECT_GT(peak, 1.);
        if (level.width <= 2)
            EXPECT_LT(peak, .01);
    }
}

TEST(RendererTextureSamplingGpu, L1IndependentBC5Selectors) {
    // Each three-byte group is selectors 0..7, least significant bits first.
    // The two planes deliberately exercise opposite endpoint orderings.
    constexpr std::array<std::uint8_t, 16> block{255, 0, 0x88, 0xc6, 0xfa, 0x88, 0xc6, 0xfa, 51, 204, 0x88, 0xc6, 0xfa, 0x88, 0xc6, 0xfa};
    constexpr std::array<double, 8>        red{1, 0, 6. / 7, 5. / 7, 4. / 7, 3. / 7, 2. / 7, 1. / 7};
    constexpr std::array<double, 8>        green{.2, .8, .32, .44, .56, .68, 0, 1};
    Fixture                                data;
    renderer::GpuTextureBinding            binding{};
    binding.uv_row0 = {1, 0, 0};
    binding.uv_row1 = {0, 1, 0};
    data.bindings.push_back(binding);
    for (unsigned i = 0; i < 16; ++i)
        data.probes.push_back({1, 1, {(i % 4 + .5F) / 4, (i / 4 + .5F) / 4}, {}, {}});
    constexpr std::array mips{core::TextureMip{4, 4, 16, 1, 0}};
    graphics::Device     device(test::validation());
    const auto pixels = sample_texture(device, test::shader_assets(), data, {DXGI_FORMAT_BC5_UNORM, mips, block, L"BC5 selectors"});
    for (unsigned i = 0; i < 16; ++i) {
        const auto actual = test::read_pixel<std::array<float, 4>>(pixels, i);
        // Allow half a 1/64 interpolation step on the endpoint interval.
        // Endpoint and explicit zero/one selectors do not interpolate.
        const auto selector = i % 8;
        EXPECT_NEAR(actual[0], red[selector], selector < 2 ? 1e-6 : 1. / 128 + 1e-6) << i;
        EXPECT_NEAR(actual[1], green[selector], selector < 2 || selector >= 6 ? 1e-6 : .6 / 128 + 1e-6) << i;
        EXPECT_EQ(actual[2], 0);
        EXPECT_EQ(actual[3], 1);
    }
}
