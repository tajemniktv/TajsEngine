#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace tajs::project {
// A revision-checked replacement of the project descriptor.
struct NativeDocumentWrite {
    std::filesystem::path      path;
    std::optional<std::string> expected_contents;
    std::string                contents;
};
} // namespace tajs::project
