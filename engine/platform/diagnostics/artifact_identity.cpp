#include "engine/platform/diagnostics/artifact_identity.h"

#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <cwctype>
#include <fstream>
#include <span>
#include <stdexcept>

namespace tajs::platform::diagnostics {
namespace {
class Hash {
public:
    Hash() {
        if (BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
            throw std::runtime_error("SHA256 algorithm unavailable");
        }
        if (BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0) < 0) {
            BCryptCloseAlgorithmProvider(algorithm_, 0);
            throw std::runtime_error("SHA256 initialization failed");
        }
    }
    ~Hash() {
        BCryptDestroyHash(hash_);
        BCryptCloseAlgorithmProvider(algorithm_, 0);
    }
    Hash(Hash const&) = delete;
    Hash& operator=(Hash const&) = delete;
    void add(std::span<char const> bytes) {
        if (bytes.size() > ULONG_MAX ||
            BCryptHashData(hash_, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())), static_cast<ULONG>(bytes.size()), 0) < 0) {
            throw std::runtime_error("SHA256 update failed");
        }
    }
    std::string finish() {
        std::array<unsigned char, 32> bytes{};
        if (BCryptFinishHash(hash_, bytes.data(), static_cast<ULONG>(bytes.size()), 0) < 0) {
            throw std::runtime_error("SHA256 finalization failed");
        }
        std::string    result;
        constexpr char hex[] = "0123456789abcdef";
        for (auto byte : bytes) {
            result += hex[byte >> 4U];
            result += hex[byte & 15U];
        }
        return result;
    }

private:
    BCRYPT_ALG_HANDLE  algorithm_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

struct FileStamp {
    std::filesystem::path           path;
    std::uintmax_t                  size = 0;
    std::filesystem::file_time_type modified;
    bool operator==(FileStamp const&) const = default;
};

bool reparse_point(std::filesystem::path const& path) {
    auto const attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        throw std::runtime_error("Artifact identity attributes unavailable");
    }
    return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

std::vector<FileStamp> tree_snapshot(std::filesystem::path const& root, bool shaders) {
    if (reparse_point(root)) {
        throw std::runtime_error("Artifact identity root cannot be a filesystem link or junction");
    }
    std::vector<FileStamp> files;
    std::size_t            entries = 0;
    for (auto const& entry : std::filesystem::recursive_directory_iterator(root)) {
        if (++entries > 100000) {
            throw std::runtime_error("Artifact identity traversal exceeds its 100000-entry bound");
        }
        // Silently omitting linked assets could make distinct render content
        // receive the same project digest. Leave the identity unavailable.
        if (reparse_point(entry.path())) {
            throw std::runtime_error("Artifact identity tree contains a filesystem link or junction");
        }
        if (!entry.is_regular_file()) {
            continue;
        }
        auto extension = entry.path().extension().wstring();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        auto parent = entry.path().parent_path().filename().wstring();
        std::transform(parent.begin(), parent.end(), parent.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        bool include = shaders ? extension == L".dxil"
                               : extension == L".tproject" || extension == L".tlevel" || extension == L".tasset" ||
                                     extension == L".tbulk" || (extension == L".bin" && parent == L"bulk");
        if (include) {
            files.push_back({entry.path(), entry.file_size(), entry.last_write_time()});
        }
    }
    if (files.empty()) {
        throw std::runtime_error("No matching files for artifact identity");
    }
    std::sort(files.begin(), files.end(), [](auto const& left, auto const& right) { return left.path < right.path; });
    return files;
}

std::string tree_hash(std::filesystem::path const& root, bool shaders) {
    auto const before = tree_snapshot(root, shaders);
    Hash       hash;
    for (auto const& stamp : before) {
        auto const& path = stamp.path;
        if (std::filesystem::file_size(path) != stamp.size || std::filesystem::last_write_time(path) != stamp.modified) {
            throw std::runtime_error("Artifact tree changed after enumeration");
        }
        auto relative = path.lexically_relative(root).generic_u8string();
        auto name = std::string(reinterpret_cast<char const*>(relative.data()), relative.size());
        auto digest = file_sha256(path);
        auto record = std::to_string(name.size()) + ":" + name + ":" + digest + "\n";
        hash.add(record);
    }
    // A later edit of an already-hashed file, or insertion/removal elsewhere in
    // the tree, must invalidate the tree-level identity as well as local reads.
    if (tree_snapshot(root, shaders) != before) {
        throw std::runtime_error("Artifact tree changed during hashing");
    }
    return hash.finish();
}
} // namespace

std::string file_sha256(std::filesystem::path const& path) {
    auto          size = std::filesystem::file_size(path);
    auto          modified = std::filesystem::last_write_time(path);
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("Artifact file could not be opened");
    }
    Hash                    hash;
    std::array<char, 65536> buffer{};
    std::uint64_t           read = 0;
    while (input) {
        input.read(buffer.data(), buffer.size());
        auto count = static_cast<std::size_t>(input.gcount());
        if (count) {
            hash.add(std::span(buffer.data(), count));
            read += count;
        }
    }
    if (input.bad() || read != size || std::filesystem::file_size(path) != size || std::filesystem::last_write_time(path) != modified) {
        throw std::runtime_error("Artifact changed during hashing or could not be read completely");
    }
    return hash.finish();
}

void enrich_manifest(tajs::diagnostics::CaptureManifest& manifest) {
    auto before = tajs::diagnostics::now();
    auto enrich = [&](char const* input, char const* output, int kind) {
        auto found = manifest.metadata.find(input);
        if (found == manifest.metadata.end() || found->second.empty()) {
            return;
        }
        manifest.metadata.erase(output);
        manifest.metadata.erase(std::string(output) + "_error");
        if (kind == 2) {
            manifest.workload.erase("scene_content_sha256");
        }
        try {
            auto path = std::filesystem::u8path(found->second);
            manifest.metadata[output] = kind == 0 ? file_sha256(path) : tree_hash(path, kind == 1);
        } catch (std::exception const& error) {
            manifest.metadata[std::string(output) + "_error"] = error.what();
        }
    };
    enrich("executable_path", "executable_sha256", 0);
    enrich("shader_directory", "shader_sha256", 1);
    enrich("project_directory", "project_sha256", 2);
    if (auto content = manifest.metadata.find("project_sha256"); content != manifest.metadata.end()) {
        manifest.workload["scene_content_sha256"] = content->second;
    }
    manifest.metadata["identity_begin_ticks"] = std::to_string(before);
    manifest.metadata["identity_end_ticks"] = std::to_string(tajs::diagnostics::now());
    manifest.metadata["identity_scope"] =
        "on-disk binaries and native project assets observed by capture worker; scene revisions remain separate";
}
} // namespace tajs::platform::diagnostics
