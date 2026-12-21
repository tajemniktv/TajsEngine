#include "engine/graphics/commands/command_queue.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/graphics/diagnostics/gpu_markers.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/diagnostics/resource_events.h"

#include <stdexcept>

namespace tajs::graphics {
#ifdef TAJS_WITH_NATIVE_TESTS
namespace {
thread_local ID3D12Device*   device_to_remove = nullptr;
thread_local DeviceLossPoint removal_point = DeviceLossPoint::BeforeExecute;

void remove_device_at_boundary(ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type, DeviceLossPoint point) {
    if (device_to_remove == &device && type == D3D12_COMMAND_LIST_TYPE_DIRECT && removal_point == point) {
        device_to_remove = nullptr;
        Microsoft::WRL::ComPtr<ID3D12Device5> removable;
        check(device.QueryInterface(IID_PPV_ARGS(&removable)), "Query the test device for forced removal");
        removable->RemoveDevice();
    }
}
} // namespace

void inject_device_loss_for_test(ID3D12Device& device, DeviceLossPoint point) {
    device_to_remove = &device;
    removal_point = point;
}
#endif

CommandQueue::QueuedResource::QueuedResource(ID3D12Resource* target) : resource(target) { track_retirement_hold(*target, true); }

CommandQueue::QueuedResource::~QueuedResource() {
    if (resource) {
        track_retirement_hold(*resource.Get(), false);
    }
}

CommandQueue::CommandQueue(ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type, bool copy_timestamps)
    : device_(device), type_(type), queue_id_(diagnostics::next_id()),
      timestamps_supported_(type != D3D12_COMMAND_LIST_TYPE_COPY || copy_timestamps), fence_(device) {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Queue.Create", diagnostics::Category::Startup);
    if (type != D3D12_COMMAND_LIST_TYPE_DIRECT && type != D3D12_COMMAND_LIST_TYPE_COMPUTE && type != D3D12_COMMAND_LIST_TYPE_COPY)
        throw std::invalid_argument("Unsupported submission queue type.");
    D3D12_COMMAND_QUEUE_DESC const queue_desc{
        .Type = type, .Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL, .Flags = D3D12_COMMAND_QUEUE_FLAG_NONE, .NodeMask = 0U};
    check(device.CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_)), "Create graphics queue");
    check(queue_->SetName(type == D3D12_COMMAND_LIST_TYPE_COMPUTE ? L"Compute queue"
                          : type == D3D12_COMMAND_LIST_TYPE_COPY  ? L"Copy queue"
                                                                  : L"Direct graphics queue"),
          "Name graphics queue");
    for (auto& slot : slots_) {
        check(device.CreateCommandAllocator(type, IID_PPV_ARGS(&slot.allocator)), "Create command allocator");
        check(device.CreateCommandList(0U, type, slot.allocator.Get(), nullptr, IID_PPV_ARGS(&slot.list)), "Create command list");
        check(slot.list->SetName(type == D3D12_COMMAND_LIST_TYPE_COMPUTE ? L"Compute command list"
                                 : type == D3D12_COMMAND_LIST_TYPE_COPY  ? L"Copy command list"
                                                                         : L"Direct graphics command list"),
              "Name graphics command list");
        check(slot.list->Close(), "Close initial command list");
    }
}

CommandQueue::~CommandQueue() {
    // Device destruction is the final ownership boundary. Never map queries whose
    // completion is unknown, even when a failure occurred after ExecuteCommandLists.
    if (!pending_.empty() && SUCCEEDED(device_loss_reason_))
        quarantine_device(device_.GetDeviceRemovedReason());
    if (FAILED(device_loss_reason_)) {
        return;
    }
    for (auto const& batch : pending_) {
        if (batch->lifecycle.snapshot().phase == SubmissionPhase::Recording)
            batch->lifecycle.cancel(0, diagnostics_nanoseconds());
        else
            batch->lifecycle.lost(diagnostics_nanoseconds());
        publish_batch(batch);
    }
}

void CommandQueue::quarantine_device(HRESULT const reason) noexcept {
    if (FAILED(device_loss_reason_) || SUCCEEDED(reason)) {
        return;
    }
    device_loss_reason_ = reason;
    state_ = State::Failed;
    // Keep this generation's outstanding claims until queue teardown. Loss
    // terminates the diagnostic result without supplying a completion fence.
    for (auto const& batch : pending_) {
        batch->lifecycle.lost(diagnostics_nanoseconds(), reason);
        publish_batch(batch);
    }
}

