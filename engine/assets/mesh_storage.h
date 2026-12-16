#pragma once

#include <algorithm>
#include <memory>
#include <memory_resource>
#include <vector>

namespace tajs::assets {
// A published primitive can outlive the reader that staged it. Retain the
// backing block in its allocator, including when a vector is moved out.
// Copies used for editing, deformation and runtime geometry use ordinary RAM.
template <class T> struct MeshAllocator {
    using value_type = T;
    using propagate_on_container_move_assignment = std::true_type;
    using propagate_on_container_swap = std::true_type;
    std::shared_ptr<std::pmr::memory_resource> storage;
    MeshAllocator() = default;
    explicit MeshAllocator(std::shared_ptr<std::pmr::memory_resource> block) : storage(std::move(block)) {}
    template <class U> MeshAllocator(MeshAllocator<U> const& other) noexcept : storage(other.storage) {}
    MeshAllocator select_on_container_copy_construction() const noexcept { return {}; }
    T* allocate(std::size_t n) {
        if (!storage) {
            return std::allocator<T>{}.allocate(n);
        }
        return std::pmr::polymorphic_allocator<T>{storage.get()}.allocate(n);
    }
    void deallocate(T* p, std::size_t n) noexcept {
        if (storage) {
            std::pmr::polymorphic_allocator<T>{storage.get()}.deallocate(p, n);
        } else {
            std::allocator<T>{}.deallocate(p, n);
        }
    }
    bool operator==(MeshAllocator const&) const noexcept = default;
};

template <class T> class MeshStream final : public std::vector<T, MeshAllocator<T>> {
    using Base = std::vector<T, MeshAllocator<T>>;

public:
    using Base::Base;
    using Base::operator=;
    MeshStream() = default;
    MeshStream(std::vector<T> const& source) : Base(source.begin(), source.end()) {}
    friend bool operator==(MeshStream const& a, MeshStream const& b) { return std::ranges::equal(a, b); }
};
} // namespace tajs::assets
