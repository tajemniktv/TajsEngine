#pragma once

#include "engine/assets/mesh_asset.h"

#include <cstddef>
#include <cstring>
#include <span>

namespace tajs::renderer {
// Static secondary UV and color may be broadcast from a single record.
// Bit equality preserves signed zero and all authored floating-point values.
inline constexpr unsigned vertex_prefix = offsetof(assets::MeshVertex, uv1);
inline constexpr unsigned vertex_tail = sizeof(assets::MeshVertex) - vertex_prefix;
static_assert(vertex_prefix == 48 && vertex_tail == 24);

inline bool uniform_vertex_tail(std::span<assets::MeshVertex const> vertices) {
    if (vertices.empty())
        return false;
    auto const bytes = std::as_bytes(vertices);
    for (std::size_t i = sizeof(assets::MeshVertex); i < bytes.size(); i += sizeof(assets::MeshVertex))
        if (std::memcmp(bytes.data() + vertex_prefix, bytes.data() + i + vertex_prefix, vertex_tail) != 0)
            return false;
    return true;
}

inline void pack_uniform_vertices(std::span<std::byte> out, std::span<std::byte const> in) noexcept {
    auto* dst = out.data();
    for (std::size_t i = 0; i < in.size(); i += sizeof(assets::MeshVertex)) {
        std::memcpy(dst, in.data() + i, vertex_prefix);
        dst += vertex_prefix;
    }
    std::memcpy(dst, in.data() + vertex_prefix, vertex_tail);
}
} // namespace tajs::renderer
