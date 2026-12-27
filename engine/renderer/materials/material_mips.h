#pragma once

#include "engine/assets/texture_product.h"
#include <chrono>
#include <future>
#include "engine/renderer/geometry/render_resources.h"

namespace tajs::renderer {
struct MaterialMipReader {
    unsigned requested;
    unsigned admitted;
};

// Render-thread state shared only by views of this immutable image and
// interpretation. A new asset gets a different stream, even at the same slot.
struct MaterialMipStream {
    assets::TextureProduct                product;
    std::future<assets::TextureProduct>   reload;
    std::weak_ptr<MaterialMipReader>      reload_reader;
    std::chrono::steady_clock::time_point last_upload{};
    graphics::SampledTexture              partial;
    std::size_t                           partial_bytes = 0;
    std::shared_ptr<RenderTexture const>  coarse, resident, pending;
    // A paused view may still hold a completed suffix through its descriptor.
    // Discover that exact image without prolonging its lifetime.
    std::weak_ptr<RenderTexture const>            retained;
    std::uint64_t                                 submission = 0;
    std::vector<std::weak_ptr<MaterialMipReader>> demands;

    [[nodiscard]] std::shared_ptr<MaterialMipReader> attach();
    [[nodiscard]] unsigned mip(RenderTexture const& texture) const {
        return static_cast<unsigned>(product.mips.size()) - texture.texture.mip_levels;
    }
};

inline constexpr unsigned coarse_material_extent = 64U;
// The base level of an immutable suffix spanning at most 64 texels per axis.
[[nodiscard]] unsigned coarse_material_mip(assets::TextureProduct const& product);
} // namespace tajs::renderer
