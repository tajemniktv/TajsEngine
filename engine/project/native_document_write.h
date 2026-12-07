#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace tajs::project {
// A revision-checked write of a project descriptor or Level. Empty destination removes a Level.
struct NativeDocumentWrite {
    std::filesystem::path      path;
    std::optional<std::string> expected_contents;
    std::string                contents;
    std::filesystem::path      previous_path{};
    bool                       copy_source = false;
};
} // namespace tajs::project
