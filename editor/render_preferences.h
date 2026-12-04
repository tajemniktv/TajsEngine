#pragma once

#include <filesystem>

namespace tajs::editor {

struct RenderPreferences {
    unsigned shadow_technique = 0;
    bool ambient_occlusion = true;
    bool screen_reflections = false;
    float exposure_ev = 0;
    bool gpu_timings = true;
};

std::filesystem::path render_preferences_path();
RenderPreferences load_render_preferences(const std::filesystem::path &path);
void save_render_preferences(const std::filesystem::path &path, const RenderPreferences &preferences);

} // namespace tajs::editor
