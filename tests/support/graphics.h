#pragma once

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/shaders/bytecode.h"
#include "tests/support/environment.h"

#include <cstring>
#include <span>
#include <type_traits>

namespace tajs::test {

inline bool use_warp() { return !runtime_options().hardware; }

inline graphics::ValidationMode validation(graphics::ValidationMode preset = graphics::ValidationMode::Default) {
    switch (runtime_options().validation) {
        case RuntimeOptions::Validation::Api:
            return graphics::ValidationMode::Api;
        case RuntimeOptions::Validation::Gpu:
            return graphics::ValidationMode::Gpu;
        default:
            return preset;
    }
}

inline Microsoft::WRL::ComPtr<ID3D12PipelineState> compute_pipeline(graphics::Device& device, ID3D12RootSignature& root,
                                                                    std::filesystem::path const& shader) {
    auto const                        code = graphics::load_shader(shader);
    D3D12_COMPUTE_PIPELINE_STATE_DESC description{};
    description.pRootSignature = &root;
    description.CS = {code.data(), code.size()};
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;
    graphics::check(device.native().CreateComputePipelineState(&description, IID_PPV_ARGS(&pipeline)), "Create test compute pipeline");
    return pipeline;
}

template <class Pixel> Pixel read_pixel(std::span<std::uint8_t const> bytes, std::size_t index) {
    static_assert(std::is_trivially_copyable_v<Pixel>);
    require(index < bytes.size() / sizeof(Pixel), "Pixel index exceeds the readback.");
    Pixel pixel;
    std::memcpy(&pixel, bytes.data() + index * sizeof(Pixel), sizeof(Pixel));
    return pixel;
}

} // namespace tajs::test
