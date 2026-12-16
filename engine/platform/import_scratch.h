#pragma once
#include <cstddef>
#include <new>
#include <functional>
#include <cstdint>
#include <span>
#include <iosfwd>
#include <limits>
#include <vector>
namespace tajs::platform {
// Grow large sequential products in a temporary file. The consumer sees a
// read-only mapping valid only during the callback.
void spool_import_product(std::function<void(std::ostream&)> const&                 encode,
                          std::function<void(std::span<std::uint8_t const>)> const& consume);

// For parser callbacks that supply exact allocation sizes on release.
// Large blocks use delete-on-close files. Allocation failure returns nullptr.
void* allocate_import_scratch(std::size_t size) noexcept;
void free_import_scratch(void* data, std::size_t size) noexcept;

template <class T> struct ScratchAllocator {
    using value_type = T;
    ScratchAllocator() = default;
    template <class U> ScratchAllocator(ScratchAllocator<U> const&) noexcept {}
    T* allocate(std::size_t count) {
        static_assert(alignof(T) <= alignof(std::max_align_t));
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
            throw std::bad_array_new_length();
        }
        auto data = allocate_import_scratch(count * sizeof(T));
        if (!data) {
            throw std::bad_alloc();
        }
        return static_cast<T*>(data);
    }
    void deallocate(T* data, std::size_t count) noexcept { free_import_scratch(data, count * sizeof(T)); }
    bool operator==(ScratchAllocator const&) const noexcept = default;
};
template <class T> using ScratchVector = std::vector<T, ScratchAllocator<T>>;
} // namespace tajs::platform
