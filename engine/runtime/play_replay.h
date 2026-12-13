#pragma once

#include "engine/runtime/level_simulation.h"
#include "engine/core/asset_id.h"
#include "engine/core/input_event.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace tajs::scene {
struct RenderWorldSnapshot;
}

namespace tajs::runtime {
// Copy only values consumed by PlayerControls. In particular no borrowed text
// from the window event survives recording.
struct RecordedControl {
    explicit RecordedControl(core::InputEvent const& event)
        : type(event.type), position(event.position), button(event.button), key(event.key), repeat(event.repeat) {}

    core::InputType     type;
    core::Point         position;
    core::PointerButton button;
    std::uint32_t       key;
    bool                repeat;
};

struct RecordedLight {
    scene::EntityId entity;
    float           intensity;
};

struct PlayCommand {
    std::uint64_t                                tick;
    std::variant<RecordedControl, RecordedLight> action;
};

// A seed identifies how the route was generated. Playback uses the recorded
// values directly, in original order before each one-based fixed tick.
struct PlayRecording {
    assets::AssetId          scene;
    std::string              source_sha256;
    std::uint32_t            seed = 0;
    std::uint64_t            ticks = 0;
    std::vector<PlayCommand> commands;
};

enum class ReplayPresentation { Skipped, Completed, Dropped, Late };

// Called synchronously after each tick. The snapshot is borrowed for this call.
// A host can sample any cadence without changing the simulation's input clock.
using ReplayObserver = std::function<ReplayPresentation(FixedTick const&, scene::RenderWorldSnapshot const&)>;

struct ReplayResult {
    std::string   source_sha256;
    std::uint32_t seed = 0;
    // The ordered Play checkpoint for each tick, excluding renderer state
    // and transient physics. Intended for bounded same-build comparisons.
    std::vector<std::string> checkpoints;
    std::uint64_t            completed = 0;
    std::uint64_t            dropped = 0;
    std::uint64_t            late = 0;
};

struct ReplayDivergence {
    std::uint64_t tick; // Zero denotes a recording identity mismatch.
    std::string   component;
};

// The host supplies the digest of the current source, including dependencies
// relevant to this workload. No files are read to infer the identity of a draft.
[[nodiscard]] ReplayResult replay_play_session(PlayRecording const& recording, assets::AssetDatabase const& database,
                                               std::string_view source_sha256, ReplayObserver const& observer = {});
[[nodiscard]] std::optional<ReplayDivergence> first_divergence(ReplayResult const& expected, ReplayResult const& actual);
} // namespace tajs::runtime
