#include "engine/renderer/visibility/visibility_geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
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

PackedVisibilityGeometry::PackedVisibilityGeometry(std::span<std::shared_ptr<assets::MeshAsset const> const> const meshes) {
    std::uint64_t total = 0U;
    for (auto const& mesh : meshes) {
        if (!mesh || offsets_.contains(mesh.get())) {
            continue;
        }
        if (mesh->topology != assets::MeshTopology::Triangles || mesh->vertices.empty() || mesh->indices.empty() ||
            mesh->indices.size() % 3U != 0U || mesh->indices.size() / 3U >= 0x8000'0000ULL ||
            std::ranges::any_of(mesh->indices, [&](auto const index) { return index >= mesh->vertices.size(); })) {
            throw std::invalid_argument("Visibility geometry requires valid indexed triangles.");
        }
        auto const vertex_bytes = std::as_bytes(std::span(mesh->vertices));
        auto const index_bytes = std::as_bytes(std::span(mesh->indices));
        bool const prior = mesh->deformation_active && mesh->previous_pose_valid;
        if (prior && (mesh->previous_positions.size() != mesh->vertices.size() ||
                      !std::ranges::all_of(mesh->previous_positions, [](auto const& point) {
                          return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
                      }))) {
            throw std::invalid_argument("Packed visibility history requires one finite previous position per vertex.");
        }
        auto const previous_bytes = prior ? mesh->previous_positions.size() * sizeof(DirectX::XMFLOAT3) : 0U;
        auto const size = sizeof(GeometryHeader) + static_cast<std::uint64_t>(vertex_bytes.size()) + index_bytes.size() + previous_bytes;
        if (size > std::numeric_limits<std::uint32_t>::max() - total) {
            throw std::length_error("Visibility geometry exceeds its 32-bit byte address space.");
        }
        offsets_.emplace(mesh.get(), static_cast<std::uint32_t>(total));
        sources_.push_back(mesh);
        total += size;
    }
    bytes_.reserve(static_cast<std::size_t>(total));
    for (auto const& mesh : sources_) {
        auto const           vertex_bytes = std::as_bytes(std::span(mesh->vertices));
        auto const           index_bytes = std::as_bytes(std::span(mesh->indices));
        auto const           base = offsets_.at(mesh.get());
        bool const           prior = mesh->deformation_active && mesh->previous_pose_valid;
        GeometryHeader const header{
            .vertices = base + static_cast<std::uint32_t>(sizeof(GeometryHeader)),
            .indices = base + static_cast<std::uint32_t>(sizeof(GeometryHeader) + vertex_bytes.size()),
            .triangles = static_cast<std::uint32_t>(mesh->indices.size() / 3U),
            .vertex_stride = static_cast<std::uint32_t>(sizeof(assets::MeshVertex)),
            .previous_vertices =
                base + static_cast<std::uint32_t>(sizeof(GeometryHeader) + (prior ? vertex_bytes.size() + index_bytes.size() : 0U)),
            .previous_stride = static_cast<std::uint32_t>(prior ? sizeof(DirectX::XMFLOAT3) : sizeof(assets::MeshVertex))};
        auto const header_bytes = std::as_bytes(std::span(&header, 1U));
        bytes_.insert(bytes_.end(), header_bytes.begin(), header_bytes.end());
        bytes_.insert(bytes_.end(), vertex_bytes.begin(), vertex_bytes.end());
        bytes_.insert(bytes_.end(), index_bytes.begin(), index_bytes.end());
        if (prior) {
            auto const previous_bytes = std::as_bytes(std::span(mesh->previous_positions));
            bytes_.insert(bytes_.end(), previous_bytes.begin(), previous_bytes.end());
        }
    }
}

bool PackedVisibilityGeometry::contains(assets::MeshAsset const& mesh) const { return offsets_.contains(&mesh); }

std::uint32_t PackedVisibilityGeometry::offset(assets::MeshAsset const& mesh) const { return offsets_.at(&mesh); }
} // namespace tajs::renderer
