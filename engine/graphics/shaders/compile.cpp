#include "engine/graphics/shaders/compile.h"

#include "engine/graphics/d3d12/device.h"

#include <d3dcompiler.h>

#include <stdexcept>

namespace tajs::graphics {

Microsoft::WRL::ComPtr<ID3DBlob> compile_shader(const std::filesystem::path &path, const char *entry,
                                                 const char *target) {
    Microsoft::WRL::ComPtr<ID3DBlob> shader, errors;
    const HRESULT result = D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                             entry, target, D3DCOMPILE_ENABLE_STRICTNESS, 0, &shader, &errors);
    if (FAILED(result) && errors) {
        throw std::runtime_error(static_cast<const char *>(errors->GetBufferPointer()));
    }
    check(result, "Compile viewer shader");
    return shader;
}

} // namespace tajs::graphics
