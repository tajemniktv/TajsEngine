#include "engine/assets/mesh_asset.h"
#include "engine/platform/import_scratch.h"
#include <mutex>
#include <stdexcept>

namespace tajs::assets {
namespace {
// Group small primitives into a single mapped allocation. No file handles
// are retained by the reader after stage(), only by the live mesh streams.
class GeometryBlock final : public std::pmr::memory_resource {
public:
    explicit GeometryBlock(std::size_t capacity) : capacity_(capacity), data_(platform::allocate_import_scratch(capacity)) {
        if (!data_) {
            throw std::runtime_error("Could not allocate geometry staging file. Check temporary drive space.");
        }
    }
    ~GeometryBlock() override { platform::free_import_scratch(data_, capacity_); }

private:
    void* do_allocate(std::size_t size, std::size_t alignment) override {
        std::scoped_lock lock(mutex_);
        void*            location = static_cast<std::byte*>(data_) + cursor_;
        auto             available = capacity_ - cursor_;
        if (!std::align(alignment, size, location, available)) {
            return std::pmr::new_delete_resource()->allocate(size, alignment);
        }
        cursor_ = capacity_ - available + size;
        return location;
    }
    void do_deallocate(void* p, std::size_t size, std::size_t alignment) override {
        auto const address = reinterpret_cast<std::uintptr_t>(p);
        auto const start = reinterpret_cast<std::uintptr_t>(data_);
        if (address < start || address - start >= capacity_) {
            std::pmr::new_delete_resource()->deallocate(p, size, alignment);
        }
    }
    bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override { return this == &other; }
    std::mutex  mutex_;
    std::size_t capacity_, cursor_ = 0;
    void*       data_;
};

} // namespace

void GeometryStaging::stage(MeshAsset& mesh) {
    constexpr std::size_t stream_limit = 1ULL << 30;
    if (mesh.vertices.size() > stream_limit / sizeof(MeshVertex) || mesh.indices.size() > stream_limit / sizeof(std::uint32_t)) {
        throw std::length_error("Individual mesh exceeds the native geometry stream limit.");
    }
    auto const size = mesh.vertices.size() * sizeof(MeshVertex) + mesh.indices.size() * sizeof(std::uint32_t);
    if (!block_ && size <= inline_remaining_) {
        inline_remaining_ -= size;
        return;
    }
    if (size > remaining_) {
        remaining_ = std::max<std::size_t>(size, 8U << 20);
        block_ = std::make_shared<GeometryBlock>(remaining_);
    }
    auto const stage_stream = [&]<class T>(MeshStream<T>& stream) {
        static_assert(alignof(T) <= alignof(std::uint32_t));
        MeshStream<T> staged(stream.begin(), stream.end(), MeshAllocator<T>(block_));
        stream = std::move(staged);
    };
    stage_stream(mesh.vertices);
    stage_stream(mesh.indices);
    remaining_ -= size;
}

} // namespace tajs::assets
