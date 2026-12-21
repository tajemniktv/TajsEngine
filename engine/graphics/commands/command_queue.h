#pragma once

#include "engine/graphics/synchronization/fence.h"
#include "engine/graphics/diagnostics/submission.h"

#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace tajs::graphics {
class GpuTimestamps;
class CommandQueue {
public:
    explicit CommandQueue(ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT,
                          bool copy_timestamps = false);
    ~CommandQueue();

    [[nodiscard]] ID3D12CommandQueue& native() const { return *queue_.Get(); }
    [[nodiscard]] std::uint64_t timestamp_frequency() const;
    ID3D12GraphicsCommandList7& begin();
    ID3D12GraphicsCommandList7* try_begin();
    [[nodiscard]] HANDLE frame_slot_event() { return fence_.readiness_event(slots_[slot_].fence); }
    [[nodiscard]] HANDLE submission_event(std::uint64_t submission) { return fence_.readiness_event(submission); }
    [[nodiscard]] ID3D12GraphicsCommandList7& recording_list() const;
    void execute();
    using CompletionObserver = std::function<void(SubmissionSnapshot const&)>;
    void observe_recording(CompletionObserver observer);
    void retain_recording_owner(std::shared_ptr<void const> owner);
    [[nodiscard]] SubmissionSnapshot recording_snapshot() const;
    [[nodiscard]] SubmissionSnapshot last_submission_snapshot() const {
        return last_batch_ ? last_batch_->lifecycle.snapshot() : SubmissionSnapshot{};
    }
    [[nodiscard]] bool is_recording() const { return state_ == State::Recording; }
    void collect_diagnostics();
    void quarantine_device(HRESULT reason) noexcept;
    void note_submission_error(SubmissionError error, std::int64_t code = 0) noexcept;
    void cancel_recording();
    [[nodiscard]] std::uint64_t diagnostics_id() const { return queue_id_; }
    static constexpr unsigned slot_count = 3;
    [[nodiscard]] unsigned slot() const { return slot_; }
    void prepare_slot();
    void keep_alive(std::span<ID3D12Resource* const> resources);
    // Queue mappings execute even if the command list is discarded.
    ID3D12CommandQueue& retain_mapping_target(ID3D12Resource& resource);
    void defer_release(std::span<ID3D12Resource* const> resources);
    [[nodiscard]] std::size_t retired_resource_count() const;
    void retire(bool wait);
    [[nodiscard]] ID3D12Fence& native_fence() const { return fence_.native(); }
    [[nodiscard]] std::uint64_t last_submission() const { return fence_.latest(); }
    [[nodiscard]] bool submission_complete(std::uint64_t const submission) const { return fence_.completed() >= submission; }
    void wait_idle();

private:
    enum class State { Idle, Recording, Submitted, Failed };
    struct DiagnosticBatch;

    void collect_retired();
    void reject_lost_device(char const* operation) const;
    void check_for_device_removal(char const* operation);
    void publish_batch(std::shared_ptr<DiagnosticBatch> const& batch) noexcept;

    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
    ID3D12Device&                              device_;
    D3D12_COMMAND_LIST_TYPE                    type_;
    std::uint64_t                              queue_id_;

    bool timestamps_supported_;

    struct QueuedResource {
        explicit QueuedResource(ID3D12Resource* target);
        QueuedResource(QueuedResource&&) noexcept = default;
        ~QueuedResource();
        Microsoft::WRL::ComPtr<ID3D12Resource> resource;
    };

    struct SubmissionSlot {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator>      allocator;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7>  list;
        std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> resources;
        std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> mappings;
        std::vector<QueuedResource>                         retirements;
        std::uint64_t                                       fence = 0;
        std::shared_ptr<GpuTimestamps>                      envelope;
    };

    struct RetiredBatch {
        std::uint64_t               fence;
        std::vector<QueuedResource> resources;
    };

    std::array<SubmissionSlot, slot_count>              slots_;
    std::deque<RetiredBatch>                            retired_;
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> pending_mappings_;
    struct DiagnosticBatch {
        explicit DiagnosticBatch(std::uint64_t queue, std::uint64_t recording, std::uint64_t begin) : lifecycle(queue, recording, begin) {}
        SubmissionLifecycle                      lifecycle;
        std::vector<CompletionObserver>          observers;
        std::vector<std::shared_ptr<void const>> owners;
        std::shared_ptr<GpuTimestamps>           envelope;
        bool                                     marker = false;
    };
    std::deque<std::shared_ptr<DiagnosticBatch>> pending_;
    std::shared_ptr<DiagnosticBatch>             active_;
    std::shared_ptr<DiagnosticBatch>             last_batch_;
    unsigned                                     slot_ = 0;
    bool                                         prepared_ = false;
    Fence                                        fence_;
    State                                        state_ = State::Idle;
    HRESULT                                      device_loss_reason_ = S_OK;
};
} // namespace tajs::graphics
