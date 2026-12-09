#pragma once

#include "tests/support/assertions.h"

#include <gtest/gtest.h>

#include <filesystem>

namespace tajs::test {

struct RuntimeOptions {
    enum class Validation { Preset, Api, Gpu };

    bool                  hardware = false;
    bool                  isolated = false;
    Validation            validation = Validation::Preset;
    std::filesystem::path artifacts;
    std::filesystem::path diagnostics;
};

RuntimeOptions& runtime_options();
std::filesystem::path shader_assets();
std::filesystem::path fixtures();

// Keep failed artifacts and all artifacts from explicitly requested directories.
class TestDirectory {
public:
    TestDirectory();
    ~TestDirectory();
    TestDirectory(TestDirectory const&) = delete;
    TestDirectory& operator=(TestDirectory const&) = delete;

    std::filesystem::path const& path() const { return path_; }

private:
    std::filesystem::path path_;
};

// The clock and log contracts require a fresh process. CTest already provides one.
bool execute_in_fresh_process();

} // namespace tajs::test
