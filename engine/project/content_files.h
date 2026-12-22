#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace tajs::scene {
class ProjectAuthoringSession;

enum class ContentFileAction { Open, CreateFolder, Rename, Move, Duplicate, Delete };
enum class ContentFileOutcome { Unchanged, Open, Changed, Relocated };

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

// Loose originals and folders can both affect saved import groups.
// Route their relocation through the project authoring session.
[[nodiscard]] ContentFileResult edit_content_file(ProjectAuthoringSession& session, ContentFileEdit const& edit);
[[nodiscard]] std::filesystem::path content_file_name(std::optional<std::wstring> const& input);
} // namespace tajs::scene
