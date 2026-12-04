#pragma once

#include <d3dcommon.h>
#include <wrl/client.h>

#include <filesystem>

namespace tajs::graphics {

Microsoft::WRL::ComPtr<ID3DBlob> compile_shader(const std::filesystem::path &path, const char *entry,
                                                 const char *target);

} // namespace tajs::graphics
