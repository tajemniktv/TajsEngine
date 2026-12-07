#include "engine/core/asset_id.h"

#include <objbase.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <format>
#include <functional>
#include <stdexcept>

namespace tajs::assets {
std::size_t AssetIdHash::operator()(AssetId const id) const noexcept {
    return std::hash<std::uint64_t>{}(id.high) ^ std::rotl(std::hash<std::uint64_t>{}(id.low), 1);
}

std::string asset_id_string(AssetId const id) {
    return std::format("{:08x}-{:04x}-{:04x}-{:04x}-{:012x}", id.high >> 32, (id.high >> 16) & 0xffffU, id.high & 0xffffU, id.low >> 48,
                       id.low & 0xffffffffffffULL);
}

AssetId parse_asset_id(std::string_view text) {
    std::array<char, 32U> digits{};
    if (text.size() == digits.size()) {
        std::ranges::copy(text, digits.begin());
    } else if (text.size() == 36U && text[8U] == '-' && text[13U] == '-' && text[18U] == '-' && text[23U] == '-') {
        auto output = digits.begin();
        for (std::size_t i = 0U; i < text.size(); ++i) {
            if (i != 8U && i != 13U && i != 18U && i != 23U) {
                *output++ = text[i];
            }
        }
    } else {
        throw std::invalid_argument("Expected a 128-bit asset ID.");
    }
    AssetId    id;
    auto const parse = [](char const* first, char const* last, std::uint64_t& result) {
        auto const report = std::from_chars(first, last, result, 16);
        return report.ec == std::errc{} && report.ptr == last;
    };
    if (!parse(digits.data(), digits.data() + 16, id.high) || !parse(digits.data() + 16, digits.data() + 32, id.low)) {
        throw std::invalid_argument("Expected a hexadecimal asset ID.");
    }
    return id;
}

AssetId new_asset_id() {
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) {
        throw std::runtime_error("Could not create an asset ID.");
    }
    AssetId id{.high = (static_cast<std::uint64_t>(guid.Data1) << 32U) | (static_cast<std::uint64_t>(guid.Data2) << 16U) | guid.Data3,
               .low = 0U};
    for (auto const byte : guid.Data4) {
        id.low = (id.low << 8) | byte;
    }
    return id;
}
} // namespace tajs::assets
