#pragma once

#include "application/play_view.h"
#include "engine/runtime/play_preview.h"
#include "engine/ui/tajs_ui.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tajs::application {
struct PlayFrame {
    std::shared_ptr<PlayView>             view;
    runtime::PlayPublication              observation;
    std::uint64_t                         publication_id = 0;
    diagnostics::Tick                     published_at = 0;
    std::uint64_t                         update = 0;
    unsigned                              width = 0, height = 0;
    float                                 dpi = 1;
    ui::DrawList                          hud;
    std::wstring                          heading;
    std::wstring                          notice;
    bool                                  close = false, reset_capture = false;
    bool                                  observing = false, checkpoint = false;
    std::optional<scene::EntityRecord>    inspected;
    std::vector<scene::AnimationPlayback> animation;

    void submitted(std::uint64_t frame_id, std::uint64_t skipped, std::string_view delay = {}) const;
};

// Standalone and embedded Play use one simulation owner. The UI supplies
// ordered input and reads immutable observations at worker boundaries.
class PlayRuntime {
public:
    explicit PlayRuntime(runtime::PlayPreview play, std::optional<scene::Camera> observer = {});
    ~PlayRuntime();
    PlayRuntime(PlayRuntime const&) = delete;
    PlayRuntime& operator=(PlayRuntime const&) = delete;

    // Returns false if the input queue overflowed. Release native capture too.
    bool input(core::InputEvent event);
    void sound(std::filesystem::path source);
    void release_input();
    bool poll(unsigned width, unsigned height, float dpi);
    void drain();

    struct Object {
        scene::EntityId id;
        std::string     name;
    };
    [[nodiscard]] std::span<Object const> objects() const { return objects_; }
    void inspect(scene::EntityId entity) { selected_ = entity; }
    [[nodiscard]] scene::EntityId selected() const { return selected_; }
    [[nodiscard]] bool has_player() const { return player_; }
    [[nodiscard]] std::shared_ptr<PlayFrame const> const& latest() const { return latest_; }
    [[nodiscard]] renderer::FrameOptions const& options() const { return options_; }

private:
    struct State;
    std::unique_ptr<State>           state_;
    std::shared_ptr<PlayFrame const> latest_;
    renderer::FrameOptions           options_;
    std::vector<Object>              objects_;
    scene::EntityId                  selected_ = 0;
    bool                             player_ = false;
};
} // namespace tajs::application
