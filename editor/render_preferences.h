#pragma once

#include <filesystem>

namespace tajs::editor {

struct EditorPreferences {
    static constexpr float default_camera_speed_mps = 4;
    bool gpu_timings = true;
    float camera_speed_mps = default_camera_speed_mps;
};

std::filesystem::path editor_preferences_path();
EditorPreferences load_editor_preferences(const std::filesystem::path &path);
void save_editor_preferences(const std::filesystem::path &path, const EditorPreferences &preferences);

} // namespace tajs::editor
