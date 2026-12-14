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
class GpuTimestamps;
}

namespace tajs::renderer {
// Repeated placement data is independent of every camera and shadow frustum.
// All outputs are immutable after the direct queue publishes this generation.
struct ParticleInstances {
    std::shared_ptr<scene::ParticleBatch const> source;
    InstanceData                                prototype;
    Microsoft::WRL::ComPtr<ID3D12Resource>      instances, bounds;
    std::shared_ptr<graphics::GpuTimestamps>    timer;
    std::uint64_t                               submission = 0;
    [[nodiscard]] std::optional<double> elapsed(graphics::Device& device) const;
};

struct GpuSurfaceInstance {
    DirectX::XMFLOAT4X4           previous_transform;
    std::array<std::uint32_t, 2U> entity_id;
    std::uint32_t                 has_previous;
    std::uint32_t                 geometry_offset = 0U;
};

// Owned by RenderResources and only touched on the render thread.
class ParticleInstanceBuilder {
public:
    ParticleInstanceBuilder(graphics::Device& device, std::filesystem::path const& shaders);
    [[nodiscard]] std::shared_ptr<ParticleInstances const> generate(std::shared_ptr<scene::ParticleBatch const> batch,
                                                                    InstanceData const& prototype, ParticleInstanceStatus& status,
                                                                    std::uint64_t* remaining = nullptr);
    // Recorded after visibility geometry is prepared. The caller owns a
    // separate history destination per view and command slot.
    void history(std::shared_ptr<ParticleInstances const> current, std::shared_ptr<ParticleInstances const> previous,
                 ID3D12Resource& output, unsigned geometry_offset) const;

private:
    graphics::Device&                                   device_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>         root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>         generate_, history_;
    std::vector<std::weak_ptr<ParticleInstances const>> active_;
};
} // namespace tajs::renderer
