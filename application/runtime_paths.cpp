#include "application/commands.h"

#include <stdexcept>
#include <string>
#include <windows.h>

namespace tajs::application {
std::filesystem::path executable_path() {
    std::wstring executable(32'768, L'\0');
    DWORD const  length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length == 0 || length >= executable.size()) {
        throw std::runtime_error("Could not locate the running executable.");
    }
    executable.resize(length);
    return std::filesystem::path(executable);
}

std::filesystem::path runtime_assets() { return executable_path().parent_path() / L"assets"; }
} // namespace tajs::application
