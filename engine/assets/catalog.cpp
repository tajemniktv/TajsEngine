#include "engine/assets/catalog.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/core/tasks.h"
#include "engine/platform/native_file_transaction.h"

#include <sqlite3.h>
#include <lz4.h>
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <mutex>
#include <stdexcept>
#include <unordered_set>

namespace tajs::project {
namespace fs = std::filesystem;
namespace {
using namespace native_files;
using Bytes = ObjectAccess::Bytes;
using View = std::span<std::uint8_t const>;
using assets::hash_asset_bytes;
constexpr std::size_t block_size = 65536;
constexpr std::size_t pack_size = 64U << 20;
constexpr std::size_t inline_limit = 1024;
constexpr int         version = 1;

View bytes(std::string_view text) { return {reinterpret_cast<std::uint8_t const*>(text.data()), text.size()}; }
bool pending_name(std::string_view name) {
    if (name.size() != 36)
        return false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (name[i] != '-')
                return false;
        } else if (std::string_view("0123456789abcdef").find(name[i]) == std::string_view::npos)
            return false;
    }
    return true;
}
bool digest(std::string_view name) { return name.size() == 64 && name.find_first_not_of("0123456789abcdef") == std::string_view::npos; }

struct Handle {
    HANDLE value;
    explicit Handle(HANDLE handle) : value(handle) {
        if (!value || value == INVALID_HANDLE_VALUE)
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Project storage file");
    }
    Handle(Handle const&) = delete;
    Handle& operator=(Handle const&) = delete;
    ~Handle() { CloseHandle(value); }
};

