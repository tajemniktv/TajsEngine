#include "engine/core/log.h"

#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <thread>

using namespace tajs::core;

namespace {
void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        require(argc == 2, "Provide a temporary test directory.");
        const std::filesystem::path directory(argv[1]);
        std::filesystem::create_directories(directory);
        const auto file_name = directory / L"test.log";
        std::ofstream(file_name, std::ios::trunc).close();

        require(!log_enabled(LogLevel::Info) && !read_log_history(0), "A new host starts without a sink.");
        enable_log_history();
        require(!open_log(file_name / L"blocked.log"), "A file cannot be a log directory.");
        log(LogLevel::Debug, "test", "history without a file");
        auto snapshot = read_log_history(0);
        require(snapshot && snapshot->records.size() == 1 && snapshot->records[0].level == LogLevel::Debug,
                "A failed file sink must leave history available.");
        require(!read_log_history(snapshot->sequence), "An unchanged history should need no snapshot copy.");

        require(open_log(file_name, LogLevel::Info), "Open the file sink for the independent threshold check.");
        log(LogLevel::Debug, "test", "history only");
        log(LogLevel::Warning, "renderer", "shared warning");
        require(open_log(directory / L"unused.log", LogLevel::Off), "Disable the file sink for the concurrency check.");
        std::ifstream file(file_name);
        const std::string stored((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        require(stored.contains("shared warning") && !stored.contains("history only"),
                "The file and interactive history must filter independently.");

        {
            std::vector<std::jthread> workers;
            for (int thread = 0; thread < 4; ++thread) {
                workers.emplace_back([thread] {
                    for (int entry = 0; entry < 64; ++entry) {
                        log_format(LogLevel::Info, "workers", "{}:{}", thread, entry);
                    }
                });
            }
        }
        snapshot = read_log_history(0);
        require(snapshot && snapshot->records.size() == 259 && snapshot->sequence == 259,
                "All concurrent history records must be present.");
        for (std::size_t index = 0; index < snapshot->records.size(); ++index) {
            require(snapshot->records[index].sequence == index + 1, "History records must follow publication order.");
        }
        for (int index = 0; index < 2200; ++index) {
            log(LogLevel::Info, "test", "bounded history");
        }
        snapshot = read_log_history(snapshot->sequence);
        require(snapshot && snapshot->records.size() == 2048 &&
                snapshot->records.back().sequence == snapshot->sequence &&
                snapshot->records.front().sequence == snapshot->sequence - 2047,
                "History must keep the newest records in its fixed capacity.");
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
