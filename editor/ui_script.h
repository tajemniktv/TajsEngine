#pragma once

#include "engine/core/asset_id.h"
#include "engine/ui/tajs_ui.h"
#include "engine/ui/text_layout.h"
#include "engine/ui/d3d12_compositor.h"
#include "editor/workspace.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::editor {
struct UiScriptState {
    std::uint64_t                                     presented = 0;
    std::uint64_t                                     scene_frames = 0;
    unsigned                                          path_samples = 0;
    unsigned                                          probes_pending = 0;
    bool                                              temporal_pending = false;
    std::uint64_t                                     generated_frames = 0;
    bool                                              frame_generation_active = false;
    std::uint64_t                                     animation_players = 0;
    std::uint64_t                                     animations_playing = 0;
    std::uint64_t                                     animation_time_ms = 0;
    std::uint64_t                                     resident_render_views = 0;
    std::uintptr_t                                    window_handle = 0;
    std::map<std::string, std::uint64_t, std::less<>> diagnostics;
    Workspace::Profile                                workspace;
    ui::TextLayoutStats                               text;
    ui::CompositionStats                              composition;
};

// A synchronous local test harness. The host owns event dispatch and only
// advances the script after a new window frame has been presented.
class UiScript {
public:
    using Clock = std::chrono::steady_clock;

    explicit UiScript(std::filesystem::path const& path, std::ostream& output = std::cout);
    [[nodiscard]] bool done() const { return position_ == commands_.size(); }
    [[nodiscard]] std::string_view host() const { return host_; }
    [[nodiscard]] bool waiting_for_frame(std::uint64_t presented) const { return !done() && presented <= last_presented_; }
    [[nodiscard]] std::chrono::milliseconds delay_remaining(Clock::time_point now = Clock::now()) const;
    using DetachedAssetTree = std::function<ui::Tree*(assets::AssetId)>;
    using FileDrop = std::function<bool(std::vector<std::filesystem::path>, ui::Point)>;
    using CameraStep = std::function<bool(float forward, float right, float up, float yaw, float pitch)>;
    using InputDispatch = std::function<bool(ui::InputEvent const&)>;
    using HostTree = std::function<ui::Tree*(std::string_view)>;
    using PauseAnimations = std::function<void()>;
    using CloseHost = std::function<bool(std::string_view)>;
    bool step(ui::Tree& tree, UiScriptState const& state, DetachedAssetTree const& detached_asset, Clock::time_point now = Clock::now(),
              FileDrop const& file_drop = {}, CameraStep const& camera_step = {}, InputDispatch const& input_dispatch = {},
              HostTree const& host_tree = {}, CloseHost const& close_host = {}, PauseAnimations const& pause_animations = {});

private:
    enum class Operation {
        Snapshot,
        Host,
        CloseHost,
        Perform,
        EditActivate,
        Click,
        Drag,
        Pointer,
        DropFile,
        CameraStep,
        PauseAll,
        Key,
        Assert,
        AssertMissing,
        Remember,
        AssertState,
        Wait,
        WaitFile,
        WaitFor,
        WaitState
    };

    struct Command {
        Operation                operation;
        std::size_t              line;
        std::vector<std::string> fields;
    };

    struct StateCondition {
        std::uint64_t actual;
        std::uint64_t expected;
        bool          matched;
    };

    [[noreturn]] void fail(std::size_t line, std::string_view message) const;
    StateCondition state_condition(Command const& command, UiScriptState const& state) const;
    void execute(Command const& command, ui::Tree& tree, UiScriptState const& state, DetachedAssetTree const& detached_asset,
                 FileDrop const& file_drop, CameraStep const& camera_step, InputDispatch const& input_dispatch, HostTree const& host_tree,
                 CloseHost const& close_host, PauseAnimations const& pause_animations, Clock::time_point now);
    void report(std::string_view operation, Command const& command, UiScriptState const& state, std::string_view extra = {}) const;

    std::ostream&                                     output_;
    std::string                                       source_;
    std::string                                       host_ = "main";
    std::vector<Command>                              commands_;
    std::map<std::string, std::uint64_t, std::less<>> variables_;
    std::size_t                                       position_ = 0;
    std::uint64_t                                     last_presented_ = 0;
    Clock::time_point                                 resume_at_{};
    std::optional<Clock::time_point>                  condition_deadline_;
};
} // namespace tajs::editor
