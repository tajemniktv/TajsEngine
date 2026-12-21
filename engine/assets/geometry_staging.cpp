#include "engine/assets/mesh_asset.h"
#include "engine/platform/import_scratch.h"
#include <mutex>
#include <stdexcept>
#include <unordered_set>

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
    std::size_t capacity() const noexcept { return capacity_; }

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
    auto       block = block_.lock();
    if (!block && size <= inline_remaining_) {
        inline_remaining_ -= size;
        return;
    }
    auto available = remaining_;
    if (!block || size > available) {
        available = std::max<std::size_t>(size, 8U << 20);
        block = std::make_shared<GeometryBlock>(available);
    }
    auto const stage_stream = [&]<class T>(MeshStream<T> const& stream) {
        static_assert(alignof(T) <= alignof(std::uint32_t));
        return MeshStream<T>(stream.begin(), stream.end(), MeshAllocator<T>(block));
    };
    auto vertices = stage_stream(mesh.vertices);
    auto indices = stage_stream(mesh.indices);
    mesh.vertices = std::move(vertices);
    mesh.indices = std::move(indices);
    block_ = block;
    remaining_ = available - size;
}

std::size_t staged_geometry_backing_bytes(std::span<std::shared_ptr<MeshAsset const> const> meshes) {
    std::unordered_set<GeometryBlock const*> blocks;
    std::size_t                              bytes = 0;
    auto const                               count = [&](std::pmr::memory_resource const* storage) {
        if (auto const* block = dynamic_cast<GeometryBlock const*>(storage); block && blocks.insert(block).second) {
            bytes += block->capacity();
        }
    };
    for (auto const& mesh : meshes) {
        if (mesh) {
            count(mesh->vertices.get_allocator().storage.get());
            count(mesh->indices.get_allocator().storage.get());
        }
    }
    return bytes;
}

} // namespace tajs::assets
