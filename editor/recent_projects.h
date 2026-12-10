#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace tajs::editor {
struct RecentProject {
    std::filesystem::path path;
    std::wstring          name;
};

std::vector<RecentProject> recent_projects();
void remember_project(std::filesystem::path const& path, std::wstring const& name) noexcept;
void forget_project(std::filesystem::path const& path);
} // namespace tajs::editor