fs::path packs(fs::path const& path, bool create = true) {
    auto dir = path.parent_path() / pack_directory;
    if (create)
        fs::create_directories(dir);
    else if (!present(dir))
        return dir;
    if ((file_attributes(dir) & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        throw std::runtime_error("Packs cannot be a link.");
    return dir;
}

Handle lease(fs::path const& path, bool exclusive = false, bool create = false) {
    if (!create && !present(path))
        throw std::runtime_error("Cannot open catalog " + path_text(path));
    auto const file = path.parent_path() / L".tajs-readers";
    auto       handle = CreateFileW(file.c_str(), GENERIC_READ, exclusive ? 0 : FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        auto const error = GetLastError();
        if (error == ERROR_SHARING_VIOLATION)
            throw std::runtime_error("Cannot acquire project storage lease. Close all project readers before compaction.");
        throw std::system_error(static_cast<int>(error), std::system_category(), "Cannot open project storage lease " + path_text(file));
    }
    return Handle(handle);
}

struct Database {
    sqlite3* db = nullptr;
    explicit Database(fs::path const& path, bool create = false) {
        auto const rc = sqlite3_open_v2(path_text(path).c_str(), &db,
                                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX | (create ? SQLITE_OPEN_CREATE : 0), nullptr);
        try {
            if (rc != SQLITE_OK)
                throw std::runtime_error("Cannot open catalog " + path_text(path));
            sqlite3_busy_timeout(db, 10000);
            exec("PRAGMA foreign_keys=ON;PRAGMA synchronous=FULL;PRAGMA trusted_schema=OFF");
            if (!create && sqlite3_exec(db, "SELECT * FROM project LIMIT 0", nullptr, nullptr, nullptr) != SQLITE_OK)
                throw std::runtime_error("Invalid project catalog. Convert loose projects with tools/migrate_project.py: " +
                                         path_text(path));
        } catch (...) {
            close();
            throw;
        }
    }
    void close() {
        if (db) {
            sqlite3_close_v2(db);
            db = nullptr;
        }
    }
    ~Database() { close(); }
    Database(Database const&) = delete;
    Database& operator=(Database const&) = delete;
    void exec(char const* sql) {
        if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
            throw std::runtime_error(std::string("Project catalog: ") + sqlite3_errmsg(db));
    }
};

struct Query {
    sqlite3_stmt* sql = nullptr;
    explicit Query(Database const& database, char const* text) {
        if (sqlite3_prepare_v2(database.db, text, -1, &sql, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(database.db));
    }
    ~Query() { sqlite3_finalize(sql); }
    Query(Query const&) = delete;
    Query& operator=(Query const&) = delete;
    void check(int code) const {
        if (code != SQLITE_OK)
            throw std::runtime_error(std::string("Project catalog: ") + sqlite3_errmsg(sqlite3_db_handle(sql)));
    }
    void bind(int i, std::string const& value) {
        check(sqlite3_bind_text64(sql, i, value.data(), value.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    }
    void bind(int i, View value) { check(sqlite3_bind_blob64(sql, i, value.data(), value.size(), SQLITE_TRANSIENT)); }
    void bind(int i, std::uint64_t value) { check(sqlite3_bind_int64(sql, i, static_cast<sqlite3_int64>(value))); }
    bool next() {
        int const rc = sqlite3_step(sql);
        if (rc == SQLITE_ROW)
            return true;
        if (rc != SQLITE_DONE)
            check(rc);
        return false;
    }
    void run() {
        if (next())
            throw std::logic_error("Unexpected catalog row.");
        check(sqlite3_reset(sql));
    }
    std::uint64_t number(int i) const { return static_cast<std::uint64_t>(sqlite3_column_int64(sql, i)); }
    std::string text(int i) const {
        auto value = sqlite3_column_text(sql, i);
        return value ? std::string(reinterpret_cast<char const*>(value), static_cast<size_t>(sqlite3_column_bytes(sql, i))) : std::string{};
    }
    View blob(int i) const {
        return {static_cast<std::uint8_t const*>(sqlite3_column_blob(sql, i)), static_cast<size_t>(sqlite3_column_bytes(sql, i))};
    }
};

constexpr auto schema = R"sql(
PRAGMA page_size=4096;
CREATE TABLE project(singleton INTEGER PRIMARY KEY CHECK(singleton=1),version INTEGER NOT NULL,generation INTEGER NOT NULL,descriptor TEXT NOT NULL);
CREATE TABLE objects(hash TEXT PRIMARY KEY,bytes INTEGER NOT NULL CHECK(bytes>0),data BLOB) WITHOUT ROWID;
CREATE TABLE blocks(object TEXT REFERENCES objects ON DELETE CASCADE,ordinal INTEGER,pack TEXT NOT NULL,offset INTEGER NOT NULL,
 stored INTEGER NOT NULL,decoded INTEGER NOT NULL,checksum TEXT NOT NULL,PRIMARY KEY(object,ordinal)) WITHOUT ROWID;
CREATE TABLE folders(path TEXT COLLATE NOCASE PRIMARY KEY) WITHOUT ROWID;
CREATE TABLE assets(id TEXT PRIMARY KEY,path TEXT UNIQUE COLLATE NOCASE,summary TEXT NOT NULL,manifest TEXT REFERENCES objects,generation INTEGER NOT NULL,
 kind TEXT GENERATED ALWAYS AS (json_extract(summary,'$.kind')) VIRTUAL,
 revision TEXT GENERATED ALWAYS AS (summary -> '$.revision') VIRTUAL,
 package TEXT GENERATED ALWAYS AS (json_extract(summary,'$.source.group')) VIRTUAL,
 subasset TEXT GENERATED ALWAYS AS (json_extract(summary,'$.source.object')) VIRTUAL);
CREATE INDEX packages ON assets(package,subasset);
CREATE TABLE dependencies(owner TEXT REFERENCES assets ON DELETE CASCADE,target TEXT,PRIMARY KEY(owner,target)) WITHOUT ROWID;
CREATE INDEX incoming ON dependencies(target);
CREATE TABLE payloads(owner TEXT REFERENCES assets ON DELETE CASCADE,object TEXT REFERENCES objects,PRIMARY KEY(owner,object)) WITHOUT ROWID;
)sql";

std::uint64_t generation(Database const& db) {
    Query q(db, "SELECT version,generation FROM project WHERE singleton=1");
    if (!q.next() || q.number(0) != version)
        throw std::runtime_error("Unsupported project storage version.");
    return q.number(1);
}

struct Mapping {
    Handle file;
    Handle mapping;
    View   data;
    explicit Mapping(fs::path const& path)
        : file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)),
          mapping(CreateFileMappingW(file.value, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file.value, &size) || size.QuadPart <= 0 || size.QuadPart > static_cast<long long>(pack_size))
            throw std::runtime_error("Invalid bulk pack size.");
        auto address = MapViewOfFile(mapping.value, FILE_MAP_READ, 0, 0, 0);
        if (!address)
            throw std::runtime_error("Could not map bulk pack.");
        data = {static_cast<std::uint8_t const*>(address), static_cast<size_t>(size.QuadPart)};
    }
    ~Mapping() { UnmapViewOfFile(data.data()); }
};

struct PackCache {
    fs::path                                                  directory;
    std::mutex                                                mutex;
    std::unordered_map<std::string, std::shared_ptr<Mapping>> files;
    explicit PackCache(fs::path root) : directory(std::move(root)) {}
    std::shared_ptr<Mapping> get(std::string const& key) {
        if (!digest(key))
            throw std::runtime_error("Invalid bulk pack digest.");
        std::lock_guard lock(mutex);
        if (auto it = files.find(key); it != files.end())
            return it->second;
        if (files.size() >= 8)
            files.erase(files.begin());
        try {
            auto m = std::make_shared<Mapping>(directory / (key + ".pack"));
            files.emplace(key, m);
            return m;
        } catch (std::exception const& error) {
            throw std::runtime_error("Cannot read bulk pack " + key + ": " + error.what());
        }
    }
};

Bytes read_bytes(Database& db, PackCache& cache, std::string const& key, std::uint64_t offset, std::optional<std::uint64_t> count) {
    Query info(db, "SELECT bytes,data FROM objects WHERE hash=?");
    info.bind(1, key);
    if (!info.next())
        throw std::runtime_error("Missing native bulk object " + key);
    auto const total = info.number(0);
    auto const length = count.value_or(total);
    if (!total || total > UINT32_MAX || offset > total || length > total - offset)
        throw std::out_of_range("Invalid object range.");
    if (!length)
        return {};
    if (auto data = info.blob(1); !data.empty()) {
        if (data.size() != total || hash_asset_bytes(data) != key)
            throw std::runtime_error("Damaged inline object " + key);
        auto part = data.subspan(offset, length);
        return {part.begin(), part.end()};
    }
    Query q(db,
            "SELECT ordinal,pack,offset,stored,decoded,checksum FROM blocks WHERE object=? AND ordinal BETWEEN ? AND ? ORDER BY ordinal");
    q.bind(1, key);
    q.bind(2, offset / block_size);
    q.bind(3, (offset + length - 1) / block_size);
    Bytes output;
    output.reserve(length);
    Bytes scratch;
    while (q.next()) {
        auto const pos = offset + output.size();
        auto const file = cache.get(q.text(1));
        auto const start = q.number(2), stored = q.number(3), decoded = q.number(4);
        if (q.number(0) != pos / block_size || start > file->data.size() || stored > file->data.size() - start || !stored ||
            stored > decoded || decoded != std::min<std::uint64_t>(block_size, total - pos / block_size * block_size))
            throw std::runtime_error("Invalid native bulk index " + key);
        auto data = file->data.subspan(start, stored);
        if (stored != decoded) {
            scratch.resize(decoded);
            if (LZ4_decompress_safe(reinterpret_cast<char const*>(data.data()), reinterpret_cast<char*>(scratch.data()),
                                    static_cast<int>(stored), static_cast<int>(decoded)) != static_cast<int>(decoded))
                throw std::runtime_error("Invalid compressed bulk object " + key);
            data = scratch;
        }
        if (hash_asset_bytes(data) != q.text(5))
            throw std::runtime_error("Damaged native bulk block " + key);
        auto part = data.subspan(pos % block_size, std::min<std::uint64_t>(length - output.size(), decoded - pos % block_size));
        output.insert(output.end(), part.begin(), part.end());
    }
    if (output.size() != length || (length == total && hash_asset_bytes(output) != key))
        throw std::runtime_error("Missing or damaged native bulk " + key);
    return output;
}

struct PackBuilder {
    struct Block {
        std::string   object;
        std::uint64_t ordinal, offset, stored, decoded;
        std::string   checksum;
    };
    fs::path           directory;
    Database&          db;
    Bytes              buffer;
    std::vector<Block> blocks;
    Bytes              scratch = Bytes(LZ4_compressBound(block_size));
    PackBuilder(fs::path const& path, Database& database) : directory(packs(path)), db(database) {}
    void flush() {
        if (buffer.empty())
            return;
        auto const hash = hash_asset_bytes(buffer);
        auto const path = directory / (hash + ".pack");
        if (!present(path)) {
            auto const tmp = directory / (assets::asset_id_string(assets::new_asset_id()) + ".pending");
            {
                Handle file(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
                DWORD  written = 0;
                if (!WriteFile(file.value, buffer.data(), static_cast<DWORD>(buffer.size()), &written, nullptr) ||
                    written != buffer.size() || !FlushFileBuffers(file.value))
                    throw std::runtime_error("Could not flush " + path_text(tmp));
            }
            move_file(tmp, path);
        } else if (hash_asset_bytes(Mapping(path).data) != hash) {
            throw std::runtime_error("Existing pack is corrupt: " + hash);
        }
        Query insert(db, "INSERT INTO blocks VALUES(?,?,?,?,?,?,?)");
        for (auto const& b : blocks) {
            insert.bind(1, b.object);
            insert.bind(2, b.ordinal);
            insert.bind(3, hash);
            insert.bind(4, b.offset);
            insert.bind(5, b.stored);
            insert.bind(6, b.decoded);
            insert.bind(7, b.checksum);
            insert.run();
        }
        buffer.clear();
        blocks.clear();
    }
    void add(std::string const& object, View data) {
        std::uint64_t ordinal = 0;
        while (!data.empty()) {
            auto const part = data.first(std::min(block_size, data.size()));
            auto const size = LZ4_compress_default(reinterpret_cast<char const*>(part.data()), reinterpret_cast<char*>(scratch.data()),
                                                   static_cast<int>(part.size()), static_cast<int>(part.size() - 1));
            auto const stored = size > 0 ? View(scratch).first(size) : part;
            if (buffer.size() + stored.size() > pack_size || blocks.size() >= 65536)
                flush();
            auto const checksum = ordinal == 0 && part.size() == data.size() ? object : hash_asset_bytes(part);
            blocks.push_back({object, ordinal++, buffer.size(), stored.size(), part.size(), checksum});
            buffer.insert(buffer.end(), stored.begin(), stored.end());
            data = data.subspan(part.size());
        }
    }
};
}

struct ObjectReader::State {
    fs::path  path;
    Handle    pin;
    Database  db;
    PackCache cache;
    explicit State(fs::path const& file) : path(file), pin(lease(file)), db(file), cache(packs(file, false)) { generation(db); }
};
ObjectReader::ObjectReader(fs::path const& database) : state_(std::make_shared<State>(database)) {}
CatalogSnapshot ObjectReader::snapshot(bool metadata_only) const {
    // One short read transaction for both descriptor and index. Other workers
    // can continue fetching immutable objects on the retained connection.
    Database db(state_->path);
    db.exec("BEGIN");
    CatalogSnapshot result;
    result.generation = generation(db);
    Query header(db, "SELECT descriptor FROM project");
    if (!header.next())
        throw std::runtime_error("Missing project descriptor.");
    result.descriptor = header.text(0);
    if (!metadata_only) {
        Query folders(db, "SELECT path FROM folders ORDER BY path");
        while (folders.next())
            result.folders.push_back(project_path(state_->path.parent_path(), utf8_path(folders.text(0))));
        Query rows(db, "SELECT path,summary,manifest,generation FROM assets ORDER BY path COLLATE NOCASE");
        while (rows.next()) {
            auto path = utf8_path(rows.text(0)).make_preferred();
            if (path.has_root_path() || path.empty() || path.lexically_normal() != path || *path.begin() == L"..")
                throw std::runtime_error("Invalid virtual content path.");
            result.rows.push_back({std::move(path), rows.text(1), rows.text(2), rows.number(3)});
        }
    }
    return result;
}
ObjectReader::Bytes ObjectReader::read(std::string const& key) const { return read_bytes(state_->db, state_->cache, key, 0, {}); }
ObjectReader::Bytes ObjectReader::range(std::string const& key, std::uint64_t offset, std::uint64_t size) const {
    return read_bytes(state_->db, state_->cache, key, offset, size);
}
std::future<ObjectReader::Bytes> ObjectReader::range_async(std::string key, std::uint64_t offset, std::uint64_t size) const {
    return core::async(core::Priority::Background,
                       [reader = *this, key = std::move(key), offset, size] { return reader.range(key, offset, size); });
}
std::string ObjectReader::text(std::string const& key) const {
    auto const data = read(key);
    return {reinterpret_cast<char const*>(data.data()), data.size()};
}
namespace {
// Sequential consumers get one block of read-ahead. Never wait for another
// background task from a pool worker, including when all lanes decode meshes.
class ObjectStream final : private std::streambuf, public std::istream {
    ObjectReader       reader_;
    std::string        key_;
    std::uint64_t      total_, offset_{};
    Bytes              block_;
    std::future<Bytes> pending_;
    BCRYPT_HASH_HANDLE hash_{};
    std::streambuf::int_type underflow() override {
        if (offset_ == total_)
            return std::streambuf::traits_type::eof();
        auto const count = std::min<std::uint64_t>(block_size - offset_ % block_size, total_ - offset_);
        block_ = pending_.valid() ? pending_.get() : reader_.range(key_, offset_, count);
        offset_ += count;
        if (hash_) {
            if (BCryptHashData(hash_, block_.data(), static_cast<ULONG>(count), 0) < 0)
                throw std::runtime_error("Cannot hash object stream.");
            if (offset_ == total_) {
                std::array<unsigned char, 32> bytes{};
                if (BCryptFinishHash(hash_, bytes.data(), 32, 0) < 0)
                    throw std::runtime_error("Cannot finish object digest.");
                constexpr auto digits = "0123456789abcdef";
                for (size_t i = 0; i < bytes.size(); ++i)
                    if (key_[2 * i] != digits[bytes[i] >> 4] || key_[2 * i + 1] != digits[bytes[i] & 15])
                        throw std::runtime_error("Object digest mismatch.");
            }
        }
        if (offset_ < total_ && !core::on_task_worker()) {
            try {
                pending_ = reader_.range_async(key_, offset_, std::min<std::uint64_t>(block_size, total_ - offset_));
            } catch (std::runtime_error const&) { /* Queue pressure falls back to demand reads. */
            }
        }
        auto first = reinterpret_cast<char*>(block_.data());
        setg(first, first, first + block_.size());
        return std::streambuf::traits_type::to_int_type(*first);
    }

public:
    ObjectStream(ObjectReader reader, std::string key, std::uint64_t total, std::uint64_t start = 0, bool partial = false)
        : std::istream(static_cast<std::streambuf*>(this)), reader_(std::move(reader)), key_(std::move(key)), total_(total),
          offset_(start) {
        exceptions(std::ios::badbit);
        if (!partial && total_ > block_size && BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash_, nullptr, 0, nullptr, 0, 0) < 0)
            throw std::runtime_error("Cannot start object digest.");
    }
    ~ObjectStream() override {
        if (hash_)
            BCryptDestroyHash(hash_);
    }
};
}
std::unique_ptr<std::istream> open_object_range(ObjectReader const& reader, std::string const& key, std::uint64_t offset,
                                                std::uint64_t size) {
    if (offset > UINT32_MAX || size > UINT32_MAX - offset)
        throw std::out_of_range("Invalid object extent.");
    return std::make_unique<ObjectStream>(reader, key, offset + size, offset, true);
}
StorageStats ObjectReader::statistics() const {
    Database db(state_->path);
    db.exec("BEGIN");
    Query counts(db, R"sql(
        WITH live(hash) AS (SELECT manifest FROM assets UNION SELECT object FROM payloads)
        SELECT (SELECT count(*) FROM assets),count(*),sum(live.hash IS NULL),sum(bytes),
               sum(CASE WHEN live.hash IS NULL THEN bytes ELSE 0 END)
        FROM objects LEFT JOIN live USING(hash)
    )sql");
    if (!counts.next())
        throw std::runtime_error("Cannot count project objects.");
    StorageStats result{.assets = counts.number(0),
                        .objects = counts.number(1),
                        .retained = counts.number(2),
                        .logical_bytes = counts.number(3),
                        .retained_bytes = counts.number(4)};
    Query        size(db, "SELECT page_count*page_size FROM pragma_page_count,pragma_page_size");
    if (size.next())
        result.catalog_bytes = size.number(0);
    for (auto const& entry : fs::directory_iterator(packs(state_->path, false))) {
        if (entry.path().extension() == L".pack" && digest(entry.path().stem().string())) {
            ++result.packs;
            result.packed_bytes += entry.file_size();
        }
    }
    return result;
}
ObjectAccess ObjectReader::access() const {
    ObjectAccess result(state_->path.parent_path());
    result.stream = [reader = *this](std::string const& key, std::uint64_t size) {
        Query info(reader.state_->db, "SELECT bytes FROM objects WHERE hash=?");
        info.bind(1, key);
        if (!digest(key) || !size || !info.next() || info.number(0) != size)
            throw std::runtime_error("Invalid object size: " + key);
        return std::make_unique<ObjectStream>(reader, key, size);
    };
    result.read = [reader = *this](std::string const& hash, std::uint64_t size) {
        auto data = reader.read(hash);
        if (data.size() != size)
            throw std::runtime_error("Native bulk size mismatch: " + hash);
        return data;
    };
    return result;
}
void ObjectReader::verify() const {
    Query check(state_->db, "PRAGMA integrity_check");
    Query foreign(state_->db, "PRAGMA foreign_key_check");
    if (!check.next() || check.text(0) != "ok" || foreign.next())
        throw std::runtime_error("Invalid catalog.");
    Query packs_used(state_->db, "SELECT DISTINCT pack FROM blocks");
    while (packs_used.next()) {
        auto const key = packs_used.text(0);
        if (hash_asset_bytes(state_->cache.get(key)->data) != key)
            throw std::runtime_error("Damaged pack " + key);
    }
    Query      objects(state_->db, "SELECT hash,bytes FROM objects");
    auto const input = access();
    while (objects.next()) {
        auto const size = objects.number(1);
        if (size <= block_size)
            read(objects.text(0));
        else {
            auto stream = input.stream(objects.text(0), size);
            stream->ignore(static_cast<std::streamsize>(size));
            if (static_cast<std::uint64_t>(stream->gcount()) != size)
                throw std::runtime_error("Truncated object.");
        }
    }
    Query rows(state_->db, "SELECT manifest,summary,id FROM assets");
    while (rows.next()) {
        std::string summary;
        auto const  document = text(rows.text(0));
        auto        metadata = assets::inspect_native_asset(document, &summary);
        auto const  id = rows.text(2);
        if (summary != rows.text(1) || assets::asset_id_string(metadata.id) != id)
            throw std::runtime_error("Asset index mismatch.");
        Query dependencies(state_->db, "SELECT target FROM dependencies WHERE owner=?");
        dependencies.bind(1, id);
        std::unordered_set<std::string> indexed;
        while (dependencies.next())
            indexed.insert(dependencies.text(0));
        for (auto dep : metadata.dependencies)
            if (!indexed.erase(assets::asset_id_string(dep)))
                throw std::runtime_error("Dependency index mismatch.");
        if (!indexed.empty())
            throw std::runtime_error("Unexpected asset dependency.");
        Query links(state_->db, "SELECT object FROM payloads WHERE owner=?");
        links.bind(1, id);
        while (links.next())
            indexed.insert(links.text(0));
        auto                            io = access();
        auto                            read = io.read;
        std::unordered_set<std::string> referenced;
        auto                            stream = io.stream;
        io.stream = [&](auto const& key, auto size) {
            referenced.insert(key);
            return stream(key, size);
        };
        io.read = [&](auto const& key, auto size) {
            referenced.insert(key);
            return read(key, size);
        };
        auto const record = assets::decode_native_asset(document, io);
        // Object bytes and pack hashes were checked above. Account for lazy
        // source references without decoding their interchange format.
        if (record.import_provenance) {
            for (auto const& file : record.import_provenance->snapshot.files) {
                if (file.size != 0)
                    static_cast<void>(io.stream(file.fingerprint, file.size));
            }
        }
        if (referenced != indexed || record.dependencies() != metadata.dependencies)
            throw std::runtime_error("Payload index mismatch: " + id);
    }
}

