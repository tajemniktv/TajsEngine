#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace tajs::diagnostics::detail {
// Fixed-lifetime bounded MPSC staging. A producer reserves one FIFO position,
// copies its trivially-copyable payload and publishes the slot with release.
// The single consumer checks readiness once; it never waits for a preempted
// producer. A pending earlier producer is not skipped, so a snapshot cursor
// cannot accidentally discard its eventual record. Full queues reject the new
// record explicitly; no producer acquires a consumer/history mutex.
template <typename Value, std::size_t Capacity> class StagingQueue {
    static_assert(Capacity > 1 && (Capacity & (Capacity - 1)) == 0);
    static_assert(std::is_trivially_copyable_v<Value>);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    struct Cell {
        std::atomic<std::uint64_t> sequence{0};
        Value                      value;
    };

public:
    StagingQueue() noexcept {
        for (std::size_t index = 0; index < Capacity; ++index) {
            cells_[index].sequence.store(index, std::memory_order_relaxed);
        }
    }
    StagingQueue(StagingQueue const&) = delete;
    StagingQueue& operator=(StagingQueue const&) = delete;
    bool push(Value value, std::atomic<std::uint64_t>& accepted) noexcept {
        return push_with(value, accepted, []() noexcept {});
    }
    // Internal construction seam also permits deterministic publication-race
    // tests. The callback must not throw after reserving a FIFO position.
    template <typename Reserved> bool push_with(Value value, std::atomic<std::uint64_t>& accepted, Reserved reserved) noexcept {
        static_assert(std::is_nothrow_invocable_v<Reserved>);
        auto position = write_.load(std::memory_order_relaxed);
        for (;;) {
            auto&      cell = cells_[static_cast<std::size_t>(position) & (Capacity - 1)];
            auto const sequence = cell.sequence.load(std::memory_order_acquire);
            if (sequence == position) {
                if (write_.compare_exchange_weak(position, position + 1, std::memory_order_relaxed)) {
                    reserved();
                    value.sequence = position + 1;
                    cell.value = value;
                    accepted.fetch_add(1, std::memory_order_relaxed);
                    cell.sequence.store(position + 1, std::memory_order_release);
                    return true;
                }
            } else if (sequence < position) {
                return false; // Capacity occupied/reserved; never wait for space.
            } else {
                position = write_.load(std::memory_order_relaxed);
            }
        }
    }
    // The owner serializes all consumers and never resets/reallocates this queue.
    bool pop(Value& value) noexcept {
        auto& cell = cells_[static_cast<std::size_t>(read_) & (Capacity - 1)];
        if (cell.sequence.load(std::memory_order_acquire) != read_ + 1) {
            return false;
        }
        value = cell.value;
        cell.sequence.store(read_ + Capacity, std::memory_order_release);
        ++read_;
        return true;
    }
    std::uint64_t consumed_sequence() const noexcept { return read_; }
    std::uint64_t reserved_sequence() const noexcept { return write_.load(std::memory_order_acquire); }

private:
    std::array<Cell, Capacity> cells_;
    alignas(64) std::atomic<std::uint64_t> write_{0};
    alignas(64) std::uint64_t read_ = 0;
};
} // namespace tajs::diagnostics::detail
