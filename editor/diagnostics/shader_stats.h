#pragma once

#include "engine/renderer/diagnostics/completed_frame.h"

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tajs::editor {
using ShaderStatRows = std::vector<std::pair<std::wstring, std::wstring>>;

struct ShaderStatsCache {
    std::wstring                                       unavailable;
    std::map<std::string, ShaderStatRows, std::less<>> variants;
};

// Immutable for the lifetime of the editor's staged shader package. No file
// access from panel paint and no GPU or compiler work during a viewport draw.
ShaderStatsCache load_shader_stats(std::filesystem::path const& shaders, std::string_view adapter, std::filesystem::path cache = {});
ShaderStatRows shader_stat_rows(ShaderStatsCache const& cache, renderer::CompletedRenderFrame const& frame, renderer::Stage stage);
} // namespace tajs::editor
