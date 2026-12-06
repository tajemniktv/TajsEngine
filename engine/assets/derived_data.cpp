#include "engine/assets/derived_data.h"

#include "engine/platform/atomic_file.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <type_traits>

namespace tajs::assets
    {
    namespace
        {
        using Bytes  = std::span <const std::uint8_t>;
        using Digest = std::array <std::uint8_t, 32U>;

        constexpr std::array <char, 8U> magic{'T', 'A', 'J', 'S', 'D', 'D', 'C', '2'};
        constexpr std::uint64_t        header_size      = magic . size() + Digest{} . size();
        constexpr auto                 stream_limit     = static_cast <std::uint64_t>((std::numeric_limits <std::streamsize>::max)());
        constexpr std::uint64_t        per_image_budget = 64ull * 1024U * 1024U;
        constexpr auto                 touch_interval   = std::chrono::minutes(10);
        constexpr std::wstring_view    prefix           = L"tajs-ddc-v2-";
        constexpr std::wstring_view    suffix           = L".product";
        constexpr std::wstring_view    hex              = L"0123456789abcdef";
        constexpr std::wstring_view    digits           = L"0123456789";

        struct OptionState
            {
            std::mutex         mutex;
            DerivedDataOptions options;
            };

        OptionState & option_state()
            {
            static OptionState state;
            return state;
            }

        template <class UInt> std::array <std::uint8_t, sizeof(UInt)> little_endian(UInt value)
            {
            std::array <std::uint8_t, sizeof(UInt)> bytes{};
            for (std::size_t i = 0U; i < bytes . size(); ++i)
                bytes[i] = static_cast <std::uint8_t>(value >> (i * 8U));
            return bytes;
            }

        std::uint32_t read_uint32(std::span <const std::uint8_t, 4U> bytes)
            {
            std::uint32_t result = 0U;
            for (std::size_t i = 0U; i < bytes . size(); ++i)
                result |= std::uint32_t(bytes[i]) << (i * 8U);
            return result;
            }

        Bytes as_bytes(std::string_view value)
            {
            return {reinterpret_cast <const std::uint8_t *>(value . data()), value . size()};
            }

        class Sha256
            {
            public:
                Sha256()
                    {
                    struct Algorithm
                        {
                        BCRYPT_ALG_HANDLE handle{};
                        Algorithm()
                            {
                            if (BCryptOpenAlgorithmProvider(&handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0U) < 0)
                                handle = nullptr;
                            }

                        ~Algorithm()
                            {
                            if (handle)
                                static_cast <void>(BCryptCloseAlgorithmProvider(handle, 0U));
                            }
                        };
                    static const Algorithm algorithm;
                    valid_ = algorithm . handle && BCryptCreateHash(algorithm . handle, &handle_, nullptr, 0U, nullptr, 0U, 0U) >= 0;
                    if (!valid_)
                        handle_ = nullptr;
                    }

                ~Sha256()
                    {
                    if (handle_)
                        static_cast <void>(BCryptDestroyHash(handle_));
                    }

                Sha256(const Sha256 &)             = delete;
                Sha256 & operator=(const Sha256 &) = delete;

                void update(Bytes bytes)
                    {
                    while (valid_ && !bytes . empty())
                        {
                        const auto count = static_cast <ULONG>((std::min)(
                                                                          bytes . size(),
                                                                          std::size_t((std::numeric_limits <ULONG>::max)())
                                                                         ));
                        valid_ = BCryptHashData(handle_, const_cast <PUCHAR>(bytes . data()), count, 0U) >= 0;
                        bytes  = bytes . subspan(count);
                        }
                    }

                void field(Bytes bytes)
                    {
                    update(little_endian(static_cast <std::uint64_t>(bytes . size())));
                    update(bytes);
                    }

                std::optional <Digest> finish() const
                    {
                    Digest result{};
                    if (!valid_ || BCryptFinishHash(handle_, result . data(), static_cast <ULONG>(result . size()), 0U) < 0)
                        return std::nullopt;
                    return result;
                    }

            private:
                BCRYPT_HASH_HANDLE handle_{};
                bool               valid_ = false;
            };

        std::optional <Digest> hash_key(const DerivedDataKey & key)
            {
            Sha256 hash;
            hash . update(as_bytes("TajsEngine derived product v2"));
            hash . field(as_bytes(key . product));
            hash . update(little_endian(key . product_version));
            hash . update(little_endian(key . builder_version));
            hash . field(key . input);
            hash . field(key . settings);
            hash . update(little_endian(static_cast <std::uint64_t>(key . dependency_versions . size())));
            for (const auto dependency : key . dependency_versions)
                hash . field(as_bytes(dependency));
            return hash . finish();
            }

        std::optional <Digest> hash_product(const Digest & key, Bytes product_header, Bytes data)
            {
            Sha256 hash;
            hash . update(key);
            hash . update(product_header);
            hash . update(data);
            return hash . finish();
            }

        std::wstring product_name(const Digest & digest)
            {
            std::wstring result(prefix);
            for (const unsigned byte : digest)
                {
                result . push_back(hex[byte >> 4U]);
                result . push_back(hex[byte & 15U]);
                }
            return result . append(suffix);
            }

        bool managed_product(std::wstring_view name)
            {
            if (name . starts_with(prefix))
                {
                name . remove_prefix(prefix . size());
                constexpr auto hash_length = Digest{} . size() * 2U;
                if (name . size() < hash_length || name . substr(0U, hash_length) . find_first_not_of(hex) != name . npos)
                    return false;
                name . remove_prefix(hash_length);
                if (name == suffix)
                    return true;
                // An interrupted atomic write can leave a file with a process ID and sequence suffix.
                if (!name . starts_with(L".product.") || !name . ends_with(L".tmp"))
                    return false;
                name . remove_prefix(suffix . size() + 1U);
                name . remove_suffix(4U);
                const auto dot = name . find(L'.');
                return dot != name . npos && dot > 0U && dot + 1U < name . size() &&
                       name . substr(0U, dot) . find_first_not_of(digits) == name . npos &&
                       name . substr(dot + 1U) . find_first_not_of(digits) == name . npos;
                }
            constexpr std::wstring_view legacy_prefix = L"rgba8-v1-";
            constexpr std::wstring_view legacy_suffix = L".rgba8";
            if (!name . starts_with(legacy_prefix) || !name . ends_with(legacy_suffix))
                return false;
            name . remove_prefix(legacy_prefix . size());
            name . remove_suffix(legacy_suffix . size());
            return name . size() > 65U && name[64U] == L'-' &&
                   name . substr(0U, 64U) . find_first_not_of(hex) == name . npos && name . substr(65U) . find_first_not_of(digits) == name .
                   npos;
            }

        bool contains_bulk_directory(const std::filesystem::path & path)
            {
            return std::ranges::any_of(
                                       path,
                                       [](const std::filesystem::path & component)
                                           {
                                           std::wstring_view name = component . native();
                                           while (name . ends_with(L'.') || name . ends_with(L' '))
                                               name . remove_suffix(1U);
                                           const auto same = [&](std::wstring_view reserved)
                                               {
                                               return name . size() == reserved . size() && _wcsnicmp(
                                                           name . data(),
                                                           reserved . data(),
                                                           name . size()
                                                          ) == 0;
                                               };
                                           return same(L"Bulk") || same(L".tajs-bulk");
                                           }
                                      );
            }

        std::filesystem::path safe_directory(const std::filesystem::path & requested)
            {
            if (requested . empty())
                return {};
            std::error_code error;
            auto            directory = std::filesystem::absolute(requested, error) . lexically_normal();
            if (error || contains_bulk_directory(directory))
                return {};
            std::filesystem::path first_existing;
            for (auto ancestor = directory; !ancestor . empty(); ancestor = ancestor . parent_path())
                {
                const auto flags = GetFileAttributesW(ancestor . c_str());
                if (flags == INVALID_FILE_ATTRIBUTES)
                    {
                    const auto reason = GetLastError();
                    if (reason != ERROR_FILE_NOT_FOUND && reason != ERROR_PATH_NOT_FOUND)
                        return {};
                    }
                else if ((flags & FILE_ATTRIBUTE_REPARSE_POINT) != 0U || (flags & FILE_ATTRIBUTE_DIRECTORY) == 0U)
                    {
                    return {};
                    }
                else if (first_existing . empty())
                    {
                    first_existing = ancestor;
                    }
                if (ancestor == ancestor . root_path())
                    break;
                }
            // Windows short names can omit the reserved directory spelling.
            if (first_existing . native() . contains(L'~'))
                {
                const auto length = GetLongPathNameW(first_existing . c_str(), nullptr, 0U);
                if (length == 0U)
                    return {};
                std::wstring long_path(length, L'\0');
                const auto   written = GetLongPathNameW(first_existing . c_str(), long_path . data(), length);
                if (written == 0U || written >= length || contains_bulk_directory(long_path . substr(0U, written)))
                    return {};
                }
            return directory;
            }

        bool regular_cache_file(const std::filesystem::path & path)
            {
            const auto flags = GetFileAttributesW(path . c_str());
            return flags != INVALID_FILE_ATTRIBUTES && (flags & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) == 0U;
            }

        class DirectoryLock
            {
            public:
                explicit DirectoryLock(const std::filesystem::path & directory)
                    {
                    const auto path = directory / L"tajs-ddc.lock";
                    handle_         = CreateFileW(
                                                  path . c_str(),
                                                  GENERIC_READ | GENERIC_WRITE,
                                                  0U,
                                                  nullptr,
                                                  OPEN_ALWAYS,
                                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                                                  nullptr
                                                 );
                    if (handle_ == INVALID_HANDLE_VALUE)
                        return;
                    BY_HANDLE_FILE_INFORMATION info{};
                    if (GetFileInformationByHandle(handle_, &info) == FALSE || (info . dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U)
                        {
                        CloseHandle(handle_);
                        handle_ = INVALID_HANDLE_VALUE;
                        }
                    }

                ~DirectoryLock()
                    {
                    if (*this)
                        CloseHandle(handle_);
                    }

                DirectoryLock(const DirectoryLock &)             = delete;
                DirectoryLock & operator=(const DirectoryLock &) = delete;
                explicit        operator bool() const { return handle_ != INVALID_HANDLE_VALUE; }

            private:
                HANDLE handle_ = INVALID_HANDLE_VALUE;
            };

        struct CacheEntry
            {
            std::filesystem::path           path;
            std::filesystem::file_time_type access;
            std::uint64_t                   bytes;
            };

        std::optional <std::vector <CacheEntry>> cache_entries(const std::filesystem::path & directory)
            {
            if (directory . empty())
                return std::nullopt;
            std::error_code          error;
            std::vector <CacheEntry> entries;
            for (auto item = std::filesystem::directory_iterator(directory, error);
                 !error && item != std::filesystem::directory_iterator{}; item . increment(error))
                {
                const auto & path = item -> path();
                if (!managed_product(path . filename() . native()) || !regular_cache_file(path))
                    continue;
                std::error_code file_error;
                const auto      size = item -> file_size(file_error);
                if (file_error == std::errc::no_such_file_or_directory)
                    continue;
                if (file_error)
                    return std::nullopt;
                const auto access = item -> last_write_time(file_error);
                entries . push_back({path, file_error ? std::filesystem::file_time_type::min() : access, size});
                }
            if (error && error != std::errc::no_such_file_or_directory)
                return std::nullopt;
            return entries;
            }

        bool remove_product(const std::filesystem::path & path)
            {
            std::error_code error;
            return regular_cache_file(path) && std::filesystem::remove(path, error);
            }

        bool make_space(const std::filesystem::path & directory, const std::filesystem::path & replacement, std::uint64_t available)
            {
            auto entries = cache_entries(directory);
            if (!entries)
                return false;
            std::erase_if(*entries, [&](const auto & entry) { return entry . path == replacement; });
            std::uint64_t used = 0U;
            for (const auto & entry : *entries)
                used += entry . bytes;
            if (used <= available)
                return true;
            std::ranges::sort(*entries, {}, &CacheEntry::access);
            for (const auto & entry : *entries)
                {
                if (remove_product(entry . path))
                    used -= entry . bytes;
                if (used <= available)
                    return true;
                }
            return false;
            }

        struct ProductLocation
            {
            std::filesystem::path directory;
            Digest                key;
            std::uint64_t         budget;

            auto operator<=>(const ProductLocation &) const = default;
            };

        // Share a read or build only while it is in progress. The disk cache retains
        // published products. Callers still own their results when working concurrently.
        template <class Product, class Load> Product coalesce_product(const ProductLocation & location, Load && load)
            {
            static_assert(std::is_nothrow_move_constructible_v <Product>);
            struct PendingProduct
                {
                std::thread::id         loader = std::this_thread::get_id();
                std::condition_variable ready;
                std::optional <Product> product;
                std::exception_ptr      failure;
                };
            static std::mutex                                                   mutex;
            static std::map <ProductLocation, std::shared_ptr <PendingProduct>> active;

            std::unique_lock lock(mutex);
            if (const auto found = active . find(location); found != active . end())
                {
                const auto pending = found -> second;
                if (pending -> loader == std::this_thread::get_id())
                    {
                    throw std::logic_error("A derived product build cannot request itself.");
                    }
                pending -> ready . wait(lock, [&] { return pending -> product || pending -> failure; });
                lock . unlock();
                if (pending -> failure)
                    std::rethrow_exception(pending -> failure);
                return *pending -> product;
                }

            const auto pending = std::make_shared <PendingProduct>();
            const auto entry   = active . emplace(location, pending) . first;
            lock . unlock();

            std::optional <Product> loaded;
            std::exception_ptr      failure;
            try
                {
                loaded . emplace(load());
                }
            catch (...)
                {
                failure = std::current_exception();
                }

            lock . lock();
            const bool shared = pending . use_count() > 2; // The loader and the table each hold a reference.
            if (shared)
                {
                if (loaded)
                    pending -> product . emplace(std::move(*loaded));
                pending -> failure = failure;
                }
            active . erase(entry);
            lock . unlock();
            if (shared)
                pending -> ready . notify_all();
            if (failure)
                std::rethrow_exception(failure);
            if (shared)
                return *pending -> product;
            return std::move(*loaded);
            }

        std::optional <ProductLocation> locate_product(const DerivedDataKey & key, const DerivedDataOptions & options)
            {
            if (!options . enabled || options . budget_bytes < header_size || key . product . empty())
                return std::nullopt;
            auto directory = safe_directory(options . directory);
            if (directory . empty())
                return std::nullopt;
            const auto fingerprint = hash_key(key);
            if (!fingerprint)
                return std::nullopt;
            return ProductLocation{std::move(directory), *fingerprint, options . budget_bytes};
            }

        void record_access(const std::filesystem::path & path)
            {
            std::error_code error;
            const auto      last_access = std::filesystem::last_write_time(path, error);
            const auto      now         = std::filesystem::file_time_type::clock::now();
            if (!error && now - last_access >= touch_interval)
                std::filesystem::last_write_time(path, now, error);
            }

        std::optional <std::vector <std::uint8_t>> read_product(
                const ProductLocation &  location,
                std::span <std::uint8_t> product_header,
                std::uint64_t            maximum_data_bytes
                )
            {
            const auto path = location . directory / product_name(location . key);
            if (product_header . size() > stream_limit - header_size || !regular_cache_file(path))
                return std::nullopt;
            std::ifstream input(path, std::ios::binary | std::ios::ate);
            const auto    bytes   = input . tellg();
            const auto    minimum = header_size + product_header . size();
            if (bytes < 0 || static_cast <std::uint64_t>(bytes) < minimum ||
                static_cast <std::uint64_t>(bytes) > location . budget || !input . seekg(0))
                return std::nullopt;
            const auto size = static_cast <std::uint64_t>(bytes) - minimum;
            std::vector <std::uint8_t> data;
            if (size > maximum_data_bytes || size > data . max_size() || size > stream_limit)
                return std::nullopt;
            std::array < char, magic . size() > signature{};
            Digest expected{};
            if (!input . read(signature . data(), static_cast <std::streamsize>(signature . size())) || signature != magic ||
                !input . read(reinterpret_cast <char *>(expected . data()), static_cast <std::streamsize>(expected . size())) ||
                (!product_header . empty() && !input . read(
                    reinterpret_cast <char *>(product_header . data()), static_cast <std::streamsize>(product_header . size()))))
                {
                return std::nullopt;
                }
            try
                {
                data . resize(static_cast <std::size_t>(size));
                }
            catch (const std::bad_alloc &)
                {
                return std::nullopt;
                }
            if ((!data . empty() && !input . read(reinterpret_cast <char *>(data . data()), static_cast <std::streamsize>(size))) ||
                input . peek() != std::char_traits <char>::eof() || hash_product(location . key, product_header, data) != expected)
                {
                return std::nullopt;
                }
            input . close();
            record_access(path);
            return data;
            }

        void store_product(const ProductLocation & location, Bytes product_header, Bytes data)
            {
            const auto limit = std::min(location . budget, stream_limit);
            if (limit < header_size || product_header . size() > limit - header_size)
                return;
            const auto overhead = header_size + product_header . size();
            if (data . size() > limit - overhead)
                return;
            const auto bytes = overhead + data . size();
            const auto fingerprint = hash_product(location . key, product_header, data);
            if (!fingerprint)
                return;
            const auto path = location . directory / product_name(location . key);
            try
                {
                if (safe_directory(location . directory) . empty())
                    return;
                std::filesystem::create_directories(location . directory);
                if (safe_directory(location . directory) . empty())
                    return;
                const DirectoryLock lock(location . directory);
                if (!lock || !make_space(location . directory, path, location . budget - bytes))
                    return;
                const auto flags = GetFileAttributesW(path . c_str());
                if (flags != INVALID_FILE_ATTRIBUTES && (flags & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0U)
                    return;
                platform::write_atomic_file(
                                            path,
                                            [&](std::ostream & output)
                                                {
                                                output . write(magic . data(), static_cast <std::streamsize>(magic . size()));
                                                output . write(
                                                               reinterpret_cast <const char *>(fingerprint -> data()),
                                                               static_cast <std::streamsize>(fingerprint -> size())
                                                              );
                                                if (!product_header . empty())
                                                    output . write(
                                                                   reinterpret_cast <const char *>(product_header . data()),
                                                                   static_cast <std::streamsize>(product_header . size())
                                                                  );
                                                if (!data . empty())
                                                    output . write(reinterpret_cast <const char *>(data . data()),
                                                                    static_cast <std::streamsize>(data . size()));
                                                }
                                           );
                }
            catch (const std::runtime_error &)
                {
                // A failed cache publication does not prevent building or consuming the product.
                }
            }

        std::filesystem::path environment_path(const wchar_t * name)
            {
            wchar_t *   value  = nullptr;
            std::size_t length = 0U;
            const auto status = _wdupenv_s(&value, &length, name);
            std::unique_ptr <wchar_t, decltype(&std::free)> storage(value, &std::free);
            return status == 0 && storage ? std::filesystem::path(storage . get()) : std::filesystem::path{};
            }

        void trim_cache(const DerivedDataOptions & options)
            {
            if (!options . enabled || options . budget_bytes == 0U)
                return;
            const auto directory = safe_directory(options . directory);
            if (directory . empty() || GetFileAttributesW(directory . c_str()) == INVALID_FILE_ATTRIBUTES)
                return;
            const DirectoryLock lock(directory);
            if (lock)
                static_cast <void>(make_space(directory, {}, options . budget_bytes));
            }
        } // namespace

    std::filesystem::path default_derived_data_directory()
        {
        if (auto override_directory = derived_data_directory_override())
            return std::move(*override_directory);
        return default_local_derived_data_directory();
        }

    std::filesystem::path default_local_derived_data_directory()
        {
        auto root = environment_path(L"LOCALAPPDATA");
        return root . empty() ? root : root / L"TajemnikTV" / L"TajsEngine" / L"DerivedData";
        }

    std::optional <std::filesystem::path> derived_data_directory_override()
        {
        auto root = environment_path(L"TAJSENGINE_DERIVED_DATA");
        if (root . empty())
            return std::nullopt;
        return root;
        }

    DerivedDataOptions derived_data_options()
        {
        auto &                 state = option_state();
        const std::scoped_lock lock(state . mutex);
        return state . options;
        }

    void set_derived_data_options(DerivedDataOptions options)
        {
        auto & state = option_state();
        {
            const std::scoped_lock lock(state . mutex);
            state . options = options;
        }
        trim_cache(options);
        }

    std::vector <std::uint8_t> derived_bytes(
            const DerivedDataKey &                               key,
            const DerivedDataOptions &                           options,
            const std::function <std::vector <std::uint8_t>()> & generate
            )
        {
        const auto product = locate_product(key, options);
        if (!product)
            return generate();
        return coalesce_product <std::vector <std::uint8_t>>(
                                                             *product,
                                                             [&]
                                                                 {
                                                                 if (auto cached = read_product(*product, {}, options . budget_bytes))
                                                                     return std::move(*cached);
                                                                 auto data = generate();
                                                                 store_product(*product, {}, data);
                                                                 return data;
                                                                 }
                                                            );
        }

    std::uint64_t derived_data_usage(const DerivedDataOptions & options)
        {
        const auto entries = cache_entries(safe_directory(options . directory));
        if (!entries)
            return 0U;
        std::uint64_t size = 0U;
        for (const auto & entry : *entries)
            size += entry . bytes;
        return size;
        }

    bool derived_data_directory_usable(const DerivedDataOptions & options)
        {
        return !safe_directory(options . directory) . empty();
        }

    std::uint64_t clear_derived_data(const DerivedDataOptions & options)
        {
        const auto directory = safe_directory(options . directory);
        if (directory . empty() || GetFileAttributesW(directory . c_str()) == INVALID_FILE_ATTRIBUTES)
            return 0U;
        const DirectoryLock lock(directory);
        if (!lock)
            return 0U;
        const auto entries = cache_entries(directory);
        if (!entries)
            return 0U;
        std::uint64_t removed = 0U;
        for (const auto & entry : *entries)
            {
            if (remove_product(entry . path))
                removed += entry . bytes;
            }
        return removed;
        }

    platform::RgbaImage decoded_texture(std::span <const std::uint8_t> encoded, unsigned maximum_extent)
        {
        return decoded_texture(encoded, maximum_extent, derived_data_options());
        }

    platform::RgbaImage decoded_texture(
            std::span <const std::uint8_t> encoded,
            unsigned                       maximum_extent,
            const std::filesystem::path &  cache
            )
        {
        return decoded_texture(encoded, maximum_extent, DerivedDataOptions{.directory = cache});
        }

    platform::RgbaImage decoded_texture(
            std::span <const std::uint8_t> encoded,
            unsigned                       maximum_extent,
            const DerivedDataOptions &     options
            )
        {
        const auto settings = little_endian(maximum_extent);
        const auto product  = locate_product({.product = "texture-rgba8", .input = encoded, .settings = settings}, options);
        if (!product)
            return platform::decode_texture_image(encoded, maximum_extent);
        return coalesce_product <platform::RgbaImage>(
                                                      *product,
                                                      [&]() -> platform::RgbaImage
                                                          {
                                                          std::array <std::uint8_t, 8U> extent{};
                                                          if (auto pixels = read_product(*product, extent, per_image_budget))
                                                              {
                                                              const auto width  = read_uint32(std::span(extent) . first <4>());
                                                              const auto height = read_uint32(std::span(extent) . last <4>());
                                                              const auto limit  = maximum_extent != 0U ? maximum_extent : 16'384u;
                                                              if (width != 0U && height != 0U && (std::max)(width, height) <= limit && 4ull * width *
                                                                  height == pixels -> size())
                                                                  {
                                                                  return {width, height, std::move(*pixels)};
                                                                  }
                                                              }
                                                          auto image = platform::decode_texture_image(encoded, maximum_extent);
                                                          if (image . pixels . size() <= per_image_budget)
                                                              {
                                                              std::ranges::copy(little_endian(image . width), extent . begin());
                                                              std::ranges::copy(little_endian(image . height), extent . begin() + 4);
                                                              store_product(*product, extent, image . pixels);
                                                              }
                                                          return image;
                                                          }
                                                     );
        }
    } // namespace tajs::assets
