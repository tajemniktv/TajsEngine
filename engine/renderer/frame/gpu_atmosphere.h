#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/scene/render_world.h"

#include <atomic>

namespace tajs::graphics {
class Device;
}
namespace tajs::renderer {
// Per renderer, ordered on the direct queue. No per-tick allocation or readback.
class GpuAtmosphere {
public:
    using Heap = graphics::DescriptorHeap;
    struct Pipelines {
        ID3D12PipelineState* transmittance;
        ID3D12PipelineState* scattering;
        ID3D12PipelineState* radiance;
        ID3D12PipelineState* filter;
    };
    void prepare(graphics::Device& graphics, Heap const& rtvs, Heap const& srvs);
    bool current(scene::EvaluatedEnvironment const& environment) const;
    void record(graphics::Device& device, ID3D12GraphicsCommandList& list, Heap const& rtvs, Heap const& srvs,
                scene::EvaluatedEnvironment const& environment, bool interactive, Pipelines pipelines);
    unsigned lighting_age() const { return age_; }

private:
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 4> targets_;
    std::optional<scene::EvaluatedEnvironment>            last_;
    unsigned                                              age_ = 0;
    std::shared_ptr<std::atomic_bool>                     interrupted_ = std::make_shared<std::atomic_bool>(false);
};
} // namespace tajs::renderer