void CommandQueue::reject_lost_device(char const* operation) const {
    if (FAILED(device_loss_reason_)) {
        throw DeviceRemovedError(device_loss_reason_, operation);
    }
}

void CommandQueue::check_for_device_removal(char const* operation) {
    reject_lost_device(operation);
    if (HRESULT const reason = device_.GetDeviceRemovedReason(); FAILED(reason)) {
        quarantine_device(reason);
        check_device_removed(device_, operation);
    }
}

std::uint64_t CommandQueue::timestamp_frequency() const {
    UINT64 frequency = 0U;
    check(queue_->GetTimestampFrequency(&frequency), "Get graphics timestamp frequency");
    return frequency;
}

void CommandQueue::prepare_slot() try {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Queue.PrepareSlot", diagnostics::Category::Submit);
    reject_lost_device("Prepare graphics commands");
    if (state_ != State::Idle) {
        throw std::logic_error("The graphics queue cannot start a new command list.");
    }
    if (prepared_) {
        return;
    }
    auto& slot = slots_[slot_];
    fence_.wait(slot.fence);
    collect_diagnostics();
    slot.fence = 0U;
    slot.resources.clear();
    slot.retirements.clear();
    collect_retired();
    prepared_ = true;
} catch (DeviceRemovedError const& failure) {
    quarantine_device(failure.reason());
    throw;
}

void CommandQueue::keep_alive(std::span<ID3D12Resource* const> const resources) {
    if (state_ != State::Recording) {
        prepare_slot();
    }
    auto& kept = slots_[slot_].resources;
    kept.reserve(kept.size() + resources.size());
    for (auto* resource : resources) {
        if (resource != nullptr) {
            static_cast<void>(kept.emplace_back(resource));
        }
    }
}

ID3D12CommandQueue& CommandQueue::retain_mapping_target(ID3D12Resource& resource) {
    static_cast<void>(recording_list());
    pending_mappings_.emplace_back(&resource);
    return native();
}

void CommandQueue::defer_release(std::span<ID3D12Resource* const> const resources) {
    reject_lost_device("Retire graphics resources");
    if (state_ == State::Recording) {
        // The direct queue executes in order. This slot's fence also covers earlier uses.
        auto& kept = slots_[slot_].retirements;
        kept.reserve(kept.size() + resources.size());
        for (auto* resource : resources) {
            if (resource) {
                kept.emplace_back(resource);
                record_resource_retirement(*resource, active_->lifecycle.snapshot().recording_id, 0, queue_id_);
            }
        }
        return;
    }
    if (state_ != State::Idle) {
        throw std::logic_error("Cannot retire resources during command submission.");
    }
    collect_retired();
    auto const fence = fence_.latest();
    for (auto* resource : resources)
        if (resource)
            record_resource_retirement(*resource, 0, fence, queue_id_);
    if (resources.empty() || fence_.completed() >= fence) {
        return;
    }
    if (retired_.empty() || retired_.back().fence != fence) {
        retired_.push_back({.fence = fence, .resources = {}});
    }
    auto& kept = retired_.back().resources;
    kept.reserve(kept.size() + resources.size());
    for (auto* resource : resources) {
        if (resource != nullptr) {
            kept.emplace_back(resource);
        }
    }
}

std::size_t CommandQueue::retired_resource_count() const {
    std::size_t count = 0U;
    for (auto const& batch : retired_) {
        count += batch.resources.size();
    }
    return count;
}

void CommandQueue::collect_retired() {
    auto const completed = fence_.completed();
    while (!retired_.empty() && retired_.front().fence <= completed) {
        retired_.pop_front();
    }
}

ID3D12GraphicsCommandList7& CommandQueue::begin() {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Queue.Begin", diagnostics::Category::Submit);
    prepare_slot();
    auto& slot = slots_[slot_];
    state_ = State::Failed;
    check(slot.allocator->Reset(), "Reset command allocator");
    check(slot.list->Reset(slot.allocator.Get(), nullptr), "Reset command list");
    auto       batch = std::make_shared<DiagnosticBatch>(queue_id_, diagnostics::next_id(), diagnostics_nanoseconds());
    auto const options = graphics_diagnostics_options();
    if (options.gpu_timestamps && timestamps_supported_) {
        if (!slot.envelope) {
            auto const heap =
                type_ == D3D12_COMMAND_LIST_TYPE_COPY ? D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP : D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
            slot.envelope = std::make_shared<GpuTimestamps>(device_, timestamp_frequency(), 1U, heap);
        }
        batch->envelope = slot.envelope;
    }
    pending_.push_back(batch);
    active_ = std::move(batch);
    state_ = State::Recording;
    active_->marker = begin_gpu_event(*slot.list.Get(), "GPU.Submission.Envelope", active_->lifecycle.snapshot().recording_id);
    if (active_->envelope)
        active_->envelope->stamp(*slot.list.Get(), 0);
    return *slot.list.Get();
}

