#pragma once

#include "engine/project/project_authoring_session.h"

namespace tajs::editor {
// Owns the loaded project, the generation used to reject stale editor work,
// and the Level catalog presented by the workspace.
class EditorProject {
public:
    struct Opened {
        assets::AssetId level;
        bool            changed_project;
        bool            project_file;
        bool            missing_startup = false;
    };

    [[nodiscard]] scene::ProjectAuthoringSession& session() { return session_; }
    [[nodiscard]] scene::ProjectAuthoringSession const& session() const { return session_; }
    [[nodiscard]] std::uint64_t generation() const { return generation_; }
    [[nodiscard]] std::vector<scene::NativeLevelEntry> const& levels() const { return levels_; }
    [[nodiscard]] bool owns(std::filesystem::path const& source) const;
    [[nodiscard]] std::vector<scene::ProjectLevelDraft> reference_drafts() const;

    Opened open(std::filesystem::path const& source);
    assets::AssetId load_level(assets::AssetId id);
    assets::AssetId create_level(std::filesystem::path const& folder = {});
    assets::AssetId save_as_project(std::filesystem::path const& destination, assets::AssetId startup);
    void refresh_levels();
    scene::SessionChange refresh();

private:
    void replace(scene::ProjectAuthoringSession next);

    scene::ProjectAuthoringSession       session_;
    std::vector<scene::NativeLevelEntry> levels_;
    std::uint64_t                        generation_ = 0;
};
} // namespace tajs::editor
