#pragma once

#include "engine/runtime/play_session.h"

namespace tajs::runtime {
// A single in-memory slot belongs to one run of the editor's draft. Saving
// never changes the draft and restoring never mutates an existing live ECS.
class PlayPreview {
public:
    explicit PlayPreview(PlaySession& session) : borrowed_(&session) {}
    PlayPreview(assets::AssetId id, std::shared_ptr<scene::SceneDocument const> root, std::shared_ptr<assets::AssetDatabase const> database,
                scene::RenderExtraction extraction = {}, SessionMode mode = SessionMode::PlayWithPlayer);

    [[nodiscard]] PlaySession& session() const { return owned_ ? *owned_ : *borrowed_; }
    [[nodiscard]] bool supports_checkpoint() const { return static_cast<bool>(id_); }
    [[nodiscard]] bool saved() const { return !checkpoint_.empty(); }
    void save();
    // Call at a frame boundary. On failure, the active session is unchanged.
    bool restore();

private:
    PlaySession*                                 borrowed_ = nullptr;
    assets::AssetId                              id_{};
    std::shared_ptr<scene::SceneDocument const>  root_;
    std::shared_ptr<assets::AssetDatabase const> database_;
    std::unique_ptr<PlaySession>                 owned_;
    std::string                                  checkpoint_;
};
} // namespace tajs::runtime
