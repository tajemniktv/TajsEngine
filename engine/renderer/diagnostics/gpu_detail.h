#pragma once

#include "engine/renderer/diagnostics/completed_frame.h"
#include <cstring>
#include <functional>
#include <utility>

namespace tajs::renderer {
// Storage follows the submitted recording. Only the query heap and readback
// buffer are reused, under the same frame-slot fence as stage timestamps.
class GpuDetails {
public:
    static constexpr unsigned capacity = 512;
    explicit GpuDetails(std::shared_ptr<graphics::GpuTimestamps> timer) : timer_(std::move(timer)) {}
    Stage                                  stage = Stage::Count;
    Microsoft::WRL::ComPtr<ID3D12Resource> path_readback;

    void resolve(ID3D12GraphicsCommandList& list) const { timer_->resolve_prefix(list, count_); }
    void publish(CompletedRenderFrame& frame) {
        frame.details_truncated = truncated_;
        if (path_readback) {
            auto const                      count = frame.plan.effective.reference_bounces;
            D3D12_RANGE const               range{0, sizeof(PathBounceCounters) * count};
            std::vector<PathBounceCounters> rows(count);
            void*                           data = nullptr;
            if (SUCCEEDED(path_readback->Map(0, &range, &data))) {
                std::memcpy(rows.data(), data, range.End);
                constexpr D3D12_RANGE no_write{};
                path_readback->Unmap(0, &no_write);
                frame.path_bounces = std::move(rows);
            } else {
                frame.details_truncated = true;
            }
        }
        if (!count_)
            return;
        auto const data = timer_->read_prefix(count_);
        for (auto& entry : entries_) {
            auto const stage_index = static_cast<unsigned>(entry.detail.stage);
            if (data.status == diagnostics::Status::Valid && frame.gpu.status == diagnostics::Status::Valid &&
                frame.gpu.frequency == data.frequency && stage_index + 1 < frame.gpu.ticks.size() && entry.end > entry.begin &&
                entry.end < data.ticks.size() && data.ticks[entry.begin] >= frame.gpu.ticks[stage_index] &&
                data.ticks[entry.end] <= frame.gpu.ticks[stage_index + 1]) {
                entry.detail.milliseconds =
                    1000. * static_cast<double>(data.ticks[entry.end] - data.ticks[entry.begin]) / static_cast<double>(data.frequency);
                entry.detail.valid = true;
            }
            frame.gpu_details.push_back(std::move(entry.detail));
        }
    }

private:
    friend class GpuDetailScope;
    struct Entry {
        GpuDetail detail;
        unsigned  begin, end;
    };
    std::shared_ptr<graphics::GpuTimestamps> timer_;
    std::vector<Entry>                       entries_;
    unsigned                                 count_ = 0, parent_ = ~0U;
    bool                                     truncated_ = false;
};

// Bind only while recording this command list. Restore an outer recording
// on return or exception, and ignore calls made for a different list.
struct GpuDetailRecording {
    inline static thread_local GpuDetailRecording* current = nullptr;
    GpuDetailRecording*                            previous;
    ID3D12GraphicsCommandList&                     list;
    GpuDetails*                                    details;
    GpuDetailRecording(ID3D12GraphicsCommandList& commands, GpuDetails* target) : previous(current), list(commands), details(target) {
        current = target ? this : nullptr;
    }
    ~GpuDetailRecording() { current = previous; }
    GpuDetailRecording(GpuDetailRecording const&) = delete;
    GpuDetailRecording& operator=(GpuDetailRecording const&) = delete;
};
class GpuDetailScope {
public:
    template <class Label> GpuDetailScope(ID3D12GraphicsCommandList& list, Label&& label) {
        auto* current = GpuDetailRecording::current;
        if (!current || &current->list != &list || current->details->stage == Stage::Count)
            return;
        auto& d = *current->details;
        // Reserve both endpoints at entry, even for nested scopes.
        if (d.entries_.size() == GpuDetails::capacity) {
            d.truncated_ = true;
            return;
        }
        GpuDetail detail;
        detail.stage = d.stage;
        detail.parent = d.parent_;
        if constexpr (std::invocable<Label>)
            detail.label = label();
        else
            detail.label = label;
        d.entries_.push_back({std::move(detail), d.count_, 0});
        d.parent_ = static_cast<unsigned>(d.entries_.size() - 1);
        d.timer_->stamp(list, d.count_++);
        recording_ = current;
    }
    GpuDetailScope(GpuDetailScope const&) = delete;
    GpuDetailScope& operator=(GpuDetailScope const&) = delete;
    ~GpuDetailScope() {
        if (!recording_)
            return;
        auto& d = *recording_->details;
        auto& entry = d.entries_[d.parent_];
        entry.end = d.count_;
        d.timer_->stamp(recording_->list, d.count_++);
        d.parent_ = entry.detail.parent;
    }

private:
    GpuDetailRecording* recording_ = nullptr;
};
template <class Label> [[nodiscard]] GpuDetailScope gpu_detail(ID3D12GraphicsCommandList& list, Label&& label) {
    return GpuDetailScope(list, std::forward<Label>(label));
}
} // namespace tajs::renderer
