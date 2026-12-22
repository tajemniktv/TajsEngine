#pragma once
#include "engine/core/object_access.h"
#include <future>
#include <memory>
#include <string_view>

namespace tajs::project {
struct StorageStats {
    std::uint64_t assets{}, objects{}, retained{}, logical_bytes{}, packed_bytes{}, retained_bytes{}, packs{}, catalog_bytes{};
};
struct CatalogRow {
    std::filesystem::path path;
    std::string           summary;
    std::string           manifest;
    std::uint64_t         generation;
};
struct CatalogSnapshot {
    std::string                        descriptor;
    std::uint64_t                      generation{};
    std::vector<CatalogRow>            rows;
    std::vector<std::filesystem::path> folders;
};

// Every deferred record retains a lease. Its digest continues to resolve after
// deletion, without pinning a SQLite read transaction or blocking checkpoints.
class ObjectReader {
public:
    using Bytes = ObjectAccess::Bytes;
    explicit ObjectReader(std::filesystem::path const& database);
    CatalogSnapshot snapshot(bool metadata_only = false) const;
    Bytes read(std::string const& digest) const;
    Bytes range(std::string const& digest, std::uint64_t offset, std::uint64_t size) const;
    std::future<Bytes> range_async(std::string digest, std::uint64_t offset, std::uint64_t size) const;
    std::string text(std::string const& digest) const;
    ObjectAccess access() const;
    StorageStats statistics() const;
    void verify() const;

private:
    struct State;
    std::shared_ptr<State> state_;
};

class CatalogWrite {
public:
    // A new catalog is built privately, then installed without replacement.
    CatalogWrite(std::filesystem::path const& database, bool create, std::uint64_t expected_generation);
    ~CatalogWrite();
    CatalogWrite(CatalogWrite const&) = delete;
    CatalogWrite& operator=(CatalogWrite const&) = delete;
    void folders(std::span<std::filesystem::path const> paths);
    void descriptor(std::string const& contents);
    void erase(std::string const& id);
    std::string update_source(std::string const& id, std::string const& manifest, std::string const& summary);
    void move(std::string const& id, std::filesystem::path const& path);
    bool contains(std::string const& hash, std::uint64_t size) const;
    void put(std::string const& hash, std::span<std::uint8_t const> bytes);
    std::string asset(std::filesystem::path const& path, std::string const& manifest, std::string const& summary,
                      std::span<std::string const> objects);
    void commit();

private:
    struct State;
    std::unique_ptr<State> state_;
};

void compact_catalog(std::filesystem::path const& database);
}
