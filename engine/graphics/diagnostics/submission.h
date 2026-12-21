#pragma once

#include <cstdint>
#include <stdexcept>

namespace tajs::graphics {
// CPU-only lifecycle. A failed Present/validation call never makes executed work
// unsubmitted. Fence values and recording IDs belong to different namespaces.
enum class SubmissionPhase { Recording, Canceled, Executed, Fenced, Completed, Lost };
enum class SubmissionError { None, Recording, FenceSignal, Presentation, Validation, DeviceLost };

struct GpuClockCalibration {
    std::uint64_t queue_id = 0;
    std::uint64_t gpu_ticks = 0;
    std::uint64_t cpu_ticks = 0;
    std::uint64_t gpu_frequency = 0;
    std::uint64_t cpu_frequency = 0;
    std::uint64_t collection_begin_ns = 0;
    std::uint64_t collection_end_ns = 0;
    bool          valid = false;
};

struct SubmissionSnapshot {
    std::uint64_t       queue_id = 0;
    std::uint64_t       recording_id = 0;
    std::uint64_t       submission_id = 0;
    std::uint64_t       fence_value = 0;
    std::uint64_t       recording_begin_ns = 0;
    std::uint64_t       execute_ns = 0;
    std::uint64_t       completed_ns = 0;
    SubmissionPhase     phase = SubmissionPhase::Recording;
    SubmissionError     error = SubmissionError::None;
    std::int64_t        error_code = 0;
    GpuClockCalibration calibration;

    [[nodiscard]] bool executed() const {
        return phase == SubmissionPhase::Executed || phase == SubmissionPhase::Fenced || phase == SubmissionPhase::Completed ||
               (phase == SubmissionPhase::Lost && submission_id != 0);
    }
    [[nodiscard]] bool complete() const { return phase == SubmissionPhase::Completed; }
    [[nodiscard]] bool terminal() const {
        return phase == SubmissionPhase::Canceled || phase == SubmissionPhase::Completed || phase == SubmissionPhase::Lost;
    }
};

class SubmissionLifecycle {
public:
    SubmissionLifecycle(std::uint64_t queue, std::uint64_t recording, std::uint64_t begin_ns)
        : state_{.queue_id = queue, .recording_id = recording, .recording_begin_ns = begin_ns, .calibration = {}} {
        if (queue == 0 || recording == 0) {
            throw std::invalid_argument("Submission identities must be nonzero.");
        }
    }
    [[nodiscard]] SubmissionSnapshot const& snapshot() const { return state_; }
    void executed(std::uint64_t submission, std::uint64_t now_ns) {
        require(SubmissionPhase::Recording);
        if (submission == 0)
            throw std::invalid_argument("A submitted batch requires an identity.");
        state_.submission_id = submission;
        state_.execute_ns = now_ns;
        state_.phase = SubmissionPhase::Executed;
    }
    void fenced(std::uint64_t value) {
        require(SubmissionPhase::Executed);
        if (value == 0)
            throw std::invalid_argument("A submitted batch requires a completion fence.");
        state_.fence_value = value;
        state_.phase = SubmissionPhase::Fenced;
    }
    bool complete(std::uint64_t completed_fence, std::uint64_t now_ns) {
        if (state_.phase != SubmissionPhase::Fenced || completed_fence < state_.fence_value)
            return false;
        state_.phase = SubmissionPhase::Completed;
        state_.completed_ns = now_ns;
        return true;
    }
    void cancel(std::int64_t code = 0, std::uint64_t now_ns = 0) {
        require(SubmissionPhase::Recording);
        state_.phase = SubmissionPhase::Canceled;
        state_.error = SubmissionError::Recording;
        state_.error_code = code;
        state_.completed_ns = now_ns;
    }
    void fail(SubmissionError error, std::int64_t code) noexcept {
        // Preserve the first failure; presentation failure can be followed by
        // validation or device removal without discarding the original context.
        if (error != SubmissionError::None && state_.error == SubmissionError::None) {
            state_.error = error;
            state_.error_code = code;
        }
    }
    void lost(std::uint64_t now_ns, std::int64_t code = 0) noexcept {
        if (!state_.terminal()) {
            state_.phase = SubmissionPhase::Lost;
            state_.completed_ns = now_ns;
            fail(SubmissionError::DeviceLost, code);
        }
    }
    void calibration(GpuClockCalibration value) noexcept { state_.calibration = value; }

private:
    void require(SubmissionPhase phase) const {
        if (state_.phase != phase)
            throw std::logic_error("Invalid GPU submission diagnostic transition.");
    }
    SubmissionSnapshot state_;
};
} // namespace tajs::graphics
