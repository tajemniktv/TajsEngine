#pragma once

#include <d3d12.h>
#include <span>

namespace tajs::graphics {
// All textures are independent, with identical usage on both sides of this dependency.
void transition_textures(ID3D12GraphicsCommandList& list, std::span<ID3D12Resource* const> textures, D3D12_RESOURCE_STATES before,
                         D3D12_RESOURCE_STATES after);
}
