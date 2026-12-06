#pragma once

#include "engine/platform/image.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <string_view>

namespace tajs::assets
    {
    std::filesystem::path                 default_derived_data_directory();
    std::filesystem::path                 default_local_derived_data_directory();
    std::optional <std::filesystem::path> derived_data_directory_override();

    inline constexpr std::uint64_t default_derived_data_budget = 4ULL * 1024 * 1024 * 1024;

    struct DerivedDataOptions
        {
        std::filesystem::path directory    = default_derived_data_directory();
        std::uint64_t         budget_bytes = default_derived_data_budget;
        bool                  enabled      = true;
        };

    DerivedDataOptions derived_data_options();
    void               set_derived_data_options(DerivedDataOptions const & options);

    struct DerivedDataKey
        {
        std::string_view                   product;
        std::uint32_t                      product_version = 1;
        std::uint32_t                      builder_version = 1;
        std::span <std::uint8_t const>     input;
        std::span <std::uint8_t const>     settings;
        // Use a stable order and include the identity and version or content hash of each dependency.
        std::span <std::string_view const> dependency_versions{};
        };

    std::vector <std::uint8_t> derived_bytes(
            DerivedDataKey const &                               key,
            DerivedDataOptions const &                           options,
            std::function <std::vector <std::uint8_t>()> const & generate
            );
    bool          derived_data_directory_usable(DerivedDataOptions const & options);
    std::uint64_t derived_data_usage(DerivedDataOptions const & options);
    // Clears managed product files and returns the number of bytes removed.
    std::uint64_t clear_derived_data(DerivedDataOptions const & options);

    platform::RgbaImage decoded_texture(std::span <std::uint8_t const> encoded, unsigned maximum_extent = 0);
    platform::RgbaImage decoded_texture(
            std::span <std::uint8_t const> encoded,
            unsigned                       maximum_extent,
            std::filesystem::path const &  cache
            );
    platform::RgbaImage decoded_texture(
            std::span <std::uint8_t const> encoded,
            unsigned                       maximum_extent,
            DerivedDataOptions const &     options
            );
    } // namespace tajs::assets
