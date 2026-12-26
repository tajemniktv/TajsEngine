#pragma once

#include "engine/renderer/frame/renderer.h"
#include "engine/runtime/play_session.h"
#include <atomic>
#include <mutex>

namespace tajs::application {
class PlayView {
public:
    // Only a new lifetime needs to rendezvous with recording. An admitted
    // frame may finish, but no older recording can start after activation.
    void activate(std::uint64_t epoch) {
        std::scoped_lock lock(submission_);
        epoch_.store(epoch);
    }

    [[nodiscard]] std::uint64_t epoch() const { return epoch_.load(); }
    [[nodiscard]] bool presented() const { return presented_epoch_.load() != 0 && presented_epoch_.load() == epoch(); }

    [[nodiscard]] bool apply(renderer::Renderer& renderer, runtime::PlayPublication const& frame, renderer::FrameOptions const& options) {
        auto candidate = reader_;
        if (!candidate.prepare(frame.version, epoch()))
            return false;
        auto const prior = reader_.prepared();
        bool const restart = prior.epoch != frame.version.epoch || renderer_ != renderer.diagnostics_id();
        if (restart || prior.scene != frame.version.scene)
            renderer.set_interactive_world(frame.snapshot(), options);
        if (restart)
            renderer.reset_surface_history();
        if (restart || prior.motion != frame.version.motion)
            renderer.camera_moved();
        reader_ = candidate;
        renderer_ = renderer.diagnostics_id();
        return true;
    }

    class Submission {
    public:
        [[nodiscard]] std::uint64_t commit() {
            owner_.reader_ = candidate_;
            owner_.presented_epoch_ = candidate_.prepared().epoch;
            lock_.unlock();
            return *skipped_;
        }

    private:
        friend class PlayView;
        Submission(PlayView& owner, runtime::PlayVersion version)
            : owner_(owner), lock_(owner.submission_), candidate_(owner.reader_), skipped_(candidate_.submit(version, owner.epoch())) {}
        PlayView&                    owner_;
        std::unique_lock<std::mutex> lock_;
        runtime::PlayReader          candidate_;
        std::optional<std::uint64_t> skipped_;
    };

    [[nodiscard]] std::optional<Submission> admit(runtime::PlayVersion version) {
        Submission submission(*this, version);
        if (!submission.skipped_) {
            return std::nullopt;
        }
        return submission;
    }

    template <class Submit> [[nodiscard]] std::optional<std::uint64_t> submit(runtime::PlayVersion version, Submit submit_frame) {
        auto submission = admit(version);
        if (!submission) {
            return std::nullopt;
        }
        submit_frame();
        return submission->commit();
    }

private:
    std::mutex           submission_;
    std::atomic_uint64_t epoch_{0};
    std::atomic_uint64_t presented_epoch_{0};
    std::uint64_t        renderer_ = 0;
    runtime::PlayReader  reader_;
};
} // namespace tajs::application
