#include "engine/renderer/visibility/visibility_geometry.h"

#include "engine/renderer/geometry/vertex_stream.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>

namespace tajs::renderer {
namespace {
// Shader-visible byte offsets into the combined buffer. Keep visibility-resolve.slang
// synchronized with this header and the native MeshVertex layout.
struct GeometryHeader {
    std::uint32_t vertices;
    std::uint32_t indices;
    std::uint32_t triangles;
    std::uint32_t vertex_stride;
    std::uint32_t previous_vertices;
    std::uint32_t previous_stride;
};
static_assert(sizeof(GeometryHeader) == 24U);
static_assert(offsetof(GeometryHeader, previous_vertices) == 16U);
static_assert(offsetof(assets::MeshVertex, position) == 0U);
static_assert(offsetof(assets::MeshVertex, normal) == 12U);
static_assert(offsetof(assets::MeshVertex, uv) == 24U);
static_assert(offsetof(assets::MeshVertex, tangent) == 32U);
static_assert(offsetof(assets::MeshVertex, uv1) == 48U);
static_assert(offsetof(assets::MeshVertex, color) == 56U);
static_assert(sizeof(assets::MeshVertex) == 72U);
} // namespace

PackedVisibilityGeometry::PackedVisibilityGeometry(std::span<std::shared_ptr<assets::MeshAsset const> const> sources,
                                                   std::span<Stream const>                                   streams)
    : direct_(true), sources_(sources.begin(), sources.end()) {
    static_assert(sizeof(Stream) == 32);
    if (streams.size() != sources.size() || streams.size_bytes() > UINT32_MAX)
        throw std::invalid_argument("Invalid resident geometry table.");
    auto const data = std::as_bytes(streams);
    headers_.assign(data.begin(), data.end());
    size_ = headers_.size();
    for (std::size_t i = 0; i < sources.size(); ++i)
        offsets_.emplace(sources[i].get(), static_cast<unsigned>(i * sizeof(Stream)));
}

std::uint64_t PackedVisibilityGeometry::required_bytes(assets::MeshAsset const& mesh, bool broadcast) {
    auto const prior = mesh.deformation_active && mesh.previous_pose_valid;
    return sizeof(GeometryHeader) +
           (broadcast ? mesh.vertices.size() * vertex_prefix + vertex_tail : std::span(mesh.vertices).size_bytes()) +
           std::span(mesh.indices).size_bytes() + (prior ? std::span(mesh.previous_positions).size_bytes() : 0U);
}

PackedVisibilityGeometry::PackedVisibilityGeometry(std::span<std::shared_ptr<assets::MeshAsset const> const> const meshes,
                                                   PackedVisibilityGeometry const* previous, std::size_t capacity,
                                                   BroadcastSet const& uniform) {
    std::vector<std::uint32_t> lengths;
    std::uint64_t              total = 0U;
    for (auto const& mesh : meshes) {
        if (!mesh || offsets_.contains(mesh.get())) {
            continue;
        }
        if (mesh->topology != assets::MeshTopology::Triangles || mesh->vertices.empty() || mesh->indices.empty() ||
            mesh->indices.size() % 3U != 0U || mesh->indices.size() / 3U >= 0x8000'0000ULL ||
            ((!previous || !previous->contains(*mesh)) &&
             std::ranges::any_of(mesh->indices, [&](auto const index) { return index >= mesh->vertices.size(); }))) {
            throw std::invalid_argument("Visibility geometry requires valid indexed triangles.");
        }
        bool const prior = mesh->deformation_active && mesh->previous_pose_valid;
        if (prior && (mesh->previous_positions.size() != mesh->vertices.size() ||
                      !std::ranges::all_of(mesh->previous_positions, [](auto const& point) {
                          return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
                      }))) {
            throw std::invalid_argument("Packed visibility history requires one finite previous position per vertex.");
        }
        auto const size = required_bytes(*mesh, uniform.contains(mesh.get()));
        if (size > std::numeric_limits<std::uint32_t>::max() - total) {
            throw std::length_error("Visibility geometry exceeds its 32-bit byte address space.");
        }
        offsets_.emplace(mesh.get(), static_cast<std::uint32_t>(sources_.size() * sizeof(GeometryHeader)));
        sources_.push_back(mesh);
        lengths.push_back(static_cast<std::uint32_t>(size - sizeof(GeometryHeader)));
        total += size;
    }
    size_ = static_cast<std::size_t>(total);
    // Keep metadata together so GPU publication only uploads one small range.
    auto                       cursor = static_cast<std::uint32_t>(sources_.size() * sizeof(GeometryHeader));
    std::vector<std::uint32_t> positions(sources_.size());
    if (previous && total <= capacity && capacity <= std::numeric_limits<std::uint32_t>::max()) {
        // Preserve surviving payloads. Queue ordering allows reuse of holes
        // after draws already submitted against the previous headers.
        struct Range {
            std::uint32_t start, end;
        };
        std::vector<Range>       live, gaps;
        std::vector<std::size_t> added;
        for (std::size_t i = 0; i < sources_.size(); ++i) {
            // If the header table grows into the first payload, relocate
            // that payload just like a newly admitted page.
            if (previous->contains(*sources_[i]) && previous->broadcast(*sources_[i]) == uniform.contains(sources_[i].get()) &&
                previous->payload_offset(*sources_[i]) >= cursor) {
                positions[i] = previous->payload_offset(*sources_[i]);
                live.push_back({positions[i], positions[i] + lengths[i]});
            } else {
                added.push_back(i);
            }
        }
        std::ranges::sort(live, {}, &Range::start);
        auto high = cursor;
        reuse_ = !live.empty();
        for (auto range : live) {
            if (range.start < high || range.end > capacity) {
                reuse_ = false;
                break;
            }
            if (range.start != high)
                gaps.push_back({high, range.start});
            high = range.end;
        }
        if (reuse_) {
            gaps.push_back({high, static_cast<std::uint32_t>(capacity)});
            std::ranges::sort(added, [&](auto a, auto b) { return lengths[a] > lengths[b]; });
            for (auto i : added) {
                auto gap = std::ranges::find_if(gaps, [&](auto r) { return r.end - r.start >= lengths[i]; });
                if (gap == gaps.end()) {
                    reuse_ = false;
                    break;
                }
                positions[i] = gap->start;
                gap->start += lengths[i];
                high = std::max(high, gap->start);
            }
            if (reuse_)
                size_ = high;
        }
    }
    headers_.reserve(cursor);
    for (std::size_t i = 0; i < sources_.size(); ++i) {
        auto const& mesh = sources_[i];
        if (reuse_)
            cursor = positions[i];
        bool const shared = uniform.contains(mesh.get());
        auto const stride = static_cast<unsigned>(shared ? vertex_prefix : sizeof(assets::MeshVertex));
        auto const vertex_size = mesh->vertices.size() * stride + (shared ? vertex_tail : 0U);
        auto const index_bytes = std::as_bytes(std::span(mesh->indices));

        bool const           prior = mesh->deformation_active && mesh->previous_pose_valid;
        GeometryHeader const header{.vertices = cursor,
                                    .indices = cursor + static_cast<std::uint32_t>(vertex_size),
                                    .triangles = static_cast<std::uint32_t>(mesh->indices.size() / 3U),
                                    .vertex_stride = stride,
                                    .previous_vertices = cursor + static_cast<std::uint32_t>(prior ? vertex_size + index_bytes.size() : 0U),
                                    .previous_stride = static_cast<std::uint32_t>(prior ? sizeof(DirectX::XMFLOAT3) : stride)};
        auto const           header_bytes = std::as_bytes(std::span(&header, 1U));
        headers_.insert(headers_.end(), header_bytes.begin(), header_bytes.end());
        cursor += static_cast<std::uint32_t>(vertex_size + index_bytes.size() +
                                             (prior ? mesh->previous_positions.size() * sizeof(DirectX::XMFLOAT3) : 0U));
    }
}

// CPU materialization for byte-level validation of the GPU layout.
std::vector<std::byte> PackedVisibilityGeometry::bytes() const {
    if (direct_)
        return headers_;
    std::vector<std::byte> packed;
    packed.resize(size_);
    std::ranges::copy(headers_, packed.begin());
    for (auto const& mesh : sources_) {
        auto destination = packed.begin() + payload_offset(*mesh);
        if (broadcast(*mesh)) {
            auto const count = mesh->vertices.size() * vertex_prefix + vertex_tail;
            pack_uniform_vertices({std::to_address(destination), count}, std::as_bytes(std::span(mesh->vertices)));
            destination += count;
        } else
            destination = std::ranges::copy(std::as_bytes(std::span(mesh->vertices)), destination).out;
        destination = std::ranges::copy(std::as_bytes(std::span(mesh->indices)), destination).out;
        if (mesh->deformation_active && mesh->previous_pose_valid)
            std::ranges::copy(std::as_bytes(std::span(mesh->previous_positions)), destination);
    }
    return packed;
}

bool PackedVisibilityGeometry::broadcast(assets::MeshAsset const& mesh) const {
    GeometryHeader header;
    std::memcpy(&header, headers_.data() + offset(mesh), sizeof(header));
    return (header.vertex_stride & 0x7fffffffU) == vertex_prefix;
}

std::uint32_t PackedVisibilityGeometry::payload_offset(assets::MeshAsset const& mesh) const {
    GeometryHeader header;
    std::memcpy(&header, headers_.data() + offset(mesh), sizeof(header));
    return header.vertices;
}

bool PackedVisibilityGeometry::contains(assets::MeshAsset const& mesh) const { return offsets_.contains(&mesh); }

std::uint32_t PackedVisibilityGeometry::offset(assets::MeshAsset const& mesh) const { return offsets_.at(&mesh); }
} // namespace tajs::renderer
