#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace tajs::scene {
class ProjectAuthoringSession;

enum class ContentFileAction { Open, CreateFolder, Rename, Move, Duplicate, Delete };
enum class ContentFileOutcome { Unchanged, Open, Changed, RelocatedFolder };

struct ContentFileEdit {
    ContentFileAction           action;
    std::filesystem::path       path;
    std::filesystem::path       destination;
    std::optional<std::wstring> input;
};

struct ContentFileResult {
    ContentFileOutcome    outcome;
    std::filesystem::path path{};
    std::filesystem::path destination{};
};

// Ordinary content operations reject native document files. Folder relocations
// that may contain them use the project session's native transaction path.
[[nodiscard]] ContentFileResult edit_content_file(ProjectAuthoringSession& session, ContentFileEdit const& edit);
[[nodiscard]] std::filesystem::path content_file_name(std::optional<std::wstring> const& input);
} // namespace tajs::scene