struct CatalogWrite::State {
    fs::path      path, working;
    Handle        pin;
    Database      db;
    PackBuilder   builder;
    std::mutex    mutex;
    std::uint64_t next;
    State(fs::path const& target, bool create, std::uint64_t expected)
        : path(target), working(create ? path.parent_path() / (assets::asset_id_string(assets::new_asset_id()) + ".creating") : path),
          pin(lease(path, false, create)), db(working, create), builder(path, db), next(expected + 1) {
        if (create) {
            db.exec(schema);
        } else {
            db.exec("PRAGMA journal_mode=WAL");
        }
        db.exec("BEGIN IMMEDIATE");
        if (!create && generation(db) != expected)
            throw std::runtime_error("Project revision changed. Refresh and retry.");
    }
};

CatalogWrite::CatalogWrite(fs::path const& path, bool create, std::uint64_t expected)
    : state_(std::make_unique<State>(path, create, expected)) {}
CatalogWrite::~CatalogWrite() {
    if (state_ && state_->working != state_->path) {
        state_->db.close();
        std::error_code ignored;
        fs::remove(state_->working, ignored);
    }
}
void CatalogWrite::folders(std::span<fs::path const> paths) {
    state_->db.exec("DELETE FROM folders");
    Query insert(state_->db, "INSERT INTO folders VALUES(?)");
    for (auto const& path : paths) {
        insert.bind(1, path_text(path.lexically_relative(state_->path.parent_path())));
        insert.run();
    }
}
void CatalogWrite::descriptor(std::string const& contents) {
    Query q(state_->db, "INSERT INTO project VALUES(1,?,?,?) ON CONFLICT(singleton) DO UPDATE SET descriptor=excluded.descriptor");
    q.bind(1, version);
    q.bind(2, state_->next);
    q.bind(3, contents);
    q.run();
}
void CatalogWrite::erase(std::string const& id) {
    Query q(state_->db, "DELETE FROM assets WHERE id=?");
    q.bind(1, id);
    q.run();
    if (sqlite3_changes(state_->db.db) != 1)
        throw std::runtime_error("Missing asset " + id);
}
// Only source metadata changed. Keep dependencies and payload references intact.
std::string CatalogWrite::update_source(std::string const& id, std::string const& manifest, std::string const& summary) {
    auto hash = hash_asset_bytes(bytes(manifest));
    put(hash, bytes(manifest));
    Query q(state_->db, "UPDATE assets SET manifest=?,summary=?,generation=? WHERE id=?");
    q.bind(1, hash);
    q.bind(2, summary);
    q.bind(3, state_->next);
    q.bind(4, id);
    q.run();
    if (sqlite3_changes(state_->db.db) != 1)
        throw std::runtime_error("Missing asset " + id);
    return hash;
}
void CatalogWrite::move(std::string const& id, fs::path const& path) {
    Query q(state_->db, "UPDATE assets SET path=?,generation=? WHERE id=?");
    q.bind(1, path_text(path));
    q.bind(2, state_->next);
    q.bind(3, id);
    q.run();
    if (sqlite3_changes(state_->db.db) != 1)
        throw std::runtime_error("Missing asset " + id);
}
bool CatalogWrite::contains(std::string const& hash, std::uint64_t size) const {
    std::lock_guard lock(state_->mutex);
    Query           lookup(state_->db, "SELECT bytes FROM objects WHERE hash=?");
    lookup.bind(1, hash);
    return lookup.next() && lookup.number(0) == size;
}

