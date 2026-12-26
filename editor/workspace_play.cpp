#include "editor/workspace_internal.h"
#include "editor/scene_tools.h"
#include "application/play_runtime.h"

#include <algorithm>
#include <format>

namespace tajs::editor {
using namespace ui;

namespace {
float hud_offset(Rect bounds) {
    // Keep the controls below the Play toolbar. Use the same origin for hit tests.
    return bounds.height > 345.F ? 40.F : 0.F;
}
} // namespace

void Workspace::set_play(std::shared_ptr<application::PlayRuntime> const& play) {
    auto& s = *state_;
    if (!s.play.owner_before(play) && !play.owner_before(s.play)) {
        return;
    }
    if (auto old = s.play.lock(); old && !s.detached_panel) {
        old->release_input();
    }
    s.tree.cancel();
    s.tree.focus({});
    s.play = play;
    s.play_frame.reset();
    s.play_scroll = 0;
    if (play && !s.detached_panel) {
        s.pending_viewport_focus = true;
        s.graph_input_focus = State::GraphInputFocus::Viewport;
        play->input({.type = InputType::FocusGained});
    }
    s.request();
}

void Workspace::State::poll_play() {
    auto const run = play.lock();
    if (!run || !run->latest() || run->latest() == play_frame) {
        return;
    }
    auto const& next = run->latest();
    auto const  now = std::chrono::steady_clock::now();
    bool const  refresh = !play_frame || play_frame->observing != next->observing || play_frame->heading != next->heading ||
                          play_frame->notice != next->notice || play_frame->observation.version.epoch != next->observation.version.epoch ||
                          (next->inspected ? next->inspected->id : 0) != (play_frame->inspected ? play_frame->inspected->id : 0) ||
                          now >= play_readout;
    play_frame = next;
    if (refresh) {
        play_readout = now + std::chrono::milliseconds(125);
        request();
    } else if (!next->heading.empty()) {
        request(false);
    }
}

bool Workspace::State::play_key(InputEvent const& event) {
    auto const run = play.lock();
    if (!run || detached_panel) {
        return false;
    }
    using enum InputType;
    if (event.type == FocusLost || event.type == FocusGained) {
        run->input(event);
        return false;
    }
    if (event.type == PointerDown && !box(regions_.viewport).contains(event.position)) {
        run->release_input();
    }
    if (event.type != KeyDown && event.type != KeyUp) {
        return false;
    }
    if (event.type == KeyUp) {
        run->input(event);
        return false;
    }
    auto const* focus = tree.focused();
    if (event.control || event.alt || modal || popup_menu.open() || (focus && focus->role == Role::TextField)) {
        return false;
    }
    if (event.key != VK_ESCAPE && event.key != VK_F1 && event.key != VK_F8 && (!play_frame || play_frame->heading.empty()) &&
        graph_input_focus != GraphInputFocus::Viewport) {
        return false;
    }
    if (event.key == VK_ESCAPE || (run->has_player() && (event.key == VK_F1 || event.key == VK_F8)) || event.key == VK_F2 ||
        event.key == 'W' || event.key == 'A' || event.key == 'S' || event.key == 'D' || event.key == 'Q' || event.key == 'E' ||
        event.key == 'N' || event.key == VK_SHIFT || (event.key >= VK_PRIOR && event.key <= VK_DOWN) ||
        (play_frame && !play_frame->heading.empty())) {
        run->input(event);
        return true;
    }
    return false;
}

InputReply Workspace::State::play_pointer(InputEvent event, Rect bounds) {
    auto const run = play.lock();
    if (!run) {
        return InputReply::Ignored;
    }
    event.position.x -= bounds.x;
    event.position.y -= bounds.y;
    if (play_frame && !play_frame->heading.empty()) {
        event.position.y -= hud_offset(bounds);
    }
    using enum InputType;
    if (event.type == PointerDown && event.button == PointerButton::Left && play_frame && play_frame->heading.empty()) {
        auto const world = play_frame->observation.snapshot();
        run->inspect(pick_object(world, world.camera, event.position.x, event.position.y, bounds.width, bounds.height));
        request();
    }
    if (!run->input(event) || event.type == PointerCancel || event.type == PointerUp) {
        return InputReply::Release;
    }
    return event.type == PointerDown ? InputReply::Capture : InputReply::Handled;
}

void Workspace::State::build_play_view(Item& root, Rect bounds) {
    auto const run = play.lock();
    if (!run) {
        return;
    }
    auto image = node("viewport.image", Role::Image, bounds, L"Play World");
    image.on_input = [this](Item& self, InputEvent const& event) { return play_pointer(event, self.bounds); };
    image.on_paint = [this](Item const& self, DrawList& out) {
        surface(out, self.bounds, canvas);
        out.image(self.bounds, Workspace::viewport_texture);
        if (play_frame && !play_frame->heading.empty()) {
            auto       area = self.bounds;
            auto const offset = hud_offset(area);
            area.y += offset;
            area.height -= offset;
            out.append(play_frame->hud, area);
        }
    };
    root.add(std::move(image));

    bool const  observer = !run->has_player() || (play_frame && play_frame->observing);
    float const width = std::min(bounds.width - 16.F, run->has_player() ? 423.F : 218.F);
    bool const  controls = play_frame && !play_frame->heading.empty();
    if (width < 64.F || bounds.height < 37.F || (controls && !hud_offset(bounds))) {
        return;
    }
    auto& bar = region(root, "play.toolbar", Role::Group, {bounds.x + 8.F, bounds.y + 8.F, width, 35.F}, L"Play in Editor", header);
    auto& stop = button(bar, "play.stop", {3.F, 3.F, 60.F, 29.F}, L"Stop", [this] { send({.action = Action::PlayScene}); });
    style_button(stop, Icon::None, true);
    tooltips[stop.id] = L"End this session and return to Edit (Esc)";
    auto const press = [this](unsigned code) {
        if (auto running = play.lock()) {
            running->input({.type = InputType::KeyDown, .key = code});
            graph_input_focus = GraphInputFocus::Viewport;
            pending_viewport_focus = true;
            request();
        }
    };
    float left = 66.F;
    if (run->has_player() && width >= 176.F) {
        auto& switcher = button(
            bar, "play.observer", {left, 3.F, 105.F, 29.F}, observer ? L"Return" : L"Detach view", [press] { press(VK_F8); }, !controls);
        style_button(switcher, Icon::None, observer, false, true);
        tooltips[switcher.id] = observer ? L"Return to the player's camera (F8)" : L"Move an independent observer camera (F8)";
        left += 108.F;
    }
    if (run->has_player() && left + 92.F <= width) {
        auto& hud = button(bar, "play.controls", {left, 3.F, 89.F, 29.F}, L"Controls", [press] { press(VK_F1); });
        style_button(hud, Icon::None, controls, false, true);
        tooltips[hud.id] = L"Play controls (F1). Save state with F5 and restore it with F9.";
        left += 94.F;
    }
    if (left + 48.F < width) {
        label(bar, "play.camera", {left, 0.F, width - left - 3.F, 35.F},
              !run->has_player() ? L"Play · No player"
              : observer         ? L"Play · Observer"
                                 : L"Play · Player",
              live);
    }
    if (bounds.height >= (controls ? 395.F : 115.F) && width >= 190.F) {
        auto const  message = pipeline_failed                           ? L"Play rendering failed"
                              : !play_frame || !pipeline_status.empty() ? L"Preparing Play…"
                              : !play_frame->notice.empty()             ? play_frame->notice
                              : observer && run->has_player() ? L"Player  WASD · middle drag    Observer  Arrows · PgUp/Dn · right drag"
                              : observer                      ? L"Observer  WASD · Q/E · right drag"
                                                              : L"Player  WASD · right drag    N  Next clip";
        float const line = std::min(bounds.width - 16.F, 525.F);
        auto& info = region(root, "play.help", Role::Group, {bounds.x + 8.F, bounds.bottom() - 38.F, line, 30.F}, L"Play input", header);
        label(info, "play.notice", {8.F, 0.F, line - 16.F, 30.F}, message, pipeline_failed ? warning : text);
        tooltips["play.notice"] = message;
    }
}

void Workspace::State::build_play_outliner(Item& root, Rect bounds, application::PlayRuntime& run) {
    auto& panel = region(root, "dock.outliner", Role::Panel, bounds, L"Play World");
    label(panel, "play.outliner.title", {10.F, 4.F, bounds.width - 18.F, 30.F}, L"Play World", live, true);
    auto const objects = run.objects();
    if (objects.empty()) {
        label(panel, "play.empty", {10.F, 40.F, bounds.width - 18.F, 28.F}, L"No entities", muted);
        return;
    }
    Rect const  area{5.F, 39.F, bounds.width - 16.F, std::max(0.F, bounds.height - 44.F)};
    float const content = static_cast<float>(objects.size()) * outliner_row_height;
    auto&       list = scroll(panel, "play.outliner", area, L"Live entities", play_scroll, content);
    for (auto i = static_cast<std::size_t>(std::max(0.F, play_scroll) / outliner_row_height); i < objects.size(); ++i) {
        float const y = static_cast<float>(i) * outliner_row_height;
        if (y >= area.height + play_scroll) {
            break;
        }
        auto const id = objects[i].id;
        bool const active = id == run.selected();
        auto&      row = button(
            list, key("play.entity", id), {1.F, y, area.width - 3.F, outliner_row_height - 1.F}, wide(objects[i].name),
            [this, id] {
                if (auto running = play.lock()) {
                    running->inspect(id);
                    request();
                }
            },
            true, active);
        style_button(row, Icon::None, active, false, true);
    }
    scrollbar(panel, "play.outliner.scroll", {bounds.width - 10.F, area.y, 9.F, area.height}, play_scroll, content);
}

void Workspace::State::build_play_details(Item& root, Rect bounds) {
    auto&      panel = region(root, "dock.details", Role::Panel, bounds, L"Play Inspector");
    float      y = 5.F;
    auto const line = [&](std::string id, std::wstring value, Color color = text, bool heading = false) {
        label(panel, std::move(id), {10.F, y, bounds.width - 20.F, 27.F}, std::move(value), color, heading);
        y += 28.F;
    };
    line("play.inspector.title", L"Play World · Read-only", live, true);
    if (!play_frame) {
        return;
    }
    auto const& observation = play_frame->observation;
    line("play.tick", std::format(L"World {} · Tick {}", observation.version.epoch, observation.version.tick), muted);
    auto const position = [&](std::string id, std::wstring_view label, DirectX::XMFLOAT3 p) {
        line(std::move(id), std::format(L"{}   {:.2f}  {:.2f}  {:.2f}", label, p.x, p.y, p.z));
    };
    if (play_frame->observing) {
        position("play.observer.position", L"Observer", observation.camera.position);
    }
    if (auto run = play.lock(); run && run->has_player()) {
        position("play.player.position", L"Player", observation.listener.position);
    }
    y += 9.F;
    if (!play_frame->inspected) {
        line("play.inspector.empty", L"Select a live entity to inspect.", muted);
        return;
    }
    auto const& object = *play_frame->inspected;
    line("play.inspector.name", wide(object.name), accent, true);
    line("play.inspector.id", std::format(L"Entity {}", object.id), muted);
    position("play.inspector.position", L"Local", object.position);
    if (auto const& light = object.components.light) {
        line("play.inspector.intensity", std::format(L"Intensity   {:.5g}", light->properties.intensity));
    }
    if (auto const& env = object.components.environment; env && env->sky_clock) {
        line("play.inspector.time", std::format(L"Time   {:.2f} h", env->sky_clock->hours));
    }
    for (auto const& playback : play_frame->animation) {
        if (playback.entity == object.id) {
            line("play.inspector.clip", std::format(L"Clip {}   {:.2f} s", playback.clip + 1U, playback.time_seconds));
        }
    }
    for (auto const& section : observation.sections()) {
        if (section.id == object.id) {
            auto const& world = section.transform;
            position("play.inspector.world", L"Rendered", {world._41, world._42, world._43});
            break;
        }
    }
}
} // namespace tajs::editor
