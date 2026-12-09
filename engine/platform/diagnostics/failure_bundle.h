#pragma once

#include <filesystem>
#include <string_view>

namespace tajs::platform::diagnostics {
// Best-effort local capture; never requests GPU completion or uploads data.
// Returns false if the directory cannot be created or the bounded recorder cannot
// be serialized. A failure bundle is not an OS dump or complete process memory.
bool write_failure_bundle(std::filesystem::path const& new_directory, std::string_view error) noexcept;
} // namespace tajs::platform::diagnostics