void CatalogWrite::put(std::string const& hash, View data) {
    if (data.empty() || data.size() > UINT32_MAX || !digest(hash) || hash_asset_bytes(data) != hash)
        throw std::runtime_error("Invalid object.");
    std::lock_guard lock(state_->mutex);
    Query           insert(state_->db, "INSERT INTO objects VALUES(?,?,?) ON CONFLICT(hash) DO NOTHING");
    insert.bind(1, hash);
    insert.bind(2, data.size());
    if (data.size() <= inline_limit)
        insert.bind(3, data);
    insert.run();
    if (sqlite3_changes(state_->db.db) != 0 && data.size() > inline_limit)
        state_->builder.add(hash, data);
}
std::string CatalogWrite::asset(fs::path const& path, std::string const& manifest, std::string const& summary,
                                std::span<std::string const> objects) {
    auto const hash = hash_asset_bytes(bytes(manifest));
    put(hash, bytes(manifest));
    auto const metadata = assets::read_asset_summary(summary);
    auto const id = assets::asset_id_string(metadata.id);
    Query      insert(state_->db, "INSERT INTO assets(id,path,summary,manifest,generation) VALUES(?,?,?,?,?)");
    insert.bind(1, id);
    insert.bind(2, path_text(path));
    insert.bind(3, summary);
    insert.bind(4, hash);
    insert.bind(5, state_->next);
    insert.run();
    Query deps(state_->db, "INSERT OR IGNORE INTO dependencies VALUES(?,?)");
    for (auto dep : metadata.dependencies) {
        deps.bind(1, id);
        deps.bind(2, assets::asset_id_string(dep));
        deps.run();
    }
    Query payloads(state_->db, "INSERT OR IGNORE INTO payloads VALUES(?,?)");
    for (auto const& object : objects) {
        payloads.bind(1, id);
        payloads.bind(2, object);
        payloads.run();
    }
    return hash;
}
void CatalogWrite::commit() {
    state_->builder.flush();
    {
        Query update(state_->db, "UPDATE project SET generation=?");
        update.bind(1, state_->next);
        update.run();
        if (sqlite3_changes(state_->db.db) != 1)
            throw std::runtime_error("Missing project descriptor.");
    }
    state_->db.exec("COMMIT");
    if (state_->working != state_->path) {
        state_->db.close();
        move_file(state_->working, state_->path);
    }
    state_.reset();
}

