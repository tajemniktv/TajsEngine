#pragma once

#include "engine/renderer/transport/ray_layout.h"
#include "engine/renderer/transport/ray_atlas_update.h"

#include <array>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_set>

namespace tajs::renderer {
struct PreparedRayAtlas {
    std::shared_ptr<PackedRayGeometry const>    atlas;
    PackedGpuRayNodes                           alternate;
    RayPartitions                               partitions;
    std::shared_ptr<CompressedPartitions const> compressed;
    std::vector<std::byte>                      positions, attributes;
    unsigned                                    single_leaves = 0, binary_fallbacks = 0;
    std::optional<unsigned>                     changed;
    RayAtlasReason                              reason = RayAtlasReason::Initial;

    [[nodiscard]] std::span<RayGeometryTriangle const> upload_triangles() const {
        return changed ? atlas->triangles().subspan(atlas->first_triangle(*changed), atlas->meshes()[*changed]->triangles().size())
                       : atlas->triangles();
    }

    [[nodiscard]] std::span<RayBvhNode const> nodes() const {
        return alternate.nodes.empty() ? atlas->nodes() : std::span<RayBvhNode const>(alternate.nodes);
    }
    [[nodiscard]] std::span<std::byte const> triangle_bytes() const {
        return positions.empty() ? std::as_bytes(upload_triangles()) : std::span<std::byte const>(positions);
    }
};

struct RayAtlasInput {
    std::vector<std::shared_ptr<RayBlas const>> meshes{};
    std::unordered_set<RayBlas const*>          included{};
    scene::RayTraversalMethod                   traversal = scene::RayTraversalMethod::Binary;
    bool                                        separate = false;
    bool                                        partitioned = false;
    // Immutable CPU data only. The publication owner resolves GPU storage
    // after accepting the completed ticket for its current generation.
    std::shared_ptr<PackedRayGeometry const>    previous{};
    std::shared_ptr<CompressedPartitions const> previous_compressed{};
    RayAtlasReason                              repack = RayAtlasReason::Initial;

    void include(std::shared_ptr<RayBlas const> const& blas);
    [[nodiscard]] PreparedRayAtlas pack() const;
};

// Workers receive immutable CPU data only. Views share mesh and atlas tickets.
// Dropping the last reference cancels queued work without blocking the caller.
class RayBuildQueue {
public:
    using Result = std::shared_ptr<RayBlas const>;
    struct Ticket {
        std::shared_ptr<assets::MeshAsset const> source;
        scene::RayBuildMethod                    method;
        std::future<Result>                      result;
        [[nodiscard]] bool ready() const;
    };

    struct AtlasTicket {
        RayAtlasInput                 input;
        std::future<PreparedRayAtlas> result;
        [[nodiscard]] bool ready() const;
    };

    RayBuildQueue();
    ~RayBuildQueue();
    // A null result applies backpressure. Retry on the next presentation tick.
    [[nodiscard]] std::shared_ptr<Ticket> submit(std::shared_ptr<assets::MeshAsset const> source, scene::RayBuildMethod method);
    [[nodiscard]] std::shared_ptr<AtlasTicket> submit_atlas(RayAtlasInput input);
    static constexpr std::size_t max_sources = 256;
    static constexpr std::size_t max_input_bytes = 16U * 1024U * 1024U;

private:
    struct Pending {
        std::move_only_function<void()> execute;
        std::size_t                     bytes;
    };
    template <class Job, class Build> std::shared_ptr<Job> enqueue(std::size_t bytes, Job input, Build build);
    void run(std::stop_token stop);

    std::mutex                  mutex_;
    std::condition_variable_any wake_;
    std::deque<Pending>         pending_;
    std::size_t                 sources_ = 0;
    std::size_t                 bytes_ = 0;
    // Join before releasing the waiting queue and the synchronization objects.
    std::array<std::jthread, 2> workers_;
};
} // namespace tajs::renderer
