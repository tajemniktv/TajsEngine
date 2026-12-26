#pragma once

#include "engine/project/project_authoring_session.h"

#include <future>

namespace tajs::editor {
struct ContentAssetPath;
// Owns the loaded project, the generation used to reject stale editor work,
// and the Scene catalog presented by the workspace.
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
    [[nodiscard]] std::vector<assets::NativeAssetEntry> const& scenes() const { return scenes_; }
    [[nodiscard]] bool owns(std::filesystem::path const& source) const;

    Opened open(std::filesystem::path const& source);
    assets::AssetId load_scene(assets::AssetId id);
    assets::AssetId create_scene(std::filesystem::path const& folder = {});
    assets::AssetId save_as_project(std::filesystem::path const& destination, assets::AssetId startup);
    struct Saved {
        std::unique_ptr<scene::ProjectAuthoringSession> snapshot;
        scene::SessionChange                            receipt;
        std::optional<std::vector<ContentAssetPath>>    paths;
    };
    [[nodiscard]] std::future<Saved> begin_save(scene::ProjectAuthoringSession::SaveDraft      draft,
                                                std::optional<std::vector<scene::DocumentKey>> keys) const;
    void refresh_scenes();
    [[nodiscard]] std::vector<ContentAssetPath> content_paths() const;
    [[nodiscard]] static std::vector<ContentAssetPath> content_paths(scene::ProjectAuthoringSession const& session);
    scene::SessionChange refresh();

private:
    void replace(scene::ProjectAuthoringSession next);

    scene::ProjectAuthoringSession        session_;
    std::vector<assets::NativeAssetEntry> scenes_;
    std::uint64_t                         generation_ = 0;
};
} // namespace tajs::editor
