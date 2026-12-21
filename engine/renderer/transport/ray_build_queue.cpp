#include "engine/core/tasks.h"
#include "engine/renderer/transport/ray_build_queue.h"

#include "engine/renderer/transport/ray_acceleration.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tajs::renderer {
void RayAtlasInput::include(std::shared_ptr<RayBlas const> const& blas) {
    if (blas && included.insert(blas.get()).second) {
        meshes.push_back(blas);
    }
}

namespace {
RayAtlasReason replace_mesh(RayAtlasInput const& input, PreparedRayAtlas& result) {
    if (input.repack != RayAtlasReason::None)
        return input.repack;
    if (!input.previous || (!input.partitioned && !input.morton))
        return RayAtlasReason::Builder;
    auto const& previous = *input.previous;
    if (previous.meshes().size() != input.meshes.size())
        return RayAtlasReason::Membership;
    bool const                                  compressed = input.traversal == scene::RayTraversalMethod::Compressed8;
    std::vector<PackedRayGeometry::Replacement> replacements;
    std::size_t                                 changed_triangles = 0;
    bool                                        animated = false;
    // Keep survivor roots stable even when placements are reordered. Incoming
    // meshes follow the source order. Reject the entire edit on any mismatch.
    auto incoming = input.meshes.begin();
    for (unsigned slot = 0; slot < previous.meshes().size(); ++slot) {
        auto const& old_mesh = *previous.meshes()[slot];
        if (input.included.contains(&old_mesh))
            continue;
        while (incoming != input.meshes.end() && previous.contains(**incoming))
            ++incoming;
        if (incoming == input.meshes.end())
            return RayAtlasReason::Membership;
        auto const& replacement = **incoming;
        animated |= old_mesh.refit_count() || replacement.refit_count();
        if (old_mesh.nodes().size() != replacement.nodes().size() || old_mesh.triangle_count() != replacement.triangle_count())
            return RayAtlasReason::Capacity;
        changed_triangles += old_mesh.triangle_count();
        if (compressed && (!input.previous_compressed || !input.previous_compressed->accepts_replacement(slot, old_mesh, replacement)))
            return RayAtlasReason::Topology;
        replacements.push_back({slot, *incoming++});
    }
    if (replacements.empty())
        return RayAtlasReason::Membership;
    // A large moving mesh may dominate the triangle count while many
    // unchanged BLASes remain. Preserve their nodes on compatible pose
    // updates. Retain the staging cutoff for rigid swaps and whole atlases.
    if (changed_triangles > previous.triangle_count() / 2U && (!animated || replacements.size() == previous.meshes().size()))
        return RayAtlasReason::Payload;
    auto next = std::make_shared<PackedRayGeometry const>(previous, replacements);
    // A changed pose may inherit only its own validated topology. A reset
    // must rebuild the GPU ordering even when capacities happen to match.
    if (animated && !gpu_bvh_can_refit(previous, *next))
        return RayAtlasReason::Animated;
    result.atlas = std::move(next);
    for (auto const& edit : replacements)
        result.changed.push_back(edit.slot);
    return RayAtlasReason::None;
}
} // namespace

PreparedRayAtlas RayAtlasInput::pack() const {
    PreparedRayAtlas result;
    auto&            atlas = result.atlas;
    result.reason = replace_mesh(*this, result);
    if (!atlas)
        atlas = std::make_shared<PackedRayGeometry const>(meshes);
    auto&      alternate = result.alternate;
    auto       nodes = atlas->nodes();
    bool const gpu = partitioned && gpu_bvh_supported(*atlas);
    if (gpu && traversal == scene::RayTraversalMethod::Compressed8) {
        bool const refit =
            previous_compressed && previous && gpu_bvh_can_refit(*previous, *atlas) && previous_compressed->accepts_bounds(*atlas);
        result.compressed = !result.changed.empty() || refit ? previous_compressed : std::make_shared<CompressedPartitions const>(*atlas);
    } else if (traversal != scene::RayTraversalMethod::Binary) {
        alternate = gpu_ray_nodes(*atlas, traversal);
        nodes = alternate.nodes;
    } else if (gpu) {
        result.partitions = ray_partitions(*atlas, result.changed);
    }
    // Determine actual layouts once per uploaded generation. Single-leaf
    // meshes need no traversal, even when a wide layout was requested.
    for (unsigned index = 0; index < atlas->meshes().size(); ++index) {
        auto const& mesh = atlas->meshes()[index];
        auto const  binary_root = atlas->root(*mesh);
        auto const& root = nodes[alternate.roots.empty() ? binary_root : alternate.roots.at(binary_root)];
        if (result.compressed ? result.compressed->meshes[index].mode == CompressedPartitions::Mode::SingleLeaf
                              : (root.right_or_count & ray_bvh_leaf_flag) != 0U) {
            ++result.single_leaves;
        } else if (result.compressed
                       ? !result.compressed->meshes[index].gpu()
                       : traversal != scene::RayTraversalMethod::Binary && gpu_ray_traversal(root) == scene::RayTraversalMethod::Binary) {
            ++result.binary_fallbacks;
        }
    }

    // Expanded records exist only in the pending GPU upload. A patch stages
    // just the edited mesh intervals, reading their immutable indexed sources.
    if (positions_only && ((!partitioned && !morton) || !gpu_bvh_supported(*atlas)))
        return result;
    auto const stride = separate ? ray_vertex_stride : sizeof(RayGeometryTriangle);
    auto       count = result.changed.empty() ? atlas->triangle_count() : std::size_t{};
    for (auto slot : result.changed)
        count += atlas->meshes()[slot]->triangle_count();
    result.positions.resize(count * stride);
    // Previous positions are part of the attribute stream. Check the packed
    // representation before carrying forward the predecessor's GPU buffer.
    bool const share_attributes =
        separate && !positions_only && !result.changed.empty() && std::ranges::all_of(result.changed, [&](unsigned slot) {
            return std::ranges::equal(previous->meshes()[slot]->triangles(), atlas->meshes()[slot]->triangles(),
                                      [](auto const& old, auto const& next) {
                                          auto const a = std::as_bytes(std::span(&old, 1)).subspan(ray_vertex_stride);
                                          auto const b = std::as_bytes(std::span(&next, 1)).subspan(ray_vertex_stride);
                                          return std::memcmp(a.data(), b.data(), ray_attribute_stride) == 0;
                                      });
        });
    if (separate && !positions_only && !share_attributes)
        result.attributes.resize(count * ray_attribute_stride);
    std::size_t dest = 0;
    auto const  append = [&](RayBlas const& mesh) {
        for (std::size_t index = 0; index < mesh.triangle_count(); ++index) {
            RayGeometryTriangle triangle{};
            if (positions_only) {
                auto const [a, b, c] = mesh.positions(index);
                triangle.a = a;
                triangle.b = b;
                triangle.c = c;
            } else {
                triangle = mesh.triangle(index);
            }
            auto const record = std::as_bytes(std::span(&triangle, 1));
            std::memcpy(result.positions.data() + dest * stride, record.data(), stride);
            if (!result.attributes.empty())
                std::memcpy(result.attributes.data() + dest * ray_attribute_stride, record.data() + ray_vertex_stride,
                            ray_attribute_stride);
            ++dest;
        }
    };
    if (result.changed.empty())
        for (auto const& mesh : atlas->meshes())
            append(*mesh);
    else
        for (auto slot : result.changed)
            append(*atlas->meshes()[slot]);
    return result;
}

