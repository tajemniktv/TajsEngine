#pragma once

#include "engine/assets/asset_database.h"
#include "engine/assets/gltf.h"
#include "engine/assets/import_review.h"

namespace tajs::assets {
struct ImportSourceFile {
    std::filesystem::path path; // Relative to the source document's parent.
    std::string           fingerprint;
    std::filesystem::path source{}; // Adapter source locator, when different from the relative snapshot path.
};

struct ImportGeneratedFile {
    std::filesystem::path     path;
    std::vector<std::uint8_t> bytes;
    // The source manifest used to resolve inputs can differ from the newly generated snapshot.
    std::optional<std::string> input_fingerprint{};
};

struct NativeImportSource {
    std::filesystem::path                   path;
    std::variant<ModelSource, AssetPayload> payload;
    std::vector<ImportSourceFile>           files;
    std::string                             fingerprint;
    std::vector<ImportGeneratedFile>        generated_files{};
    bool                                    replayed = false;
    ImportSnapshot                          snapshot{};
};

struct NativeImportOptions {
    std::filesystem::path           project_root{};
    AssetId                         existing{};
    std::optional<ImportSourceMode> mode{};
    bool                            refresh = false;
    bool                            relink = false;
    bool                            replay_snapshot = false;
    bool                            allow_index_matches = false;
    std::optional<bool>             allow_missing_textures{};
    // Catalog parent of the source folder. Defaults to the primary content root.
    std::optional<std::filesystem::path> destination_folder{};
    // New members of a source group inherit this policy, existing members keep authored settings.
    SharedCollision mesh_import_collision = SharedCollision::Bounds;
};

struct ImportHierarchyReplacement {
    AssetId     asset;
    SceneAsset  scene;
    std::string expected_document;
    std::string expected_source;
};

struct NativeImportResult {
    AssetId                                   asset;
    std::vector<std::string>                  diagnostics;
    std::optional<ImportHierarchyReplacement> replace_hierarchy;
};

// The exact staged graph is accepted without decoding again. Source objects are published with the native records.
struct NativeImportProposal {
    NativeImportSource  source;
    NativeImportOptions options;
    ImportDecisions     decisions;
    ImportReview        review;
    NativeImportResult  result;
    std::string         focus;
};

bool reviewable_import(std::filesystem::path const& path);
void prepare_native_import(AssetDatabase& isolated_catalog, NativeImportProposal& proposal);
void accept_native_import(AssetDatabase& isolated_catalog, NativeImportProposal& proposal);

NativeImportSource read_native_import(std::filesystem::path const& input, AssetKind kind, bool include_dependencies = false,
                                      ModelImportOptions options = {});
bool is_model_source(std::filesystem::path const& path);
std::optional<AssetKind> native_import_source_kind(std::filesystem::path const& path);
ModelSource load_model_source(std::filesystem::path const& path, ModelSourceFile const& observe = {}, bool include_unused_images = false,
                              ModelImportOptions options = {});
bool has_import_snapshot(AssetDatabase const&, AssetId);
NativeImportSource read_project_import(AssetDatabase const&, std::filesystem::path const&, AssetKind, NativeImportOptions const&);
bool native_import_uses_project_source(AssetDatabase const& database, std::filesystem::path const& source,
                                       NativeImportOptions const& options);
ModelImportOptions native_import_model_options(AssetDatabase const& database, std::filesystem::path const& source,
                                               NativeImportOptions const& options);
// Stages and validates a source group. Edited or legacy hierarchies require an explicit second operation.
NativeImportResult apply_native_import(AssetDatabase& database, NativeImportSource source, NativeImportOptions const& options);
void replace_imported_hierarchy(AssetDatabase& database, ImportHierarchyReplacement replacement);

// IDs follow ModelSource::mesh_sources. Empty entries represent unused meshes.
std::vector<AssetId> import_model_assets(AssetDatabase& database, std::filesystem::path const& input, ModelSource const& model,
                                         bool reimport = false, SharedCollision collision = SharedCollision::Bounds);
AssetId import_model_scene(AssetDatabase& database, std::filesystem::path const& input, ModelSource const& model, bool reimport = false,
                           SharedCollision collision = SharedCollision::Bounds);

// Compatibility entry points for existing glTF callers.
std::vector<AssetId> import_gltf_assets(AssetDatabase& database, std::filesystem::path const& input, GltfAsset const& gltf,
                                        bool reimport = false, SharedCollision collision = SharedCollision::Bounds);
AssetId import_gltf_scene(AssetDatabase& database, std::filesystem::path const& input, GltfAsset const& gltf, bool reimport = false,
                          SharedCollision collision = SharedCollision::Bounds);

// Source decoding happens before any database change. A reimport keeps authored import settings.
AssetPayload read_texture_source(std::filesystem::path const& source, AssetKind kind);
AssetId import_texture_asset(AssetDatabase& database, std::filesystem::path const& input, AssetPayload payload, bool reimport = false);
} // namespace tajs::assets
