#include "engine/runtime/play_replay.h"

#include "engine/core/document_json.h"
#include "engine/runtime/play_session.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace tajs::runtime {
namespace {
void apply_command(PlaySession& session, PlayCommand const& command) {
    if (auto const* event = std::get_if<RecordedControl>(&command.action)) {
        if (!std::isfinite(event->position.x) || !std::isfinite(event->position.y)) {
            throw std::invalid_argument("Play replay requires finite pointer coordinates.");
        }
        session.input(
            {.type = event->type, .position = event->position, .button = event->button, .key = event->key, .repeat = event->repeat});
    } else {
        auto const& light = std::get<RecordedLight>(command.action);
        session.set_light_intensity(light.entity, light.intensity);
    }
}
} // namespace

ReplayResult replay_play_session(PlayRecording const& recording, assets::AssetDatabase const& database, std::string_view source_sha256,
                                 ReplayObserver const& observer) {
    if (source_sha256.size() != 64 || source_sha256.find_first_not_of("0123456789abcdefABCDEF") != std::string_view::npos ||
        source_sha256 != recording.source_sha256) {
        throw std::invalid_argument("Play replay source digest is invalid or does not match the recording.");
    }
    auto const* record = database.find(recording.scene);
    auto const* source = record ? record->get<assets::SceneAsset>() : nullptr;
    if (!source) {
        throw std::invalid_argument("Play replay requires a root Scene in the current catalog.");
    }
    auto const& commands = recording.commands;
    if (!std::ranges::is_sorted(commands, {}, &PlayCommand::tick) ||
        (!commands.empty() && (!commands.front().tick || commands.back().tick > recording.ticks))) {
        throw std::invalid_argument("Play replay commands must be ordered within the recorded tick range.");
    }

    PlaySession  session(source->graph, database);
    ReplayResult result{.source_sha256 = recording.source_sha256, .seed = recording.seed, .checkpoints = {}};
    result.checkpoints.reserve(recording.ticks);
    auto next = commands.begin();
    while (result.checkpoints.size() < recording.ticks) {
        FixedTick const tick{result.checkpoints.size() + 1U, TickSchedule{}.fixed_step};
        while (next != commands.end() && next->tick == tick.index) {
            apply_command(session, *next++);
        }
        session.advance(tick.step);
        // Reuse the same stable IDs and ordered mutable state as Play save/restore.
        result.checkpoints.push_back(session.save_state(recording.scene));
        if (observer) {
            switch (observer(tick, session.world())) {
                case ReplayPresentation::Skipped:
                    break;
                case ReplayPresentation::Completed:
                    ++result.completed;
                    break;
                case ReplayPresentation::Dropped:
                    ++result.dropped;
                    break;
                case ReplayPresentation::Late:
                    ++result.late;
                    break;
            }
        }
    }
    return result;
}

std::optional<ReplayDivergence> first_divergence(ReplayResult const& expected, ReplayResult const& actual) {
    if (expected.source_sha256 != actual.source_sha256) {
        return ReplayDivergence{0, "source_sha256"};
    }
    if (expected.seed != actual.seed) {
        return ReplayDivergence{0, "seed"};
    }
    auto const& a = expected.checkpoints;
    auto const& b = actual.checkpoints;
    auto const  shared = std::min(a.size(), b.size());
    for (std::size_t index = 0; index < shared; ++index) {
        if (a[index] == b[index]) {
            continue;
        }
        auto const left = document_json::parse_json(a[index]);
        auto const right = document_json::parse_json(b[index]);
        for (auto const& [key, value] : left.items()) {
            if (!right.contains(key) || right.at(key) != value) {
                return ReplayDivergence{index + 1U, key};
            }
        }
        for (auto const& [key, value] : right.items()) {
            if (!left.contains(key)) {
                return ReplayDivergence{index + 1U, key};
            }
        }
    }
    if (a.size() != b.size()) {
        return ReplayDivergence{shared + 1U, "tick_count"};
    }
    return std::nullopt;
}
} // namespace tajs::runtime
