#pragma once

#include "engine/assets/mesh_asset.h"

#include <span>
#include <unordered_map>

namespace tajs::renderer {
// One immutable, shared geometry generation. The buffer retains the native indexed
// vertex layout and primitive order; no ray acceleration structure is required.
class PackedVisibilityGeometry {
public:
    explicit PackedVisibilityGeometry(std::span<std::shared_ptr<assets::MeshAsset const> const> meshes);

    [[nodiscard]] bool contains(assets::MeshAsset const& mesh) const;
    [[nodiscard]] std::uint32_t offset(assets::MeshAsset const& mesh) const;
    [[nodiscard]] std::span<std::byte const> headers() const { return headers_; }
    [[nodiscard]] std::size_t size() const { return size_; }
    [[nodiscard]] auto const& sources() const { return sources_; }
    [[nodiscard]] std::vector<std::byte> bytes() const;

private:
    std::vector<std::shared_ptr<assets::MeshAsset const>>       sources_;
    std::unordered_map<assets::MeshAsset const*, std::uint32_t> offsets_;
    std::vector<std::byte>                                      headers_;
    std::size_t                                                 size_ = 0;
};
} // namespace tajs::renderer
