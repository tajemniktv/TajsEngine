#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace tajs::assets
    {
    struct AssetId
        {
        std::uint64_t high = 0, low = 0;

        constexpr explicit operator bool() const { return high || low; }
        // MSVC STL's vectorized find can misclassify a defaulted 16-byte equality under clang-cl.
        constexpr bool     operator==(AssetId const & other) const noexcept { return high == other . high && low == other . low; }
        auto               operator<=>(AssetId const &) const = default;
        };

    struct AssetIdHash
        {
        std::size_t operator()(AssetId id) const noexcept;
        };

    std::string asset_id_string(AssetId id);
    AssetId     parse_asset_id(std::string_view text);
    AssetId     new_asset_id();
    } // namespace tajs::assets
