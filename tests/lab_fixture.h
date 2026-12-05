#pragma once

#include <filesystem>

namespace tajs::test {

inline const std::filesystem::path lab_directory = TAJS_LAB_DIR;

inline auto lab_level(const char *name) { return lab_directory / "Content" / "Levels" / name; }

} // namespace tajs::test
