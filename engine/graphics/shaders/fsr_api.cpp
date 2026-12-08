#include "engine/graphics/shaders/fsr_api.h"

#include <windows.h>

#include <array>
#include <filesystem>
#include <format>
#include <stdexcept>

namespace tajs::graphics {
FsrApi const& FsrApi::instance() {
    static FsrApi const api;
    return api;
}

FsrApi::FsrApi() {
    std::array<wchar_t, 32768> executable{};
    auto const                 length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length == 0 || length >= executable.size()) {
        error_ = "Cannot locate the executable's AMD FSR providers.";
        return;
    }
    auto const path = std::filesystem::path(executable.data()).parent_path() / L"amd_fidelityfx_loader_dx12.dll";
    auto const library = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!library) {
        error_ = std::format("AMD FSR provider is unavailable (Windows error {}).", GetLastError());
        return;
    }
    create = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(library, "ffxCreateContext"));
    destroy = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(library, "ffxDestroyContext"));
    configure = reinterpret_cast<PfnFfxConfigure>(GetProcAddress(library, "ffxConfigure"));
    query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(library, "ffxQuery"));
    dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(library, "ffxDispatch"));
    if (!available()) {
        error_ = "AMD FSR provider does not expose the required API.";
    }
}

void FsrApi::check(ffxReturnCode_t const result, char const* operation) {
    if (result != FFX_API_RETURN_OK) {
        throw std::runtime_error(std::format("{} failed (AMD FSR code {}).", operation, result));
    }
}

std::string FsrApi::provider(ffxContext context) const {
    if (!available() || !context) {
        return {};
    }
    ffxQueryGetProviderVersion version{};
    version.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (query(&context, &version.header) != FFX_API_RETURN_OK || !version.versionName) {
        return "AMD FSR";
    }
    return version.versionName;
}
} // namespace tajs::graphics
