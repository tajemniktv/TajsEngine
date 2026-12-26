#include "editor/workspace_internal.h"
#include "editor/scene_tools.h"
#include "engine/assets/animation_edit.h"

#include <algorithm>
#include <format>
#include <utility>

namespace tajs::editor {
using namespace ui;

void Workspace::State::animation_timeline(Item& list, float& y, float width, float row, scene::EntityId entity,
                                          assets::AssetRecord const& record, std::size_t clip_index) {
    auto const* animation = record.get<assets::AnimationSetAsset>();
    auto const& clip = animation->clips.at(clip_index);
    auto const  first = std::ranges::find_if(clip.tracks, assets::editable_animation_track);
    if (first == clip.tracks.end()) {
        return;
    }
    if (record.import_provenance || !record.source.empty()) {
        auto& copy =
            button(list, "details.animation.copy", {4.F, y, width - 8.F, 24.F}, L"Make editable copy", [this, entity, source = record.id] {
                send_asset({.action = AssetAction::CopyAnimation, .asset = source, .entity = entity});
            });
        tooltips[copy.id] = L"Duplicate this animation set and assign the native copy to this player.";
        y += row;
        return;
    }
    auto& cursor = scene_view().animation_cursor;
    if (cursor.source != record.id || cursor.clip != clip_index || cursor.track >= clip.tracks.size() ||
        !assets::editable_animation_track(clip.tracks[cursor.track])) {
        cursor = {record.id, clip_index, static_cast<std::size_t>(first - clip.tracks.begin()), 0U};
    }
    auto const& track = clip.tracks[cursor.track];
    cursor.key = std::min(cursor.key, track.times.size() - 1U);
    auto const source = std::shared_ptr<assets::AnimationSetAsset const>(record.payload_data(), animation);
    auto const title = [source, clip_index](std::size_t index) {
        auto const& channel = source->clips[clip_index].tracks[index];
        auto const& node = source->nodes[channel.index];
        return (node.name.empty() ? L"Node " + std::to_wstring(channel.index) : wide(node.name)) + L" · " + wide(channel.property);
    };
    auto& choose = button(list, "details.animation.track", {4.F, y, width - 8.F, 24.F}, title(cursor.track), [this, source, title, cursor] {
        auto const* anchor = tree.find("details.animation.track");
        if (!anchor) {
            return;
        }
        std::vector<MenuItem> items;
        auto const&           tracks = source->clips[cursor.clip].tracks;
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            if (assets::editable_animation_track(tracks[i])) {
                items.push_back({.id = "animation.track." + std::to_string(i), .label = title(i), .choose = [this, i] {
                                     scene_view().animation_cursor.track = i;
                                     scene_view().animation_cursor.key = 0;
                                     request();
                                 }});
            }
        }
        open_menu("menu.animation.track", anchor->bounds, std::move(items));
    });
    style_button(choose, Icon::None, false, false, false, true);
    tooltips[choose.id] = L"Track in the native animation set. Edits affect all players using this set.";
    y += row;
    auto const select_key = [this, source, cursor, entity](std::size_t index) {
        auto const time = source->clips[cursor.clip].tracks[cursor.track].times[index];
        scene_view().animation_cursor.key = index;
        send_asset({.action = AssetAction::ControlPreview,
                    .value = std::format(L"{}", time),
                    .entity = entity,
                    .preview = PreviewCommand::SeekClip});
        request();
    };
    auto& timeline = button(list, "details.animation.timeline", {4.F, y, width - 8.F, 25.F}, L"Preview selected key",
                            [select_key, current = cursor.key] { select_key(current); });
    timeline.value = std::format(L"Key {} of {}", cursor.key + 1U, track.times.size());
    timeline.on_paint = [source, cursor](Item const& item, DrawList& out) {
        auto const& clip = source->clips[cursor.clip];
        auto const& times = clip.tracks[cursor.track].times;
        auto const  box = item.bounds;
        float const span = std::max(1.F, box.width - 16.F);
        auto const  x = [&](float time) { return box.x + 8.F + (clip.duration_seconds > 0 ? time / clip.duration_seconds * span : 0.F); };
        surface(out, box, canvas, item.focused);
        out.rectangle({box.x + 8.F, box.y + 12.F, span, 1.F}, border);
        // Avoid drawing indistinguishable ticks on dense motion-capture tracks.
        float previous = box.x - 4.F;
        for (float time : times) {
            float const at = x(time);
            if (at >= previous + 3.F) {
                out.rectangle({at - 1.F, box.y + 8.F, 2.F, 9.F}, muted);
                previous = at;
            }
        }
        out.rectangle({x(times[cursor.key]) - 2.F, box.y + 3.F, 4.F, 19.F}, accent);
    };
    timeline.on_input = [source, cursor, select_key, fallback = std::move(timeline.on_input)](Item& item, InputEvent const& event) {
        if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
            auto const& clip = source->clips[cursor.clip];
            auto const& times = clip.tracks[cursor.track].times;
            auto const  fraction = (event.position.x - item.bounds.x - 8.F) / std::max(1.F, item.bounds.width - 16.F);
            auto const  time = std::clamp(fraction, 0.F, 1.F) * clip.duration_seconds;
            auto        it = std::ranges::lower_bound(times, time);
            if (it == times.end() || (it != times.begin() && time - *(it - 1) <= *it - time)) {
                --it;
            }
            select_key(static_cast<std::size_t>(it - times.begin()));
            return InputReply::Handled;
        }
        return fallback(item, event);
    };
    y += row;
    button(
        list, "details.animation.previous", {4.F, y, 46.F, 24.F}, L"Prev", [select_key, current = cursor.key] { select_key(current - 1U); },
        cursor.key > 0);
    button(
        list, "details.animation.next", {width - 50.F, y, 46.F, 24.F}, L"Next",
        [select_key, current = cursor.key] { select_key(current + 1U); }, cursor.key + 1U < track.times.size());
    label(list, "details.animation.key", {56.F, y, width - 112.F, 24.F}, std::format(L"Key {} / {}", cursor.key + 1U, track.times.size()));
    y += row;
    auto const field_for_key = [&](std::string id, std::wstring name, float value, std::optional<unsigned> component) {
        label(list, id + ".label", {4.F, y, width * .4F, 24.F}, name);
        assets::AnimationKeyEdit const edit{record.revision, clip_index, cursor.track, cursor.key, component};
        edit_field(list, std::move(id), {width * .43F, y, width * .55F, 24.F}, std::move(name), std::format(L"{}", value),
                   [this, edit, entity, animation_id = record.id](std::wstring input) {
                       send_asset({.action = AssetAction::EditAnimationKey,
                                   .asset = animation_id,
                                   .value = std::move(input),
                                   .entity = entity,
                                   .animation_key = edit});
                   });
        y += row;
    };
    field_for_key("details.animation.key.time", L"Time (s)", track.times[cursor.key], std::nullopt);
    auto const values = assets::animation_key_values(track, cursor.key);
    for (unsigned i = 0; i < values.size(); ++i) {
        auto const name = track.property == "weights" ? L"Weight " + std::to_wstring(i + 1) : std::wstring(1, L"XYZW"[i]);
        field_for_key("details.animation.key.value." + std::to_string(i), name, values[i], i);
    }
}
} // namespace tajs::editor