void compact_catalog(fs::path const& database) {
    for (auto const& item : fs::directory_iterator(database.parent_path())) {
        if (same_path(item.path().extension(), L".tproject") && !same_path(item.path(), database))
            throw std::runtime_error("Compaction requires a single project per directory.");
    }
    auto     pin = lease(database, true);
    Database db(database);
    generation(db);
    db.exec("BEGIN IMMEDIATE");
    // All historical snapshots have drained. Repack one live object at a time
    // against the old index, leaving every old pack intact until commit.
    db.exec("DELETE FROM objects WHERE hash NOT IN (SELECT manifest FROM assets UNION SELECT object FROM payloads);"
            "CREATE TEMP TABLE live AS SELECT hash FROM objects WHERE data IS NULL");
    {
        PackCache   cache(packs(database));
        PackBuilder builder(database, db);
        Query       keys(db, "SELECT hash FROM live ORDER BY hash");
        Query       remove(db, "DELETE FROM blocks WHERE object=?");
        while (keys.next()) {
            auto const key = keys.text(0);
            auto const data = read_bytes(db, cache, key, 0, {});
            remove.bind(1, key);
            remove.run();
            builder.add(key, data);
        }
        builder.flush();
    }
    db.exec("COMMIT");
    std::unordered_set<std::string> keep;
    Query                           live(db, "SELECT DISTINCT pack FROM blocks");
    while (live.next())
        keep.insert(live.text(0));
    for (auto const& entry : fs::directory_iterator(packs(database))) {
        auto const& path = entry.path();
        auto const  name = path.stem().string();
        if (entry.is_regular_file() && ((path.extension() == L".pack" && digest(name) && !keep.contains(name)) ||
                                        (path.extension() == L".pending" && pending_name(name))))
            fs::remove(path);
    }
    db.exec("VACUUM");
}
}