bool RayBuildQueue::AtlasTicket::ready() const { return result.wait_for(std::chrono::seconds::zero()) == std::future_status::ready; }

bool RayBuildQueue::Ticket::ready() const { return result.wait_for(std::chrono::seconds::zero()) == std::future_status::ready; }

RayBuildQueue::RayBuildQueue() = default;
RayBuildQueue::~RayBuildQueue() {
    std::unique_lock lock(budget_->mutex);
    budget_->stopping = true;
    budget_->retired.wait(lock, [&] { return !budget_->running; });
}

std::shared_ptr<RayBuildQueue::Ticket> RayBuildQueue::submit(std::shared_ptr<assets::MeshAsset const> source,
                                                             scene::RayBuildMethod                    method) {
    if (!source || source->deformation_active || source->topology != assets::MeshTopology::Triangles) {
        throw std::invalid_argument("Background ray builds require a rigid triangle mesh.");
    }
    auto const bytes = std::span(source->vertices).size_bytes() + std::span(source->indices).size_bytes();
    return enqueue(bytes, Ticket{std::move(source), method, {}},
                   [](Ticket const& active) { return build_ray_blas(active.source, active.method); });
}

std::shared_ptr<RayBuildQueue::AtlasTicket> RayBuildQueue::submit_atlas(RayAtlasInput input) {
    std::size_t bytes = 0;
    for (auto const& mesh : input.meshes) {
        // Budget expanded staging even though the retained BLAS is indexed.
        bytes += mesh->nodes().size_bytes() + mesh->triangle_count() * sizeof(RayGeometryTriangle);
    }
    return enqueue(bytes, AtlasTicket{std::move(input), {}}, [](AtlasTicket const& active) { return active.input.pack(); });
}

template <class Job, class Build> std::shared_ptr<Job> RayBuildQueue::enqueue(std::size_t bytes, Job input, Build build) {
    std::unique_lock lock(budget_->mutex);
    // Count both BLAS and atlas jobs, including active work. A single
    // oversize job must be able to make progress on an otherwise empty queue.
    if (budget_->sources >= max_sources ||
        (budget_->sources && (budget_->bytes >= max_input_bytes || bytes > max_input_bytes - budget_->bytes))) {
        return {};
    }
    auto ticket = std::make_shared<Job>(std::move(input));
    using Output = std::invoke_result_t<Build, Job const&>;
    std::packaged_task<Output()> task([weak = std::weak_ptr(ticket), build]() -> Output {
        if (auto active = weak.lock()) {
            return build(*active);
        }
        return {};
    });
    ticket->result = task.get_future();
    if (!core::try_schedule(core::Priority::Background, [budget = budget_, bytes, task = std::move(task)]() mutable noexcept {
            {
                std::scoped_lock guard(budget->mutex);
                if (budget->stopping)
                    return;
                ++budget->running;
            }
            task();
            std::scoped_lock guard(budget->mutex);
            if (!--budget->running)
                budget->retired.notify_all();
            --budget->sources;
            budget->bytes -= bytes;
        }))
        return {};
    ++budget_->sources;
    budget_->bytes += bytes;
    return ticket;
}
} // namespace tajs::renderer
