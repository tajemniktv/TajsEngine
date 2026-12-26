#pragma once

#include "engine/scene/authoring.h"
#include "tools/capture/capture.h"

#include <map>
#include <variant>

namespace tajs::application {
struct Options {
    enum class ExperimentMode { None, Preserve, Replay };
    ExperimentMode                          experiment = ExperimentMode::None;
    std::optional<scene::PrimaryVisibility> compare_primary;
    std::optional<renderer::Technique>      compare_shadows;
    std::vector<renderer::Output>           diagnostics;
    struct InstanceEdit {
        enum class Kind { Revert, Detach };
        Kind                  operation;
        tajs::scene::EntityId entity;
    };
    using EntityEdit = std::variant<tajs::scene::PropertyEdit, InstanceEdit>;

    tajs::capture::CaptureOptions                                          capture;
    std::vector<EntityEdit>                                                edits;
    std::filesystem::path                                                  save_scene;
    std::filesystem::path                                                  export_glb;
    std::filesystem::path                                                  export_caustics;
    std::filesystem::path                                                  ui_script;
    bool                                                                   help = false;
    bool                                                                   editor = false;
    bool                                                                   list_properties = false;
    bool                                                                   list_entities = false;
    bool                                                                   validate_project = false;
    bool                                                                   list_render_settings = false;
    bool                                                                   list_diagnostics_settings = false;
    bool                                                                   diagnostics_info = false;
    std::filesystem::path                                                  diagnostics_session;
    std::filesystem::path                                                  diagnostics_ags_library;
    std::optional<std::pair<std::filesystem::path, std::filesystem::path>> diagnostics_compare;
    unsigned                                                               diagnostics_duration_ms = 0;
    std::map<std::string, std::string, std::less<>>                        diagnostics_context;
    bool                                                                   list_setting_schema = false;
    bool                                                                   graphics_info = false;
    std::filesystem::path                                                  import_asset;
    std::filesystem::path                                                  import_destination;
    bool                                                                   inspect_import = false;
    std::map<std::string, std::string>                                     import_decisions;
    bool                                                                   reimport_textures = false;
    std::optional<assets::AssetId>                                         import_target;
    bool                                                                   relink_source = false;
    bool                                                                   project_source = false;
    bool                                                                   track_original = false;
    bool                                                                   replay_snapshot = false;
    bool                                                                   allow_index_matches = false;
    bool                                                                   allow_missing_textures = false;
    bool                                                                   replace_imported_hierarchy = false;
    std::filesystem::path                                                  native_project;
    std::optional<std::string>                                             initialize_project;
    std::vector<std::filesystem::path>                                     content_roots;
    std::optional<assets::AssetId>                                         place_asset;
    std::optional<assets::AssetId>                                         find_references;

    std::vector<tajs::scene::AssetEdit> asset_edits;

    struct RenderEdit {
        std::string                property;
        std::optional<std::string> value;
        bool                       diagnostics = false;
    };

    std::vector<RenderEdit> render_edits;
    bool                    list_assets = false;
};

Options parse_options(int argc, wchar_t** argv);
bool has_capture_options(capture::CaptureOptions const& capture);
void write_usage();
} // namespace tajs::application
