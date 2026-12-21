#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <optional>

namespace tajs::renderer {
struct ExposurePipelines {
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> meter, adapt;
};

// Immutable products for one device and shader directory. Each view retains
// its own pending compiler jobs, descriptors, command buffers and history.
struct ComputePipelineCache {
    using Pipeline = Microsoft::WRL::ComPtr<ID3D12PipelineState>;
    std::optional<Pipeline>                scalar_culling, wave_culling, page_requests;
    std::optional<std::array<Pipeline, 2>> depth_pyramid;
    std::optional<ExposurePipelines>       exposure;
};
} // namespace tajs::renderer
