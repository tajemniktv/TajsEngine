#include "tests/support/environment.h"

#include "application/commands.h"
#include "engine/platform/subprocess.h"

#include <Windows.h>

#include <chrono>
#include <exception>
#include <format>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace tajs::test {

RuntimeOptions& runtime_options() {
    static RuntimeOptions options;
    return options;
}

std::filesystem::path shader_assets() { return application::runtime_assets(); }

std::filesystem::path fixtures() { return TAJS_TEST_FIXTURES; }

TestDirectory::TestDirectory() {
    auto const& options = runtime_options();
    auto const  requested = options.artifacts.empty() ? std::filesystem::temp_directory_path() / "TajsTests" : options.artifacts;
    std::filesystem::create_directories(requested);
    // Windows runners can supply an 8.3 TEMP alias. Project loading canonicalizes its root;
    // use the same path spelling for fixture setup, expected paths, and subsequent asset operations.
    auto const  root = std::filesystem::canonical(requested);
    auto const  stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    auto const* info = testing::UnitTest::GetInstance()->current_test_info();
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        auto candidate = root / std::format("{}-{}-{}-{}", info->test_suite_name(), GetCurrentProcessId(), stamp, attempt);
        if (std::filesystem::create_directory(candidate)) {
            path_ = std::move(candidate);
            return;
        }
    }
    throw std::runtime_error("Could not allocate a unique test artifact directory.");
}

TestDirectory::~TestDirectory() {
    if (std::uncaught_exceptions() || testing::Test::HasFailure() || !runtime_options().artifacts.empty()) {
        std::wcerr << L"Test artifacts: " << path_.native() << L'\n';
        return;
    }
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
}

bool execute_in_fresh_process() {
    auto const& options = runtime_options();
    if (options.isolated || (testing::UnitTest::GetInstance()->test_to_run_count() == 1 && GTEST_FLAG_GET(repeat) == 1))
        return false;
    auto const*               info = testing::UnitTest::GetInstance()->current_test_info();
    std::string const         name = std::format("{}.{}", info->test_suite_name(), info->name());
    std::vector<std::wstring> args{L"--test", L"--test-in-process", L"--gtest_repeat=1", L"--gtest_output=",
                                   L"--gtest_filter=" + std::wstring(name.begin(), name.end())};
    if (options.hardware)
        args.emplace_back(L"--test-hardware");
    if (options.validation == RuntimeOptions::Validation::Api)
        args.emplace_back(L"--test-validation=api");
    if (options.validation == RuntimeOptions::Validation::Gpu)
        args.emplace_back(L"--test-validation=gpu");
    if (!options.artifacts.empty()) {
        args.emplace_back(L"--test-artifacts");
        args.push_back(std::filesystem::absolute(options.artifacts).native());
    }
    auto const result =
        platform::run_process(application::executable_path(), args, std::filesystem::current_path(), std::chrono::minutes(10));
    if (result.timed_out || result.exit_code != 0) {
        throw std::runtime_error(std::format("Fresh process for {} {} (exit {}).\n{}", name, result.timed_out ? "timed out" : "failed",
                                             result.exit_code, result.output));
    }
    return true;
}

} // namespace tajs::test
