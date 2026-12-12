#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace tajs::platform::diagnostics {
struct FailureBundle {
    // Empty unless export finished. Recent scene context can still be available
    // when the destination is unwritable.
    std::filesystem::path session_file;
    std::string           scene_context;
};

// Best-effort local capture. Never waits for GPU completion or uploads data.
[[nodiscard]] FailureBundle write_failure_bundle(std::filesystem::path const& new_directory, std::string_view error,
                                                 bool include_scene_context = false) noexcept;
} // namespace tajs::platform::diagnostics
