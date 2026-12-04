#pragma once

#include <filesystem>

namespace tajs::editor {

struct EditorPreferences {
    bool gpu_timings = true;
};

std::filesystem::path editor_preferences_path();
EditorPreferences load_editor_preferences(const std::filesystem::path &path);
void save_editor_preferences(const std::filesystem::path &path, const EditorPreferences &preferences);

} // namespace tajs::editor
