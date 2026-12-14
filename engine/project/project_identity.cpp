#include "engine/project/project_identity.h"
#include "engine/assets/catalog.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/platform/native_file_transaction.h"
#include "engine/platform/diagnostics/artifact_identity.h"
#include <windows.h>
#include <stdexcept>
namespace tajs::project {
namespace {
// Hash one committed set of logical references. Repacking or checkpointing
// SQLite does not change content. Pack integrity is checked on payload access.
std::string project_hash(std::filesystem::path const& root) {
    using namespace tajs::project::native_files;
    if ((file_attributes(root) & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        throw std::runtime_error("Linked project directory");
    std::filesystem::path catalog;
    for (auto const& entry : std::filesystem::directory_iterator(root)) {
        if (!same_path(entry.path().extension(), L".tproject"))
            continue;
        if (!catalog.empty() || (file_attributes(entry.path()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            throw std::runtime_error("Ambiguous or linked project catalog");
        catalog = entry.path();
    }
    if (catalog.empty())
        throw std::runtime_error("Missing project catalog");
    auto const  snapshot = tajs::project::ObjectReader(catalog).snapshot();
    std::string hash;
    auto        field = [&](std::string const& value) {
        hash.append(std::to_string(value.size()) + ":");
        hash.append(value);
    };
    field(snapshot.descriptor);
    field(std::to_string(snapshot.folders.size()));
    for (auto const& folder : snapshot.folders)
        field(path_text(folder.lexically_relative(root)));
    for (auto const& row : snapshot.rows) {
        field(path_text(row.path));
        field(row.manifest);
    }
    return assets::hash_asset_bytes({reinterpret_cast<std::uint8_t const*>(hash.data()), hash.size()});
}

}
void enrich_manifest(tajs::diagnostics::CaptureManifest& manifest) {
    auto before = tajs::diagnostics::now();
    auto enrich = [&](char const* input, char const* output, int kind) {
        manifest.metadata.erase(output);
        manifest.metadata.erase(std::string(output) + "_error");
        if (kind == 2) {
            manifest.workload.erase("scene_content_sha256");
        }
        auto found = manifest.metadata.find(input);
        if (found == manifest.metadata.end() || found->second.empty()) {
            return;
        }
        try {
            auto path = std::filesystem::path(std::u8string(found->second.begin(), found->second.end()));
            manifest.metadata[output] = kind == 0   ? platform::diagnostics::file_sha256(path)
                                        : kind == 1 ? platform::diagnostics::shader_sha256(path)
                                                    : project_hash(path);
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
        "binaries, shaders and committed catalog references observed by capture worker. Scene revisions remain separate";
}
} // namespace tajs::project
