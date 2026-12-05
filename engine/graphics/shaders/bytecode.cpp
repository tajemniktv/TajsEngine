#include "engine/graphics/shaders/bytecode.h"
#include "engine/core/log.h"

#include <fstream>
#include <stdexcept>

namespace tajs::graphics
    {
    std::vector <std::byte> load_shader(const std::filesystem::path & path)
        {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        const auto    length = static_cast <std::streamoff>(input . tellg());
        if (length <= 0)
            {
            core::log_path(core::LogLevel::Error, "shaders", "Could not open shader bytecode", path);
            throw std::runtime_error("Could not open shader bytecode " + path . filename() . string() + ".");
            }
        std::vector <std::byte> bytes(static_cast <std::size_t>(length));
        input . seekg(0);
        if (!input . read(reinterpret_cast <char *>(bytes . data()), length))
            {
            core::log_path(core::LogLevel::Error, "shaders", "Could not read shader bytecode", path);
            throw std::runtime_error("Could not read shader bytecode " + path . filename() . string() + ".");
            }
        return bytes;
        }
    } // namespace tajs::graphics
