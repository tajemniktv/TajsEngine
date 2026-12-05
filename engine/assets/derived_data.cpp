#include "engine/assets/derived_data.h"

#include "engine/platform/atomic_file.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <limits>

namespace tajs::assets {
namespace {

constexpr std::array<char, 8> magic{'T', 'A', 'J', 'S', 'R', 'G', 'B', '1'};
constexpr std::uint64_t per_image_budget = 64 * 1024 * 1024;
constexpr std::uint64_t directory_budget = 512 * 1024 * 1024;

std::wstring fingerprint(std::span<const std::uint8_t> bytes) {
    struct Sha256 {
        BCRYPT_ALG_HANDLE algorithm{};
        Sha256() { BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0); }
        ~Sha256() { if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0); }
    };
    static const Sha256 sha;
    std::array<std::uint8_t, 32> digest{};
    if (!sha.algorithm || bytes.size() > std::numeric_limits<ULONG>::max() ||
        BCryptHash(sha.algorithm, nullptr, 0, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()),
                   digest.data(), static_cast<ULONG>(digest.size())) < 0) return {};
    constexpr std::wstring_view hex = L"0123456789abcdef";
    std::wstring result;
    result.reserve(digest.size() * 2);
    for (auto byte : digest) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 15]);
    }
    return result;
}

platform::RgbaImage read_product(const std::filesystem::path &path, unsigned limit) {
    std::ifstream input(path, std::ios::binary);
    std::array<char, magic.size()> header{};
    std::array<std::uint32_t, 2> extent{};
    if (!input.read(header.data(), header.size()) || header != magic ||
        !input.read(reinterpret_cast<char *>(extent.data()), sizeof(extent))) return {};
    const auto [width, height] = extent;
    if (!width || !height || std::max(width, height) > (limit ? limit : 16'384u)) return {};
    const auto bytes = 4ull * width * height;
    if (bytes > per_image_budget) return {};
    platform::RgbaImage image{width, height, std::vector<std::uint8_t>(static_cast<std::size_t>(bytes))};
    if (!input.read(reinterpret_cast<char *>(image.pixels.data()), static_cast<std::streamsize>(bytes)) ||
        input.peek() != std::char_traits<char>::eof()) return {};
    return image;
}

void prune_products(const std::filesystem::path &directory, const std::filesystem::path &keep) {
    struct Entry {
        std::filesystem::path path;
        std::filesystem::file_time_type written;
        std::uint64_t bytes;
    };
    std::error_code error;
    std::vector<Entry> entries;
    std::uint64_t total = 0;
    for (auto item = std::filesystem::directory_iterator(directory, error); !error && item != std::filesystem::directory_iterator{};
         item.increment(error)) {
        if (item->path().extension() != L".rgba8" || !item->path().filename().wstring().starts_with(L"rgba8-v1-")) continue;
        std::error_code file_error;
        if (!item->is_regular_file(file_error)) continue;
        const auto size = item->file_size(file_error);
        if (file_error) continue;
        const auto time = item->last_write_time(file_error);
        if (file_error) continue;
        total += size;
        if (item->path() != keep) entries.push_back({item->path(), time, size});
    }
    if (total <= directory_budget) return;
    std::ranges::sort(entries, {}, &Entry::written);
    for (const auto &entry : entries) {
        if (std::filesystem::remove(entry.path, error)) total -= entry.bytes;
        if (total <= directory_budget) break;
    }
}

} // namespace

std::filesystem::path default_derived_data_directory() {
    const auto environment = [](const wchar_t *name) {
        wchar_t *value = nullptr;
        std::size_t length = 0;
        _wdupenv_s(&value, &length, name);
        std::filesystem::path path = value ? value : L"";
        std::free(value);
        return path;
    };
    auto root = environment(L"TAJSENGINE_DERIVED_DATA");
    if (!root.empty()) return root;
    root = environment(L"LOCALAPPDATA");
    return root.empty() ? root : root / L"TajemnikTV" / L"TajsEngine" / L"DerivedData";
}

platform::RgbaImage decoded_texture(std::span<const std::uint8_t> encoded, unsigned maximum_extent,
                                    const std::filesystem::path &cache) {
    if (cache.empty()) return platform::decode_texture_image(encoded, maximum_extent);
    const auto digest = fingerprint(encoded);
    if (digest.empty()) return platform::decode_texture_image(encoded, maximum_extent);
    const auto path = cache / (L"rgba8-v1-" + digest + L"-" + std::to_wstring(maximum_extent) + L".rgba8");
    if (auto product = read_product(path, maximum_extent); product.width) return product;

    auto image = platform::decode_texture_image(encoded, maximum_extent);
    if (image.pixels.size() > per_image_budget) return image;
    try {
        std::filesystem::create_directories(cache);
        platform::write_atomic_file(path, [&](std::ostream &out) {
            const std::array<std::uint32_t, 2> extent{image.width, image.height};
            out.write(magic.data(), magic.size());
            out.write(reinterpret_cast<const char *>(extent.data()), sizeof(extent));
            out.write(reinterpret_cast<const char *>(image.pixels.data()), static_cast<std::streamsize>(image.pixels.size()));
        });
        prune_products(cache, path);
    } catch (const std::filesystem::filesystem_error &) {
        // A shared, unavailable, or read-only cache does not prevent loading the source.
    } catch (const std::runtime_error &) {
        // A full cache volume does not prevent loading the source.
    }
    return image;
}

} // namespace tajs::assets