ID3D12GraphicsCommandList7* CommandQueue::try_begin() {
    collect_diagnostics();
    if (state_ != State::Idle) {
        throw std::logic_error("The graphics queue cannot start a new command list.");
    }
    if (fence_.completed() < slots_[slot_].fence) {
        return nullptr;
    }
    return &begin();
}

ID3D12GraphicsCommandList7& CommandQueue::recording_list() const {
    reject_lost_device("Record graphics commands");
    if (state_ != State::Recording) {
        throw std::logic_error("The graphics command list is not recording.");
    }
    return *slots_[slot_].list.Get();
}

void CommandQueue::execute() {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Queue.Execute", diagnostics::Category::Submit);
    auto& list = recording_list();
    state_ = State::Failed;
    if (active_->envelope) {
        active_->envelope->stamp(list, 1);
        active_->envelope->resolve(list);
    }
    if (active_->marker)
        end_gpu_event(list);
    active_->marker = false;
    HRESULT const closed = list.Close();
    if (FAILED(closed)) {
        check_for_device_removal("Close command list");
        active_->lifecycle.cancel(closed, diagnostics_nanoseconds());
        collect_diagnostics();
        check(closed, "Close command list");
    }
    GpuClockCalibration calibration;
    calibration.queue_id = queue_id_;
    if (active_->envelope) {
        calibration.gpu_frequency = timestamp_frequency();
        LARGE_INTEGER cpu_frequency{};
        if (QueryPerformanceFrequency(&cpu_frequency))
            calibration.cpu_frequency = static_cast<std::uint64_t>(cpu_frequency.QuadPart);
        calibration.collection_begin_ns = diagnostics_nanoseconds();
        calibration.valid =
            SUCCEEDED(queue_->GetClockCalibration(&calibration.gpu_ticks, &calibration.cpu_ticks)) && calibration.cpu_frequency != 0;
        calibration.collection_end_ns = diagnostics_nanoseconds();
        auto correlation =
            diagnostics::make_event(diagnostics::EventKind::ClockCalibration, diagnostics::Category::Submit, "GPU.Queue.ClockCalibration",
                                    "GPU ticks paired with Windows QPC; collection bracket is CPU monotonic nanoseconds");
        correlation.related_id = active_->lifecycle.snapshot().recording_id;
        correlation.status = calibration.valid ? diagnostics::Status::Valid : diagnostics::Status::Unsupported;
        correlation.payload = {calibration.gpu_ticks, calibration.cpu_ticks, calibration.gpu_frequency, calibration.cpu_frequency};
        correlation.value = static_cast<double>(calibration.collection_end_ns - calibration.collection_begin_ns);
        diagnostics::set_unit(correlation, "collection_ns");
        static_cast<void>(diagnostics::record(correlation));
    }
    active_->lifecycle.calibration(calibration);
    ID3D12CommandList* const command_list = &list;
#ifdef TAJS_WITH_NATIVE_TESTS
    remove_device_at_boundary(device_, type_, DeviceLossPoint::BeforeExecute);
#endif
    check_for_device_removal("Before executing graphics commands");
    queue_->ExecuteCommandLists(1U, &command_list);
    active_->lifecycle.executed(diagnostics::next_id(), diagnostics_nanoseconds());
    last_batch_ = active_;
    state_ = State::Submitted;
    auto event = diagnostics::make_event(diagnostics::EventKind::Submission, diagnostics::Category::Submit, "GPU.Submission.Executed");
    event.publication = diagnostics::PublicationStage::Executed;
    event.id = active_->lifecycle.snapshot().submission_id;
    event.related_id = active_->lifecycle.snapshot().recording_id;
    event.payload = {queue_id_, 0, calibration.gpu_ticks, calibration.cpu_ticks};
    diagnostics::set_detail(event, type_ == D3D12_COMMAND_LIST_TYPE_COMPUTE ? "queue=compute"
                                   : type_ == D3D12_COMMAND_LIST_TYPE_COPY  ? "queue=copy"
                                                                            : "queue=direct");
    static_cast<void>(diagnostics::record(event));
#ifdef TAJS_WITH_NATIVE_TESTS
    remove_device_at_boundary(device_, type_, DeviceLossPoint::AfterExecute);
#endif
    check_for_device_removal("After executing graphics commands");
}

