#pragma once

#include <optional>

namespace tajs::editor {
struct DiagnosticsView;

struct TimelineSpan {
    double begin = 0, end = 0;
    [[nodiscard]] double duration() const { return end - begin; }
};

// All offsets in milliseconds from the selected viewport's CPU recording
// start. GPU comparisons use one calibration on one direct queue.
struct ViewportTimeline {
    TimelineSpan                record, submit, scene;
    std::optional<TimelineSpan> previous_scene, previous_list, list, present;
    [[nodiscard]] TimelineSpan window(unsigned zoom, unsigned page) const;
};
[[nodiscard]] std::optional<ViewportTimeline> viewport_timeline(DiagnosticsView const& state);
} // namespace tajs::editor
