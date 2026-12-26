#include "application/play_runtime.h"

#include "application/play_audio.h"
#include "application/play_hud.h"
#include "engine/platform/window_worker.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace tajs::application {
using namespace std::chrono;

void PlayFrame::submitted(std::uint64_t frame_id, std::uint64_t skipped, std::string_view delay) const {
    auto const version = observation.version;
    if (skipped && delay.empty()) {
        delay = "Coalesced pending redraws";
    }
    auto event = diagnostics::make_event(diagnostics::EventKind::Lifecycle, diagnostics::Category::Render, "Play.Submitted", delay);
    event.related_id = publication_id;
    event.frame_id = frame_id;
    event.payload = {version.epoch, version.sequence, version.tick, skipped};
    event.value = diagnostics::milliseconds(published_at, event.begin);
    diagnostics::set_unit(event, "ms");
    static_cast<void>(diagnostics::record(event));
}

struct PlayRuntime::State {
    struct Input {
        std::vector<core::InputEvent>        events;
        std::optional<std::filesystem::path> sound;
    } pending;
    bool                             focused = true;
    steady_clock::time_point         next_tick{};
    std::shared_ptr<PlayFrame const> result;
    std::shared_ptr<PlayView>        view = std::make_shared<PlayView>();

    runtime::PlayPreview            play;
    std::optional<runtime::PlayHud> hud;
    runtime::PlayerControls         observer;
    std::optional<PlayAudio>        audio;
    std::wstring                    notice;
    steady_clock::time_point        notice_end{}, last_tick{};
    runtime::PlayVersion            published;
    std::uint64_t                   publication_id = 0, source_update = 0;
    diagnostics::Tick               published_at = 0;
    platform::WindowWorker          worker{"Play simulation"};

    explicit State(runtime::PlayPreview preview) : play(std::move(preview)) {
        if (play.session().has_player()) {
            hud.emplace(play);
            observer.set_bindings({.forward = std::uint32_t{VK_UP},
                                   .backward = std::uint32_t{VK_DOWN},
                                   .left = std::uint32_t{VK_LEFT},
                                   .right = std::uint32_t{VK_RIGHT},
                                   .up = std::uint32_t{VK_PRIOR},
                                   .down = std::uint32_t{VK_NEXT},
                                   .boost = {},
                                   .next_clip = {}});
        }
    }

    void route_look() {
        observer.reset();
        auto& session = play.session();
        if (session.has_player()) {
            session.controls().set_bindings({.look = session.observer_camera() ? core::PointerButton::Middle : core::PointerButton::Right});
        }
    }

