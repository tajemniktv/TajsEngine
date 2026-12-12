#include "application/commands.h"

#include "tests/support/environment.h"

#include <cstdlib>
#include <iostream>
#include <string_view>
#include <vector>

int tajs::application::run_native_tests(int argc, wchar_t** argv) {
    auto&                 options = test::runtime_options();
    std::vector<wchar_t*> framework_args{argv[0]};
    for (int i = 1; i < argc; ++i) {
        std::wstring_view const flag(argv[i]);
        if (flag == L"--test") {
            continue;
        } else if (flag == L"--test-warp") {
            options.hardware = false;
        } else if (flag == L"--test-hardware") {
            options.hardware = true;
        } else if (flag == L"--test-validation=api") {
            options.validation = test::RuntimeOptions::Validation::Api;
        } else if (flag == L"--test-validation=gpu") {
            options.validation = test::RuntimeOptions::Validation::Gpu;
        } else if (flag == L"--test-artifacts" || flag == L"--test-diagnostics") {
            if (++i == argc || !argv[i][0] || std::wstring_view(argv[i]).starts_with(L"--")) {
                std::cerr << "Test artifact and diagnostics options require a directory.\n";
                return 2;
            }
            auto& destination = flag == L"--test-artifacts" ? options.artifacts : options.diagnostics;
            destination = argv[i];
        } else if (flag == L"--test-in-process") {
            options.isolated = true;
        } else {
            framework_args.push_back(argv[i]);
        }
    }
    auto framework_argc = static_cast<int>(framework_args.size());
    framework_args.push_back(nullptr);
    if (options.isolated) {
        // CTest or the parent batch already selected this exact case.
        for (auto const* name : {"GTEST_TOTAL_SHARDS", "GTEST_SHARD_INDEX", "GTEST_SHARD_STATUS_FILE"}) {
            if (_putenv_s(name, "") != 0) {
                std::cerr << "Could not reset GoogleTest shard state for an isolated case.\n";
                return 2;
            }
        }
    }
    testing::InitGoogleTest(&framework_argc, framework_args.data());
    for (int i = 1; i < framework_argc; ++i) {
        std::wstring_view const flag(framework_args[i]);
        if (flag != L"--help" && flag != L"-h" && flag != L"-?" && flag != L"/?") {
            std::wcerr << L"Unrecognized test option: " << flag << L'\n';
            return 2;
        }
    }
    return RUN_ALL_TESTS();
}
