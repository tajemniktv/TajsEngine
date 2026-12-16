#include "engine/platform/mapped_file.h"
#include "engine/platform/import_scratch.h"
#include <windows.h>
#include <cstdlib>
#include <algorithm>
#include <atomic>
#include <ostream>
#include <system_error>

namespace tajs::platform {
namespace {
constexpr std::size_t block_size = 4U << 20;
[[noreturn]] void fail(DWORD code, std::filesystem::path const& path) {
    throw std::filesystem::filesystem_error("Import file access failed", path,
                                            std::error_code(static_cast<int>(code), std::system_category()));
}
}
struct MappedFile::Storage {
    HANDLE                        file = INVALID_HANDLE_VALUE;
    std::span<std::uint8_t const> view;
    ~Storage() {
        if (!view.empty()) {
            UnmapViewOfFile(view.data());
        }
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
        }
    }
    void map(std::filesystem::path const& path) {
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file, &size)) {
            fail(GetLastError(), path);
        }
        if (!size.QuadPart) {
            return;
        }
        auto mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!mapping) {
            fail(GetLastError(), path);
        }
        auto address = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
        auto error = GetLastError();
        CloseHandle(mapping);
        if (!address) {
            fail(error, path);
        }
        view = {static_cast<std::uint8_t const*>(address), static_cast<std::size_t>(size.QuadPart)};
    }
};
MappedFile::MappedFile(std::filesystem::path const& path) : storage_(std::make_shared<Storage>()) {
    storage_->file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (storage_->file == INVALID_HANDLE_VALUE) {
        auto const error = GetLastError();
        throw std::filesystem::filesystem_error("Could not open import source", path,
                                                std::error_code(static_cast<int>(error), std::system_category()));
    }
    storage_->map(path);
}
namespace {
HANDLE temporary_file(std::filesystem::path& path) {
    static std::atomic_uint64_t sequence{};
    HANDLE                      file = INVALID_HANDLE_VALUE;
    auto const                  directory = std::filesystem::temp_directory_path();
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        path = directory /
               (L"tajs-import-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(sequence.fetch_add(1)) + L".tmp");
        file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            break;
        }
        auto error = GetLastError();
        if (error != ERROR_FILE_EXISTS) {
            fail(error, path);
        }
    }
    if (file == INVALID_HANDLE_VALUE) {
        fail(ERROR_FILE_EXISTS, path);
    }
    return file;
}
} // namespace

MappedFile MappedFile::snapshot(std::span<std::uint8_t const> bytes) {
    // Imported images can outlive the source and must never lock the user's file.
    MappedFile result;
    result.storage_ = std::make_shared<Storage>();
    auto&                 storage = *result.storage_;
    std::filesystem::path path;
    storage.file = temporary_file(path);
    while (!bytes.empty()) {
        auto  count = static_cast<DWORD>(std::min(bytes.size(), block_size));
        DWORD written{};
        if (!WriteFile(storage.file, bytes.data(), count, &written, nullptr)) {
            fail(GetLastError(), path);
        }
        if (written != count) {
            fail(ERROR_WRITE_FAULT, path);
        }
        bytes = bytes.subspan(count);
    }
    storage.map(path);
    return result;
}
std::span<std::uint8_t const> MappedFile::bytes() const { return storage_ ? storage_->view : std::span<std::uint8_t const>{}; }
namespace {
constexpr std::size_t spill_threshold = 1U << 20;
}
void* allocate_import_scratch(std::size_t size) noexcept {
    if (size < spill_threshold) {
        return std::malloc(size);
    }
    try {
        std::filesystem::path path;
        auto                  file = temporary_file(path);
        auto                  mapping =
            CreateFileMappingW(file, nullptr, PAGE_READWRITE, static_cast<DWORD>(size >> 32U), static_cast<DWORD>(size), nullptr);
        CloseHandle(file);
        if (!mapping) {
            return nullptr;
        }
        auto view = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, 0);
        CloseHandle(mapping);
        return view;
    } catch (...) {
        return nullptr;
    }
}
void free_import_scratch(void* data, std::size_t size) noexcept {
    if (size < spill_threshold) {
        std::free(data);
    } else if (data) {
        UnmapViewOfFile(data);
    }
}

void write_blocks(std::ostream& output, std::span<std::uint8_t const> bytes) {
    while (!bytes.empty()) {
        auto count = std::min(bytes.size(), block_size);
        if (!output.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(count))) {
            throw std::runtime_error("Could not write imported source block.");
        }
        bytes = bytes.subspan(count);
    }
}
} // namespace tajs::platform