    void simulate(Input input, unsigned width, unsigned height, float dpi, scene::EntityId selected) {
        TAJS_PROFILE_SCOPE_CATEGORY("Play update", diagnostics::Category::Scene);
        if (!audio)
            audio.emplace();
        auto next = std::make_shared<PlayFrame>();
        next->view = view;
        auto const now = steady_clock::now();
        bool const started = view->presented();
        if (now >= notice_end)
            notice.clear();
        for (auto const& event : input.events) {
            if (event.type == core::InputType::KeyDown && event.key == VK_F2 && (input.sound || audio->playing())) {
                input.sound.reset();
                audio->stop();
                notice.clear();
                continue;
            }
            bool const focus = event.type == core::InputType::FocusLost || event.type == core::InputType::FocusGained;
            if (hud && hud->input(event)) {
                observer.reset();
                if (!focus) {
                    continue;
                }
            }
            if (event.type == core::InputType::KeyDown && event.key == VK_F8 && !event.repeat && play.session().has_player()) {
                auto& session = play.session();
                session.set_observer_camera(session.observer_camera() ? std::nullopt : std::optional(session.world().camera));
                route_look();
                next->reset_capture = true;
                continue;
            }
            if (play.session().observer_camera() || focus) {
                observer.input(event);
            }
            play.session().input(event);
            if (event.type == core::InputType::KeyDown && event.key == VK_ESCAPE && !event.repeat)
                next->close = true;
        }
        if (hud) {
            try {
                auto const camera = play.session().observer_camera();
                auto const action = hud->apply_checkpoint();
                if (action != runtime::PlayHud::CheckpointAction::None) {
                    notice = hud->checkpoint_feedback(action);
                    notice_end = now + 2s;
                    if (action == runtime::PlayHud::CheckpointAction::Restore) {
                        if (camera) {
                            play.session().set_observer_camera(camera);
                        }
                        route_look();
                        next->reset_capture = true;
                        last_tick = {};
                    }
                }
            } catch (std::exception const&) {
                notice = hud->checkpoint_feedback(runtime::PlayHud::CheckpointAction::None);
                notice_end = now + 5s;
            }
        }
        auto& session = play.session();
        if (started && last_tick != steady_clock::time_point{}) {
            auto       update = diagnostics::make_event(diagnostics::EventKind::Lifecycle, diagnostics::Category::Scene, "Play.Simulation");
            auto const before = session.completed_fixed_ticks();
            auto const elapsed = duration_cast<nanoseconds>(now - last_tick);
            auto const admitted = std::min(elapsed, duration_cast<nanoseconds>(100ms));
            if (elapsed > admitted) {
                auto lost = diagnostics::make_event(diagnostics::EventKind::Instant, diagnostics::Category::Scene, "Play.TimeClamped",
                                                    "Exceeded the 100 ms live catch-up limit");
                lost.related_id = update.id;
                lost.value = duration<double, std::milli>(elapsed - admitted).count();
                diagnostics::set_unit(lost, "ms");
                static_cast<void>(diagnostics::record(lost));
            }
            session.advance(admitted);
            if (auto camera = session.observer_camera(); camera && observer.step(*camera, admitted)) {
                session.set_observer_camera(*camera);
            }
            update.end = diagnostics::now();
            next->update = update.id;
            update.related_id = session.level().registry().epoch();
            update.payload = {session.level().registry().epoch(), before, session.completed_fixed_ticks(), session.scene_revision()};
            update.value = static_cast<double>(session.completed_fixed_ticks() - before);
            diagnostics::set_unit(update, "fixed_ticks");
            static_cast<void>(diagnostics::record(update));
        }
        next->observation = session.publish();
        auto const version = next->observation.version;
        if (published != version) {
            if (version.epoch != published.epoch) {
                view->activate(version.epoch);
            }
            auto event = diagnostics::make_event(diagnostics::EventKind::Lifecycle, diagnostics::Category::Scene, "Play.Published");
            event.related_id = next->update;
            source_update = next->update;
            event.payload = {version.epoch, version.sequence, version.tick, version.scene};
            published_at = event.begin;
            publication_id = event.id;
            static_cast<void>(diagnostics::record(event));
        }
        // Restoration and the old frame's submission belong to the old
        // lifetime. Start the new clock only after that boundary.
        if (started)
            last_tick = next->reset_capture ? steady_clock::now() : now;
        next->publication_id = publication_id;
        next->update = source_update;
        next->published_at = published_at;
        if (input.sound) {
            try {
                if (input.sound->empty())
                    throw std::invalid_argument("Expected one sound");
                audio->start(next->observation, *input.sound);
                notice.clear();
            } catch (std::invalid_argument const&) {
                notice = L"Drop one mono PCM16 WAV up to 16 MiB";
            } catch (std::exception const&) {
                notice = L"Could not open sound or audio device";
            }
            notice_end = now + 5s;
        }
        if (audio->playing() &&
            (published.epoch != version.epoch || published.motion != version.motion || published.scene != version.scene)) {
            try {
                audio->update(next->observation);
            } catch (std::exception const&) {
                audio->stop();
                notice = L"Audio output stopped";
                notice_end = now + 5s;
            }
        }
        published = version;
        next->width = width;
        next->height = height;
        next->dpi = dpi;
        if (hud && hud->visible() && width && height) {
            ui::Size const viewport{static_cast<float>(width) / dpi, static_cast<float>(height) / dpi};
            if (!play.supports_checkpoint()) {
                next->hud.image({.width = viewport.width, .height = viewport.height}, 1);
            }
            hud->draw(next->hud, viewport);
            next->heading = hud->heading();
        }
        next->notice = notice.empty() && audio->playing() ? L"F2  Stop sound" : notice;
        next->observing = session.observer_camera().has_value();
        next->checkpoint = play.saved();
        if (play.supports_checkpoint()) {
            if (auto index = session.level().index(selected)) {
                next->inspected = session.level().record_at(*index);
            }
            next->animation = session.animation_playback();
        }
        result = std::move(next);
    }
};

