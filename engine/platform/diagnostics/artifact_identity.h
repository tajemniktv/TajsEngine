#pragma once

#include <filesystem>
#include <string>

namespace tajs::platform::diagnostics {
std::string file_sha256(std::filesystem::path const& path);
std::string shader_sha256(std::filesystem::path const& path);
} // namespace tajs::platform::diagnostics
