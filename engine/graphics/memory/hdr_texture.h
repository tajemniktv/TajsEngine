#pragma once

#include "engine/graphics/memory/texture_upload.h"
#include "engine/platform/hdr_image.h"

namespace tajs::graphics
    {
    // Builds an area-averaged linear mip chain. Values beyond half range use RGBA32F storage.
    SampledTexture upload_hdr_texture(Device & device, const platform::LinearImage & image, const wchar_t * name = nullptr);

    // Reads an RGBA16F/32F mip in top-down RGBA order, restoring the supplied resource state.
    platform::LinearImage read_hdr_texture(
            Device &              device,
            ID3D12Resource &      resource,
            D3D12_RESOURCE_STATES current_state,
            unsigned              mip = 0
            );
    } // namespace tajs::graphics
