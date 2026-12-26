#pragma once

#include "engine/renderer/geometry/scene.h"
#include "engine/renderer/geometry/particle_stats.h"
#include "engine/scene/particles.h"

#include <d3d12.h>
#include <wrl/client.h>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace tajs::graphics {
class Device;
class CommandQueue;
class GpuTimestamps;
}

namespace tajs::renderer {
// Repeated placement data is independent of every camera and shadow frustum.
// All outputs are immutable after the producing queue publishes this generation.
struct ParticleInstances {
    std::shared_ptr<scene::ParticleBatch const> source;
    InstanceData                                prototype;
    Microsoft::WRL::ComPtr<ID3D12Resource>      instances, bounds;
    std::shared_ptr<graphics::GpuTimestamps>    timer;
    std::uint64_t                               submission = 0;
    Microsoft::WRL::ComPtr<ID3D12Fence>         compute_fence;
    mutable bool                                dependency_enqueued = false;
    void publish_to_graphics(graphics::Device& device) const;
    [[nodiscard]] std::optional<double> elapsed(graphics::Device& device) const;
};

struct GpuSurfaceInstance {
    DirectX::XMFLOAT4X4           previous_transform;
    std::array<std::uint32_t, 2U> entity_id;
    std::uint32_t                 has_previous;
    std::uint32_t                 geometry_offset = 0U;
    std::uint32_t                 ray_source = ~0U;
};

// Owned by RenderResources and only touched on the render thread.
class ParticleInstanceBuilder {
public:
    ParticleInstanceBuilder(graphics::Device& device, std::filesystem::path const& shaders);
    ~ParticleInstanceBuilder();
    // Defer only while publishing independent resources. Call publish_to_graphics before any direct queue consumer.
    [[nodiscard]] std::shared_ptr<ParticleInstances const> generate(std::shared_ptr<scene::ParticleBatch const> batch,
                                                                    InstanceData const& prototype, ParticleInstanceStatus& status,
                                                                    std::uint64_t* remaining = nullptr, bool defer_dependency = false);
    // Recorded after visibility geometry is prepared. The caller owns a
    // separate history destination per view and command slot.
    void history(std::shared_ptr<ParticleInstances const> current, std::shared_ptr<ParticleInstances const> previous,
                 ID3D12Resource& output, unsigned geometry_offset) const;

private:
    std::unique_ptr<graphics::CommandQueue>             compute_;
    bool                                                compute_unavailable_ = false;
    graphics::Device&                                   device_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>         root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>         generate_, history_;
    std::vector<std::weak_ptr<ParticleInstances const>> active_;
};
} // namespace tajs::renderer