PlayRuntime::PlayRuntime(runtime::PlayPreview play, std::optional<scene::Camera> observer)
    : state_(std::make_unique<State>(std::move(play))) {
    auto& session = state_->play.session();
    options_ = renderer::frame_options(session.settings());
    options_.presentation_supported = false;
    player_ = session.has_player();
    if (!player_) {
        session.set_observer_camera(observer.value_or(session.world().camera));
    }
    if (state_->play.supports_checkpoint()) {
        auto const& level = session.level();
        objects_.reserve(level.size());
        for (std::size_t row = 0; row < level.size(); ++row) {
            auto record = level.record_at(row);
            objects_.push_back({record.id, std::move(record.name)});
        }
    }
}

PlayRuntime::~PlayRuntime() {
    auto& worker = state_->worker;
    worker.drain();
    try {
        worker.poll();
    } catch (...) {
        // An exception already leaving the host takes priority.
    }
    worker.submit([this] { state_->audio.reset(); });
    worker.drain();
}

void PlayRuntime::drain() {
    state_->worker.drain();
    state_->worker.poll();
}

bool PlayRuntime::input(core::InputEvent event) {
    using enum core::InputType;
    auto& updates = state_->pending.events;
    event.text = {};
    if (event.type == PointerMove && !updates.empty() && updates.back().type == PointerMove) {
        updates.back() = event;
        return true;
    }
    if (event.type == FocusLost || event.type == FocusGained) {
        state_->focused = event.type == FocusGained;
    }
    bool const overflow = updates.size() >= 512;
    if (overflow) {
        updates.clear();
        release_input();
        diagnostics::instant("Play input overflow reset", diagnostics::Category::Scene);
    }
    updates.push_back(event);
    return !overflow;
}

void PlayRuntime::release_input() {
    auto& updates = state_->pending.events;
    // Preserve discrete commands queued before a focus change, including Stop.
    if (updates.size() > 510) {
        updates.clear();
        diagnostics::instant("Play input overflow reset", diagnostics::Category::Scene);
    }
    updates.push_back({.type = core::InputType::FocusLost});
    if (state_->focused) {
        updates.push_back({.type = core::InputType::FocusGained});
    }
}

void PlayRuntime::sound(std::filesystem::path source) { state_->pending.sound = std::move(source); }

bool PlayRuntime::poll(unsigned width, unsigned height, float dpi) {
    auto& state = *state_;
    if (!state.worker.poll()) {
        return false;
    }
    bool const changed = static_cast<bool>(state.result);
    if (changed) {
        latest_ = std::move(state.result);
    }
    auto const now = steady_clock::now();
    if ((!latest_ || !latest_->close) && (now >= state.next_tick || !state.pending.events.empty() || state.pending.sound)) {
        state.worker.submit([&state, input = std::exchange(state.pending, {}), width, height, dpi, selected = selected_]() mutable {
            state.simulate(std::move(input), width, height, dpi, selected);
        });
        state.next_tick = now + 8ms;
    }
    return changed;
}
} // namespace tajs::application
