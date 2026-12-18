#pragma once

#include "engine/assets/texture_product.h"
#include <future>
#include "engine/renderer/geometry/render_resources.h"

namespace tajs::renderer {
// Render-thread state shared only by views of this immutable image and
// interpretation. A new asset gets a different stream, even at the same slot.
struct MaterialMipStream {
    assets::TextureProduct product;
    // Mip offsets remain relative to the complete product. Large RGBA8
    // level zero is recoverable from the immutable encoded image.
    std::size_t                          omitted_bytes = 0;
    std::future<platform::RgbaImage>     decoding;
    std::shared_ptr<RenderTexture const> coarse, resident, pending;
    std::uint64_t                        submission = 0;
    std::vector<std::weak_ptr<unsigned>> demands;

    [[nodiscard]] std::shared_ptr<unsigned> attach();
    [[nodiscard]] unsigned mip(RenderTexture const& texture) const {
        return static_cast<unsigned>(product.mips.size()) - texture.texture.mip_levels;
    }
};

inline constexpr unsigned coarse_material_extent = 64U;
// The base level of an immutable suffix spanning at most 64 texels per axis.
[[nodiscard]] unsigned coarse_material_mip(assets::TextureProduct const& product);
} // namespace tajs::renderer
