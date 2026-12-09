#include "engine/graphics/shaders/bytecode.h"
#include "engine/core/log.h"
#include "engine/core/diagnostics/diagnostics.h"

#include <fstream>
#include <stdexcept>

namespace tajs::graphics {
std::vector<std::byte> load_shader(std::filesystem::path const& path) {
    TAJS_PROFILE_SCOPE_CATEGORY("Shader.Bytecode.Read", diagnostics::Category::Shader);
    diagnostics::Scope detail("Shader.Bytecode.File", diagnostics::Category::Shader);
    detail.detail(path.filename().string());
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    auto const    length = static_cast<std::streamoff>(input.tellg());
    if (length <= 0) {
        core::log_path(core::LogLevel::Error, "shaders", "Could not open shader bytecode", path);
        throw std::runtime_error("Could not open shader bytecode " + path.filename().string() + ".");
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(length));
    if (input.seekg(0).fail() || input.read(reinterpret_cast<char*>(bytes.data()), length).fail()) {
        core::log_path(core::LogLevel::Error, "shaders", "Could not read shader bytecode", path);
        throw std::runtime_error("Could not read shader bytecode " + path.filename().string() + ".");
    }
    return bytes;
}
} // namespace tajs::graphics
