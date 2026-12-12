#pragma once

#include "engine/runtime/play_preview.h"
#include "engine/ui/tajs_ui.h"

#include <map>
#include <vector>

namespace tajs::runtime {
// A host supplies the viewport in DIPs and routes unconsumed events to
// PlayerControls. The HUD edits only the transient, live Scene.
class PlayHud {
public:
    explicit PlayHud(PlayPreview& play) : play_(play) {}
    PlayHud(PlayHud const&) = delete;
    PlayHud& operator=(PlayHud const&) = delete;

    [[nodiscard]] bool visible() const { return visible_; }
    [[nodiscard]] std::wstring_view heading() const;
    [[nodiscard]] bool captured() const { return visible_ && tree_.captured(); }
    [[nodiscard]] ui::Tree const& tree() const { return tree_; }
    bool input(core::InputEvent const& event);
    void draw(ui::DrawList& list, ui::Size viewport);
    enum class CheckpointAction { None, Save, Restore };
    CheckpointAction apply_checkpoint();
    [[nodiscard]] std::wstring_view checkpoint_feedback(CheckpointAction action) const;

private:
    void refresh();
    void set_intensity(float intensity);

    PlayPreview&                     play_;
    CheckpointAction                 pending_ = CheckpointAction::None;
    std::map<scene::EntityId, float> saved_intensities_;
    ui::Tree                         tree_;
    ui::Size                         viewport_{960, 540};
    std::vector<scene::EntityId>     lights_;
    std::map<scene::EntityId, float> previous_;
    scene::EntityId                  selection_ = 0;
    std::uint64_t                    revision_ = 0;
    bool                             visible_ = false;
    bool                             polish_ = false;
    bool                             dirty_ = true;
};
} // namespace tajs::runtime
