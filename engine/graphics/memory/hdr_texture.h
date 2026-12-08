#pragma once

#include "engine/graphics/memory/texture_upload.h"
#include "engine/core/image_pixels.h"

#include <span>

namespace tajs::graphics {
// Builds an area-averaged linear mip chain. Values beyond half range use RGBA32F storage.
SampledTexture upload_hdr_texture(Device& device, core::LinearImage const& image, wchar_t const* name = nullptr);
// Uploads exactly the supplied levels, for prefiltered lighting with authored roughness mips.
SampledTexture upload_hdr_texture_mips(Device& device, std::span<core::LinearImage const> images, wchar_t const* name = nullptr);

// Reads an RGBA16F/32F mip in top-down RGBA order, restoring the supplied resource state.
core::LinearImage read_hdr_texture(Device& device, ID3D12Resource& resource, D3D12_RESOURCE_STATES current_state, unsigned mip = 0);
} // namespace tajs::graphics
