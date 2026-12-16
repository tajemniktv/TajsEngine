#pragma once

#include "engine/graphics/diagnostics/gpu_counters.h"
#include "engine/graphics/diagnostics/submission.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace tajs::editor {
struct GpaReading {
    std::uint64_t recording_id = 0, view_id = 0;
    std::string   counter, unit;
    double        value = 0;
};

class ViewportGpa {
public:
    ViewportGpa();
    [[nodiscard]] std::string status() const;
    [[nodiscard]] bool available() const;
    [[nodiscard]] bool pending() const;
    [[nodiscard]] std::uint64_t recording_id() const;
    [[nodiscard]] bool instrumented(std::uint64_t recording_id) const;
    void request(std::uint64_t view_id, std::string counter);
    std::optional<GpaReading> take();

    [[nodiscard]] bool requested(std::uint64_t view_id) const { return view_id && requested_.load() == view_id; }
    bool begin(std::uint64_t view_id, std::uint64_t recording_id, ID3D12Device& device, ID3D12GraphicsCommandList& list);
    void end_sample();
    void submitted(graphics::SubmissionSnapshot const& submission);
    void cancel();
    void close();

private:
    enum class Phase { Disabled, Idle, Armed, Recording, Waiting };
    void disable(std::string reason);
    std::unique_ptr<graphics::GpuCounters> counters_;
    mutable std::mutex                     mutex_;
    std::atomic<std::uint64_t>             requested_{0};
    Phase                                  phase_ = Phase::Disabled;
    GpaReading                             sample_;
    std::deque<std::uint64_t>              instrumented_;
    std::string                            status_, package_;
    std::chrono::steady_clock::time_point  deadline_;
};
} // namespace tajs::editor
