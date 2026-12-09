#include "engine/platform/diagnostics/process_dump.h"

#include <nlohmann/json.hpp>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
std::uint64_t number(std::wstring_view value, std::uint64_t maximum) {
    if (value.empty() || value.size() > 20 || value.find_first_not_of(L"0123456789") != value.npos) {
        throw std::invalid_argument("Expected a positive integer");
    }
    auto parsed = std::stoull(std::wstring(value));
    if (!parsed || parsed > maximum)
        throw std::invalid_argument("Integer exceeds supported limits");
    return parsed;
}
std::string path_text(std::filesystem::path const& path) {
    auto value = path.generic_u8string();
    return {reinterpret_cast<char const*>(value.data()), value.size()};
}
}

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc == 1 || std::wstring_view(argv[1]) == L"--help") {
            std::cout << "TajsProcessDump --pid ID --output NEW_DIRECTORY [--full-memory] [--max-mib 256] [--timeout-ms 30000]\n"
                         "Explicitly collects a user-mode dump from another process. The target may pause during collection.\n"
                         "No elevation, GPU capture, automatic upload, or synthetic exception context.\n";
            return 0;
        }
        tajs::platform::diagnostics::ProcessDumpRequest request;
        for (int i = 1; i < argc; ++i) {
            std::wstring_view flag(argv[i]);
            if (flag == L"--full-memory") {
                request.full_memory = true;
                continue;
            }
            if (++i == argc)
                throw std::invalid_argument("Missing argument value");
            if (flag == L"--pid")
                request.process_id = static_cast<std::uint32_t>(number(argv[i], (std::numeric_limits<std::uint32_t>::max)()));
            else if (flag == L"--output")
                request.directory = std::filesystem::absolute(argv[i]);
            else if (flag == L"--max-mib")
                request.maximum_bytes = number(argv[i], 65536) * 1024 * 1024;
            else if (flag == L"--timeout-ms")
                request.timeout_ms = static_cast<std::uint32_t>(number(argv[i], 600000));
            else
                throw std::invalid_argument("Unknown process-dump option");
        }
        auto const     result = tajs::platform::diagnostics::write_process_dump(request);
        nlohmann::json report = {{"schema_version", 1},
                                 {"kind", "tajs_process_dump"},
                                 {"process_id", request.process_id},
                                 {"image_path", path_text(result.image_path)},
                                 {"process_creation_filetime", result.process_creation_filetime},
                                 {"complete", result.complete},
                                 {"canceled", result.canceled},
                                 {"error", result.error},
                                 {"flags", result.flags},
                                 {"bytes", result.bytes},
                                 {"byte_limit", request.maximum_bytes},
                                 {"timeout_ms", request.timeout_ms},
                                 {"timeout_scope", "cooperative DbgHelp callbacks; not a hard wall-clock deadline"},
                                 {"begin_qpc", result.begin_qpc},
                                 {"end_qpc", result.end_qpc},
                                 {"qpc_frequency", result.qpc_frequency},
                                 {"dump", path_text(result.dump_path)},
                                 {"reason", result.reason},
                                 {"gpu_measurements_performed", false}};
        auto           text = report.dump(2);
        std::ofstream  output(request.directory / L"dump.json", std::ios::binary);
        output.exceptions(std::ios::badbit | std::ios::failbit);
        output << text << '\n';
        std::cout << text << '\n';
        return result.complete ? 0 : 2;
    } catch (std::exception const& error) {
        std::cerr << "Process dump: " << error.what() << '\n';
        return 1;
    }
}