void CommandQueue::retire(bool const wait) try {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Queue.Retire", diagnostics::Category::Submit);
    reject_lost_device("Retire graphics commands");
    if (state_ != State::Submitted) {
        throw std::logic_error("There is no submitted graphics command list to retire.");
    }
    state_ = State::Failed;
    try {
        auto& slot = slots_[slot_];
        slot.fence = fence_.signal(*queue_.Get());
        slot.mappings.swap(pending_mappings_);
        active_->lifecycle.fenced(slot.fence);
        auto const& submitted = active_->lifecycle.snapshot();
        auto mapping = diagnostics::make_event(diagnostics::EventKind::Submission, diagnostics::Category::Submit, "GPU.Submission.Fenced");
        mapping.publication = diagnostics::PublicationStage::Fenced;
        mapping.related_id = submitted.submission_id;
        mapping.payload = {queue_id_, fence_.diagnostics_id(), submitted.fence_value, submitted.recording_id};
        static_cast<void>(diagnostics::record(mapping));
    } catch (DeviceRemovedError const&) {
        throw;
    } catch (...) {
        active_->lifecycle.fail(SubmissionError::FenceSignal, 0);
        throw;
    }
    active_.reset();
    slot_ = (slot_ + 1U) % slot_count;
    prepared_ = false;
    state_ = State::Idle;
    if (wait) {
        // The Device still has to attach Present/validation errors. Collection
        // happens after that, even if the fence is already complete here.
        fence_.wait(fence_.latest());
    }
} catch (DeviceRemovedError const& failure) {
    quarantine_device(failure.reason());
    throw;
}

void CommandQueue::wait_idle() try {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Queue.WaitIdle", diagnostics::Category::Wait);
    check_for_device_removal("Wait for graphics queue");
    if (active_ && active_->lifecycle.snapshot().phase == SubmissionPhase::Executed) {
        // Recover an executed-but-unfenced batch. A later successful signal on
        // this queue covers its commands; an unrelated old fence does not.
        state_ = State::Submitted;
        retire(false);
    } else if (!pending_mappings_.empty()) {
        // A mapping may have been queued before a pre-execution failure.
        // Recover a fence for that queue work even without a submitted list.
        static_cast<void>(fence_.signal(native()));
    }
    fence_.wait(fence_.latest());
    pending_mappings_.clear();
    collect_diagnostics();
    for (auto& slot : slots_) {
        if (slot.fence != 0U) {
            slot.resources.clear();
            slot.retirements.clear();
            slot.fence = 0U;
        }
    }
    collect_retired();
} catch (DeviceRemovedError const& failure) {
    quarantine_device(failure.reason());
    throw;
}

void CommandQueue::observe_recording(CompletionObserver observer) {
    static_cast<void>(recording_list());
    active_->observers.push_back(std::move(observer));
}

void CommandQueue::retain_recording_owner(std::shared_ptr<void const> owner) {
    static_cast<void>(recording_list());
    if (owner.use_count() != 0)
        active_->owners.push_back(std::move(owner));
}

SubmissionSnapshot CommandQueue::recording_snapshot() const {
    static_cast<void>(recording_list());
    return active_->lifecycle.snapshot();
}

void CommandQueue::note_submission_error(SubmissionError error, std::int64_t code) noexcept {
    if (last_batch_)
        last_batch_->lifecycle.fail(error, code);
}

void CommandQueue::cancel_recording() {
    check_for_device_removal("Cancel graphics recording");
    if (state_ != State::Recording)
        throw std::logic_error("Only unsubmitted graphics recording can be canceled.");
    if (active_->marker)
        end_gpu_event(*slots_[slot_].list.Get());
    static_cast<void>(slots_[slot_].list->Close());
    active_->lifecycle.cancel(0, diagnostics_nanoseconds());
    state_ = State::Failed;
    auto& slot = slots_[slot_];
    slot.resources.clear();
    // Superseded resources may still be read by earlier submissions.
    auto& held = slot.retirements;
    if (!held.empty()) {
        auto const fence = fence_.latest();
        if (fence && fence_.completed() < fence) {
            retired_.push_back({.fence = fence, .resources = {}});
            retired_.back().resources.swap(held);
        } else {
            held.clear();
        }
    }
    if (!pending_mappings_.empty()) {
        // A signal after UpdateTileMappings covers it without waiting for the GPU.
        slot.fence = fence_.signal(native());
        slot.mappings.swap(pending_mappings_);
        slot_ = (slot_ + 1U) % slot_count;
    }
    active_.reset();
    state_ = State::Idle;
    prepared_ = false;
    collect_diagnostics();
}

