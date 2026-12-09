#include "application/commands.h"
#include "engine/core/diagnostics/session.h"
#include "engine/core/diagnostics/session_json.h"

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs::diagnostics;
void usage() {
    std::cerr
        << "Usage:\n  TajsEngine --diagnostics inspect SESSION [--allow-incomplete]\n  TajsEngine --diagnostics compare BEFORE AFTER [--output REPORT.json]\n"
        << "  TajsEngine --diagnostics export SESSION NEW_DIRECTORY\n  TajsEngine --diagnostics recover PARTIAL_DIRECTORY NEW_DIRECTORY\n"
        << "Compare exits 0 when comparable, 2 when conditions/coverage differ, 1 on an input or I/O error.\n";
}
void write_report(std::filesystem::path const& path, std::string const& report) {
    if (std::filesystem::exists(path)) {
        throw std::invalid_argument("Comparison output already exists.");
    }
    std::ofstream file(path, std::ios::binary);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file << report << '\n';
}
} // namespace

int tajs::application::run_session_tool(int argc, wchar_t** argv) {
    try {
        if (argc < 3) {
            usage();
            return 1;
        }
        std::wstring_view command(argv[1]);
        if (command == L"inspect" && (argc == 3 || (argc == 4 && std::wstring_view(argv[3]) == L"--allow-incomplete"))) {
            auto const session = read_session(argv[2], 128ULL * 1024 * 1024, argc == 4);
            using session_json::Json;
            Json result{
                {"format", "tajs.diagnostics.summary"},
                {"version", session.version},
                {"id", session.id},
                {"complete", session.complete},
                {"truncated", session.truncated},
                {"events", session.events.size()},
                {"frames", session.frames.size()},
                {"dropped_events", session.dropped_events},
                {"dropped_frames", session.dropped_frames},
                {"clock", {{"name", session.clock_name}, {"frequency", session.clock_frequency}, {"domain", session.clock_domain}}},
                {"duration_ms", static_cast<double>(session.end - session.begin) * 1000.0 / static_cast<double>(session.clock_frequency)},
                {"manifest", session_json::encode(session.manifest)},
                {"statistics_begin", session_json::encode(session.statistics_begin)},
                {"statistics_end", session_json::encode(session.statistics_end)}};
            std::cout << result.dump(2) << '\n';
            return 0;
        }
        if (command == L"compare" && (argc == 4 || (argc == 6 && std::wstring_view(argv[4]) == L"--output"))) {
            auto const result = compare_sessions(read_session(argv[2]), read_session(argv[3]));
            auto const report = comparison_json(result);
            if (argc == 6) {
                write_report(argv[5], report);
            }
            std::cout << report << '\n';
            return result.comparable ? 0 : 2;
        }
        if ((command == L"export" || command == L"recover") && argc == 4) {
            auto const source =
                command == L"recover" ? std::filesystem::path(argv[2]) / "session.json.part" : std::filesystem::path(argv[2]);
            auto session = read_session(source, 128ULL * 1024 * 1024, command == L"recover");
            if (command == L"recover") {
                session.manifest.metadata["recovered_from"] = source.generic_string();
                session.manifest.metadata["recovery_scope"] =
                    "Syntactically complete native JSON only; incomplete coverage is preserved; truncated JSON is rejected";
            }
            export_session(session, argv[3]);
            std::cout << "Exported " << std::filesystem::path(argv[3]).generic_string() << '\n';
            return 0;
        }
        usage();
        return 1;
    } catch (std::exception const& error) {
        std::cerr << "Diagnostics session: " << error.what() << '\n';
        return 1;
    }
}
