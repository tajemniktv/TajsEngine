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
    [[nodiscard]] std::span<std::byte const> bytes() const { return bytes_; }

private:
    std::vector<std::shared_ptr<assets::MeshAsset const>>       sources_;
    std::unordered_map<assets::MeshAsset const*, std::uint32_t> offsets_;
    std::vector<std::byte>                                      bytes_;
};
} // namespace tajs::renderer
