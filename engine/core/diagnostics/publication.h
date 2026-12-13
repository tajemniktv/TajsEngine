#pragma once

#include "engine/core/diagnostics/diagnostics.h"

namespace tajs::diagnostics {
struct PublicationKey {
    Id world_id = 0;
    Id view_id = 0;
    Id source_revision = 0;
    Id request_id = 0;
    bool operator==(PublicationKey const&) const = default;
};

struct PublicationOperation {
    PublicationKey key;
    Id             frame_id = 0;
    Id             recording_id = 0;
    Id             submission_id = 0;
    Id             fence_value = 0;
    std::uint32_t  sample_begin = 0;
    std::uint32_t  sample_end = 0;
    Status         gpu_status = Status::NotRecorded;
};

// The consumer keeps a compact working set even after ordinary event history
// wraps. No new locks, allocations or GPU queries on producer threads.
struct PublicationFailureRecord {
    PublicationOperation                 last_accepted;
    PublicationOperation                 last_completed;
    PublicationOperation                 last_failed;
    std::array<PublicationOperation, 16> pending{};
    std::size_t                          count = 0;
    std::uint64_t                        evictions = 0;
    std::uint64_t                        staging_drops = 0;

    void observe(Event const& event) noexcept;
    [[nodiscard]] std::string report() const;
};

void record_publication(PublicationKey key, PublicationStage stage, Recorder& destination = recorder(), Id frame_id = 0,
                        Id recording_id = 0, std::uint32_t sample_begin = 0, std::uint32_t sample_end = 0, Status status = Status::Valid,
                        Status gpu_status = Status::NotRecorded) noexcept;

// A newer request supersedes only unaccepted work. Frames recorded during
// replacement must still reference the last successfully published source.
class PublicationTracker {
public:
    explicit PublicationTracker(Id view_id, Recorder& destination = recorder()) : view_id_(view_id), destination_(destination) {}
    ~PublicationTracker() { abandon(); }
    PublicationTracker(PublicationTracker const&) = delete;
    PublicationTracker& operator=(PublicationTracker const&) = delete;

    void queue(Id revision) noexcept {
        if (pending_.request_id) {
            record_publication(pending_, PublicationStage::Replaced, destination_);
        }
        pending_ = {world_id_, view_id_, revision, next_id()};
        record_publication(pending_, PublicationStage::Queued, destination_);
    }
    [[nodiscard]] bool current(Id revision) const noexcept { return pending_.request_id && revision == pending_.source_revision; }
    void finish(Id revision, bool accepted) noexcept {
        if (!current(revision)) {
            return;
        }
        if (accepted) {
            active_ = pending_;
        }
        record_publication(pending_, accepted ? PublicationStage::Accepted : PublicationStage::Failed, destination_);
        pending_ = {};
    }
    void abandon() noexcept {
        if (pending_.request_id) {
            record_publication(pending_, PublicationStage::Abandoned, destination_);
        }
        pending_ = {};
        active_ = {};
    }
    [[nodiscard]] PublicationKey active() const noexcept { return active_; }

private:
    Id const       world_id_ = next_id();
    Id const       view_id_;
    Recorder&      destination_;
    PublicationKey pending_;
    PublicationKey active_;
};
} // namespace tajs::diagnostics
