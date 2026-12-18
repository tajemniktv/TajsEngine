#pragma once

#include "engine/graphics/memory/static_upload.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/renderer/geometry/scene.h"
#include "engine/renderer/transport/ray_acceleration.h"
#include "engine/renderer/transport/ray_build_queue.h"

#include <filesystem>
#include <string_view>

namespace tajs::graphics {
class DescriptorHeap;
}

namespace tajs::renderer {
class RenderResources;
struct RenderRayGeometry;

enum class RayMeshFallback { None, SingleLeaf, CompressionSize, CompressionRange, CompressionEncoding, GpuAddressRange };
[[nodiscard]] std::string_view ray_mesh_fallback_name(RayMeshFallback reason);

struct RayMeshOwner {
    scene::EntityId entity;
    unsigned        primitive;
    unsigned        page = 0;
};

// One row per bound mesh. The first placement provides authored identity.
// Zero placements denotes a mesh retained by a shared atlas from another view.
struct RayMeshLayout {
    scene::EntityId           entity = 0;
    unsigned                  primitive = 0, placements = 0, cpu_root = 0, gpu_root = 0, triangles = 0;
    bool                      pose_atlas = false, gpu_built = false, gpu_refitted = false;
    scene::RayTraversalMethod traversal = scene::RayTraversalMethod::Binary;
    RayMeshFallback           fallback = RayMeshFallback::None;
    std::vector<RayMeshOwner> owners;
};

class RayScene {
public:
    struct Publication {
        std::unique_ptr<RayAcceleration::Transaction> transaction;
        bool                                          near_first = false;
        std::array<std::optional<unsigned>, 3>        counts;
        std::vector<std::byte>                        materials;
        std::vector<RayGpuInstance>                   remapped_instances;
        std::shared_ptr<RenderRayGeometry const>      geometry;
        std::shared_ptr<RenderRayGeometry const>      poses;
    };

    RayScene(RenderResources& resources, graphics::DescriptorHeap const& srvs, std::filesystem::path const& shaders);
    RayScene(RayScene const&) = delete;
    RayScene& operator=(RayScene const&) = delete;
    RayScene(RayScene&&) = default;
    [[nodiscard]] bool gpu_binary_active() const;
    [[nodiscard]] std::vector<RayMeshLayout> mesh_layouts(std::span<SceneInstance const> sections) const;
    std::optional<Publication> prepare(std::span<RayInstanceInput const> placements, std::span<InstanceData const> instances,
                                       std::vector<graphics::StaticBufferUpload>& uploads, SceneUploadStats& stats, bool split,
                                       scene::RayBuildSettings settings, bool defer);
    void cancel_atlas() { pending_atlas_.reset(); }
    void retiring_resources(Publication const& publication, std::vector<ID3D12Resource*>& resources) const;
    void publish(Publication publication, std::span<Microsoft::WRL::ComPtr<ID3D12Resource>> buffers);

    void invalidate() { ready_ = false; }
    [[nodiscard]] bool ready() const { return ready_; }
    // Only the scene and a single outstanding publication can own the tree.
    // Destroying a rejected publication restores the last queryable snapshot.
    [[nodiscard]] RayAcceleration const* prepared_acceleration() const {
        return ready_ && acceleration_.use_count() == 1 ? acceleration_.get() : nullptr;
    }
    [[nodiscard]] bool has_geometry() const { return ready_ && resources_.front() != nullptr; }

private:
    void bind_geometry();

    RenderResources&                                      render_resources_;
    graphics::Device&                                     graphics_;
    graphics::DescriptorHeap const&                       srvs_;
    std::filesystem::path                                 shaders_;
    std::shared_ptr<RayAcceleration>                      acceleration_ = std::make_shared<RayAcceleration>();
    std::shared_ptr<RayBuildQueue::AtlasTicket>           pending_atlas_;
    std::vector<std::byte>                                material_bytes_;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 3> resources_;
    std::shared_ptr<RenderRayGeometry const>              geometry_;
    std::shared_ptr<RenderRayGeometry const>              poses_;
    bool                                                  near_first_ = false;
    bool                                                  ready_ = false;
    bool                                                  published_once_ = false;
};
} // namespace tajs::renderer
