#pragma once

#include "engine/graphics/memory/texture_upload.h"

namespace tajs::assets {
struct TextureProduct;
}

namespace tajs::renderer {
// Creates a non-owning upload view of the prepared texture product.
graphics::SampledTextureUpload texture_product_upload(assets::TextureProduct const& product, wchar_t const* name = nullptr,
                                                      graphics::MemorySubsystem subsystem = graphics::MemorySubsystem::Materials);
} // namespace tajs::renderer
