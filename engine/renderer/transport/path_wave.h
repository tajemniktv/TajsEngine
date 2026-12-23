#pragma once

#include <d3d12.h>
#include <wrl/client.h>

namespace tajs::renderer {
struct PathWave {
    using Pipeline = Microsoft::WRL::ComPtr<ID3D12PipelineState>;
    Pipeline generate, advance, traverse, shade, shadow, mesh_light, continuation, accumulate;
};
} // namespace tajs::renderer