void CommandQueue::collect_diagnostics() {
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Diagnostics.Collect", diagnostics::Category::Capture);
    reject_lost_device("Collect graphics diagnostics");
    auto completed = std::uint64_t{0};
    try {
        completed = fence_.completed();
    } catch (DeviceRemovedError const& failure) {
        quarantine_device(failure.reason());
        throw;
    }
    // The copy queue collects completions even when it does not reuse a
    // slot. Release mapping backing at the covering fence in either case.
    for (auto& slot : slots_) {
        if (slot.fence != 0U && slot.fence <= completed) {
            slot.mappings.clear();
        }
    }
    for (auto it = pending_.begin(); it != pending_.end();) {
        auto const& lifecycle = (*it)->lifecycle;
        if (!lifecycle.snapshot().terminal())
            static_cast<void>((*it)->lifecycle.complete(completed, diagnostics_nanoseconds()));
        if (!lifecycle.snapshot().terminal()) {
            ++it;
            continue;
        }
        auto batch = std::move(*it);
        it = pending_.erase(it);
        publish_batch(batch);
    }
}

void CommandQueue::publish_batch(std::shared_ptr<DiagnosticBatch> const& batch) noexcept {
    auto const& snapshot = batch->lifecycle.snapshot();
    auto event = diagnostics::make_event(diagnostics::EventKind::Submission, diagnostics::Category::Submit, "GPU.Submission.Terminal");
    event.related_id = snapshot.submission_id ? snapshot.submission_id : snapshot.recording_id;
    event.status = snapshot.complete() && snapshot.error == SubmissionError::None ? diagnostics::Status::Valid
                   : snapshot.phase == SubmissionPhase::Canceled                  ? diagnostics::Status::Canceled
                                                                                  : diagnostics::Status::Error;
    event.payload = {snapshot.queue_id, snapshot.recording_id, snapshot.fence_value, static_cast<std::uint64_t>(snapshot.error)};
    diagnostics::set_detail(event, snapshot.complete() ? "phase=completed; GPU fence observed; API error is retained separately"
                                   : snapshot.phase == SubmissionPhase::Canceled ? "phase=canceled; commands not executed"
                                                                                 : "phase=lost; GPU completion unobserved");
    static_cast<void>(diagnostics::record(event));
    if (snapshot.complete() && batch->envelope) {
        try {
            auto const timing = batch->envelope->read_result(snapshot.calibration);
            auto gpu = diagnostics::make_event(diagnostics::EventKind::GpuPass, diagnostics::Category::Render, "GPU.Submission.Envelope");
            gpu.related_id = snapshot.submission_id;
            gpu.status = timing.status;
            gpu.value = timing.milliseconds.front();
            diagnostics::set_unit(gpu, "ms");
            gpu.payload = {timing.ticks.front(), timing.ticks.back(), timing.frequency, snapshot.queue_id};
            static_cast<void>(diagnostics::record(gpu));
        } catch (...) {
            auto error = diagnostics::make_event(diagnostics::EventKind::Diagnostic, diagnostics::Category::Device,
                                                 "GPU.Submission.TimestampReadFailed");
            error.status = diagnostics::Status::Error;
            error.related_id = snapshot.submission_id;
            static_cast<void>(diagnostics::record(error));
        }
    }
    for (auto const& observer : batch->observers) {
        try {
            observer(snapshot);
        } catch (...) {
            auto error =
                diagnostics::make_event(diagnostics::EventKind::Diagnostic, diagnostics::Category::Device, "GPU.Submission.ObserverFailed");
            error.status = diagnostics::Status::Error;
            error.related_id = snapshot.recording_id;
            static_cast<void>(diagnostics::record(error));
        }
    }
    if (SUCCEEDED(device_loss_reason_)) {
        batch->owners.clear();
    }
}
} // namespace tajs::graphics
