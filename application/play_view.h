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

    [[nodiscard]] bool apply(renderer::Renderer& renderer, runtime::PlayPublication const& frame, renderer::FrameOptions const& options) {
        auto candidate = reader_;
        if (!candidate.prepare(frame.version, epoch()))
            return false;
        auto const prior = reader_.prepared();
        bool const restart = prior.epoch != frame.version.epoch;
        if (restart || prior.scene != frame.version.scene)
            renderer.set_interactive_world(frame.snapshot(), options);
        if (restart)
            renderer.reset_surface_history();
        if (restart || prior.motion != frame.version.motion)
            renderer.camera_moved();
        reader_ = candidate;
        return true;
    }

    template <class Submit> [[nodiscard]] std::optional<std::uint64_t> submit(runtime::PlayVersion version, Submit submit_frame) {
        std::scoped_lock lock(submission_);
        auto             candidate = reader_;
        auto const       skipped = candidate.submit(version, epoch());
        if (!skipped)
            return std::nullopt;
        submit_frame();
        reader_ = candidate;
        return skipped;
    }

private:
    std::mutex           submission_;
    std::atomic_uint64_t epoch_{0};
    runtime::PlayReader  reader_;
};
} // namespace tajs::application
