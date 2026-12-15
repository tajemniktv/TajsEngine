#pragma once

#include <array>
#include <string_view>

namespace tajs::scene {
enum class RayBuildMethod { Median, BinnedSah, Morton };
// Serialized under ray_traversal. The mesh layout constrains available walks.
enum class RayTraversalMethod { Binary, Stackless, Wide4, Compressed8, Compact8 };
enum class RayTraversalOrder { Octant, NearFirst };
inline constexpr std::array<std::string_view, 2> ray_order_names{"octant", "near_first"};
inline constexpr std::array<std::string_view, 2> ray_order_labels{"Ray octant", "Near first"};
inline constexpr std::array<std::string_view, 3> ray_build_names{"median", "binned_sah", "morton"};
inline constexpr std::array<std::string_view, 5> ray_traversal_names{"binary", "stackless", "wide4", "compressed8", "compact8"};
inline constexpr std::array<std::string_view, 3> ray_build_labels{"Median split", "Binned SAH", "Morton order"};
inline constexpr std::array<std::string_view, 5> ray_traversal_labels{"Binary", "Stackless", "Wide (4 children)", "Compressed BVH8 (96 B)",
                                                                      "Compact BVH8 (80 B)"};
inline constexpr std::array<std::string_view, 3> ray_geometry_labels{"Rebuild", "Refit", "Refit and split animated meshes"};

[[nodiscard]] constexpr bool supports_gpu_build(RayTraversalMethod traversal) {
    return traversal == RayTraversalMethod::Binary || traversal == RayTraversalMethod::Compressed8 ||
           traversal == RayTraversalMethod::Compact8;
}

struct RayBuildSettings {
    RayBuildMethod     build = RayBuildMethod::Median;
    RayTraversalMethod traversal = RayTraversalMethod::Binary;
    bool               asynchronous = false;
    RayBuildMethod     instance_build = RayBuildMethod::Median;
    unsigned           instance_rebuild_percent = 0;
    bool               split_triangles = false;
    bool               gpu_binary = true;

    RayTraversalOrder order = RayTraversalOrder::Octant;

    [[nodiscard]] constexpr bool selectable_order() const { return traversal == RayTraversalMethod::Compact8; }
    [[nodiscard]] constexpr RayTraversalOrder effective_order() const { return selectable_order() ? order : RayTraversalOrder::Octant; }
    [[nodiscard]] float instance_rebuild_ratio() const {
        return instance_rebuild_percent == 0 ? 0.F : 1.F + static_cast<float>(instance_rebuild_percent) * .01F;
    }

    bool operator==(RayBuildSettings const&) const = default;
};
} // namespace tajs::scene
