#pragma once

#include "engine/core/diagnostics/diagnostics.h"

#include <chrono>
#include <thread>

namespace tajs::diagnostics::detail {
struct PendingPublications {
    std::uint64_t events = 0;
    std::uint64_t frames = 0;
};
// Collector-only cooperative grace for reservations that already existed at stop.
// It neither waits on the GPU nor retries a producer operation. A stalled head
// can also hold later ready slots; the result counts pending FIFO positions,
// not proven drops. The same helper is exercised with deterministic paused
// producers in the portable contract tests. A read may itself wait on a consumer
// lock or history copy; this is not a hard upper bound on total shutdown latency.
template <typename Read, typename Collect>
PendingPublications drain_publication_cut(PublicationCut const& cut, Read read, Collect collect,
                                          std::chrono::milliseconds grace = std::chrono::milliseconds(100)) {
    auto const deadline = std::chrono::steady_clock::now() + grace;
    for (;;) {
        auto snapshot = read();
        collect(snapshot);
        PendingPublications const pending{cut.event_sequence > snapshot.event_cursor ? cut.event_sequence - snapshot.event_cursor : 0,
                                          cut.frame_sequence > snapshot.frame_cursor ? cut.frame_sequence - snapshot.frame_cursor : 0};
        if ((pending.events == 0 && pending.frames == 0) || std::chrono::steady_clock::now() >= deadline) {
            return pending;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
} // namespace tajs::diagnostics::detail
