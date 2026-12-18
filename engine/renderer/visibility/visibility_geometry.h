#pragma once

#include "engine/assets/mesh_asset.h"

#include <span>
#include <unordered_map>
#include <unordered_set>

namespace tajs::renderer {
// One immutable address map per visibility generation. Each header describes
// the indexed raster stream's stride and preserves its primitive order.
class PackedVisibilityGeometry {
public:
    struct Stream {
        unsigned vertex_offset, index_offset, triangles, stride;
        // Full-stride animated vertices have no broadcast tail. Reuse its
        // offset for their previous XYZ stream (including GPU morph subranges).
        unsigned vertices, indices, tail_or_previous_offset, previous_descriptor = 0;
    };
    PackedVisibilityGeometry(std::span<std::shared_ptr<assets::MeshAsset const> const> sources, std::span<Stream const> streams);
    [[nodiscard]] bool direct() const { return direct_; }
    using BroadcastSet = std::unordered_set<assets::MeshAsset const*>;
    [[nodiscard]] static std::uint64_t required_bytes(assets::MeshAsset const& mesh, bool broadcast = false);
    [[nodiscard]] bool broadcast(assets::MeshAsset const& mesh) const;
    explicit PackedVisibilityGeometry(std::span<std::shared_ptr<assets::MeshAsset const> const> meshes,
                                      PackedVisibilityGeometry const* previous = nullptr, std::size_t capacity = 0,
                                      BroadcastSet const& uniform = {});
    [[nodiscard]] bool reuses_buffer() const { return reuse_; }
    [[nodiscard]] std::uint32_t payload_offset(assets::MeshAsset const& mesh) const;

    [[nodiscard]] bool contains(assets::MeshAsset const& mesh) const;
    [[nodiscard]] std::uint32_t offset(assets::MeshAsset const& mesh) const;
    [[nodiscard]] std::span<std::byte const> headers() const { return headers_; }
    [[nodiscard]] std::size_t size() const { return size_; }
    [[nodiscard]] auto const& sources() const { return sources_; }
    [[nodiscard]] std::vector<std::byte> bytes() const;

private:
    bool                                                        direct_ = false;
    bool                                                        reuse_ = false;
    std::vector<std::shared_ptr<assets::MeshAsset const>>       sources_;
    std::unordered_map<assets::MeshAsset const*, std::uint32_t> offsets_;
    std::vector<std::byte>                                      headers_;
    std::size_t                                                 size_ = 0;
};
} // namespace tajs::renderer
