#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/shaders/bytecode.h"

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

namespace {
namespace graphics = tajs::graphics;
using namespace tajs::graphics;
using Microsoft::WRL::ComPtr;
using Rgb = std::array<double, 3U>;
constexpr unsigned   width = 6144U, height = 19U;
constexpr double     pi = std::numbers::pi;
constexpr std::array phase_g{-0.99999994F, -.999F, -.9F, -.5F, -.000001F, 0.F, .000001F, .5F, .9F, .999F, .99999994F};

void require(bool condition, std::string const& text) {
    if (!condition)
        throw std::runtime_error(text);
}

void check(std::span<std::uint8_t const> bytes) {
    require(bytes.size() == width * height * 16U, "Volume helper readback layout mismatch.");
    auto const pixel = [&](unsigned x, unsigned y) {
        std::array<float, 4U> value{};
        std::memcpy(value.data(), bytes.data() + (y * width + x) * sizeof(value), sizeof(value));
        for (float channel : value)
            require(std::isfinite(channel), "Volume helper generated a nonfinite value.");
        return value;
    };
    double maximum_phase_mean_error = 0;
    for (unsigned row = 0U; row < phase_g.size(); ++row) {
        double const g = phase_g[row];
        double       mean = 0;
        for (unsigned x = 0U; x < width; ++x) {
            auto const  value = pixel(x, row);
            float const expected_xi = (static_cast<float>(x) + .5F) / static_cast<float>(width);
            require(value[3] >= std::nextafter(expected_xi, 0.F) && value[3] <= std::nextafter(expected_xi, 1.F),
                    "HG test input must preserve its stratum within one binary32 ULP.");
            // At g=-.999 near xi=1, one input ULP changes the inverse CDF by
            // about 3e-4. Compare the independent double-precision formula at
            // the exact float supplied to the shader, not a different ideal
            // rational stratum. The cosine/PDF tolerances remain unchanged.
            double const xi = value[3];
            double       cosine = 2 * xi - 1;
            if (g != 0) {
                double const ratio = (1 - g) * (1 + g) / ((1 - g) * (1 - xi) + (1 + g) * xi);
                cosine = (1 + g * g - ratio * ratio) / (2 * g);
            }
            require(std::abs(value[0] - cosine) < .00005 && std::abs(value[1] - 1) < .000003,
                    std::format("HG inverse CDF or normalized direction differs at g={}, sample {}.", g, x));
            double const denominator = g >= 0 ? (1 - g) * (1 - g) + 2 * g * (1 - value[0]) : (1 + g) * (1 + g) - 2 * g * (1 + value[0]);
            double const density = (1 - g) * (1 + g) / (4 * pi * denominator * std::sqrt(denominator));
            require(std::abs(value[2] - density) <= .002 * density, std::format("HG sampling density differs at g={}, sample {}.", g, x));
            mean += value[0];
        }
        maximum_phase_mean_error = std::max(maximum_phase_mean_error, std::abs(mean / width - g));
        require(std::abs(mean / width - g) < .0005, "HG mean cosine must recover the authored phase anisotropy.");
    }
    for (unsigned row = 0U; row < 7U; ++row) {
        Rgb const    sigma = row == 0U   ? Rgb{1, 1, 1}
                             : row == 1U ? Rgb{0, .5, 2}
                             : row == 2U ? Rgb{.3, .7, 2}
                             : row == 3U ? Rgb{0, 0, 0}
                             : row == 4U ? Rgb{1e-30F, 2e-30F, 0}
                             : row == 5U ? Rgb{1e30F, 5e29F, 2e30F}
                                         : Rgb{1, 2, 3};
        Rgb const    albedo = row == 0U ? Rgb{.8, .8, .8} : row == 6U ? Rgb{0, 0, 0} : Rgb{.3, .7, .95};
        double const maximum = row == 0U ? 2 : row == 4U ? 1e30F : row == 5U ? 1e-30F : 1.25;
        int const    active = row == 2U ? 1 : -1;
        Rgb          survived{}, scattered{};
        for (unsigned x = 0U; x < width; ++x) {
            auto const     actual = pixel(x, 11U + row);
            unsigned const channel = active >= 0 ? static_cast<unsigned>(active) : x % 3U;
            double const   xi = (static_cast<double>(x / 3U) + .5) / (width / 3U);
            double const   flight = sigma[channel] > 0 ? -std::log1p(-xi) / sigma[channel] : 1e300;
            bool const     collision = flight < maximum;
            double const   distance = std::min(flight, maximum);
            Rgb            transmittance{}, proposal{};
            double         density = 0;
            for (unsigned c = 0; c < 3U; ++c) {
                transmittance[c] = std::exp(-sigma[c] * distance);
                proposal[c] = transmittance[c] * (collision ? sigma[c] : 1);
                density += proposal[c] / 3;
            }
            if (active >= 0)
                density = proposal[channel];
            require(actual[3] == (collision ? 1.F : 0.F), "Free-flight event selected the wrong side of the boundary.");
            for (unsigned c = 0; c < 3U; ++c) {
                double const expected =
                    active >= 0 && c != channel ? 0 : (collision ? proposal[c] * albedo[c] : transmittance[c]) / density;
                require(std::abs(actual[c] - expected) < .00002,
                        std::format("RGB distance-mixture weight differs in row {}, sample {}, channel {}.", row, x, c));
                (collision ? scattered : survived)[c] += actual[c] / width;
            }
        }
        for (unsigned c = 0; c < 3U; ++c) {
            double const transmittance = active >= 0 && c != static_cast<unsigned>(active) ? 0 : std::exp(-sigma[c] * maximum);
            double const scatter_integral = active >= 0 && c != static_cast<unsigned>(active) ? 0 : albedo[c] * (1 - transmittance);
            require(std::abs(survived[c] - transmittance) < .0015 && std::abs(scattered[c] - scatter_integral) < .0015,
                    "Distance sampling must integrate both Beer survival and scattering collision probability.");
        }
    }
    for (unsigned x = 0U; x < width; ++x) {
        auto const   actual = pixel(x, 18U);
        double const rho = static_cast<double>(x) / (width - 1U);
        double const g = (static_cast<int>(x % 3U) - 1) * .75;
        Rgb const    multiple{rho * .7, rho * rho * .7, (1 - rho) * .7};
        for (unsigned c = 0U; c < 3U; ++c) {
            double const m = multiple[c];
            double const s = std::clamp(4.09712 + 4.20863 * m - std::sqrt(9.59217 + 41.6808 * m + 17.7126 * m * m), 0.0, 1.0);
            double const expected = m == 0 ? 0 : (1 - s * s) / (1 - g * s * s);
            require(actual[c] >= 0 && actual[c] <= 1 && std::abs(actual[c] - expected) < .00003,
                    "Multi-scatter to single-scatter albedo must preserve its black endpoint and bounded energy.");
        }
    }
    std::cout
        << "HG phase / inverse CDF, colored distance sampling, spectral conditionals and albedo mapping passed; maximum phase mean error "
        << maximum_phase_mean_error << ".\n";
}

void run(Device& device, std::filesystem::path const& assets) {
    DescriptorHeap heap(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1U, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                        L"Volume sampling test");
    auto           output =
        create_texture_2d(device.native(), width, height, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, L"Volume sampling statistics");
    D3D12_UNORDERED_ACCESS_VIEW_DESC view{.Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
    device.native().CreateUnorderedAccessView(output.Get(), nullptr, &view, heap.cpu(0U));
    D3D12_DESCRIPTOR_RANGE    range{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 1U};
    D3D12_ROOT_PARAMETER      parameter{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1U, &range}};
    D3D12_ROOT_SIGNATURE_DESC description{.NumParameters = 1U, .pParameters = &parameter};
    ComPtr<ID3DBlob>          serialized, error;
    graphics::check(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error),
                    "Serialize volume test root");
    ComPtr<ID3D12RootSignature> root;
    graphics::check(
        device.native().CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
        "Create volume test root");
    auto const                        bytecode = load_shader(assets / "VolumeSampling.dxil");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_description{.pRootSignature = root.Get(), .CS = {bytecode.data(), bytecode.size()}};
    ComPtr<ID3D12PipelineState>       pipeline;
    graphics::check(device.native().CreateComputePipelineState(&pipeline_description, IID_PPV_ARGS(&pipeline)),
                    "Create volume test pipeline");
    auto& list = device.begin();
    auto* descriptors = heap.native();
    list.SetDescriptorHeaps(1U, &descriptors);
    list.SetComputeRootSignature(root.Get());
    list.SetComputeRootDescriptorTable(0U, heap.gpu(0U));
    list.SetPipelineState(pipeline.Get());
    list.Dispatch(width / 64U, height, 1U);
    device.submit(true);
    check(device.read_texture_2d(*output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
}
} // namespace

int wmain(int count, wchar_t** arguments) try {
    if (count < 2)
        throw std::invalid_argument("Expected the staged shader directory.");
    bool hardware = false, validate = false;
    for (int i = 2; i < count; ++i) {
        hardware |= std::wstring_view(arguments[i]) == L"--hardware";
        validate |= std::wstring_view(arguments[i]) == L"--validate";
    }
    Device device(!hardware, validate ? ValidationMode::Gpu : ValidationMode::Default);
    run(device, arguments[1]);
    return 0;
} catch (std::exception const& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
