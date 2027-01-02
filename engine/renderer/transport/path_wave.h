#pragma once

#include <d3d12.h>
#include <wrl/client.h>

namespace tajs::renderer {
struct PathWave {
    using Pipeline = Microsoft::WRL::ComPtr<ID3D12PipelineState>;
    struct Shading {
        Pipeline shade, shadow, mesh_light, continuation, accumulate;
    };
    Pipeline        generate, advance, traverse;
    Shading         shading;
    ID3D12Resource* inspection = nullptr;
};
} // namespace tajs::renderer
