#pragma once

#include <array>
#include <string_view>

namespace tajs::scene {
enum class RayBuildMethod { Median, BinnedSah, Morton };
enum class RayTraversalMethod { Binary, Stackless, Wide4 };
inline constexpr std::array<std::string_view, 3> ray_build_names{"median", "binned_sah", "morton"};
inline constexpr std::array<std::string_view, 3> ray_traversal_names{"binary", "stackless", "wide4"};

struct RayBuildSettings {
    RayBuildMethod     build = RayBuildMethod::Median;
    RayTraversalMethod traversal = RayTraversalMethod::Binary;
    bool               asynchronous = false;

    bool operator==(RayBuildSettings const&) const = default;
};
} // namespace tajs::scene
