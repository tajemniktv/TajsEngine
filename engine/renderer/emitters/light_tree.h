#pragma once

#include <DirectXMath.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace tajs::renderer {
struct AnalyticLight;
inline constexpr std::uint32_t invalid_light_index = std::numeric_limits<std::uint32_t>::max();

// Preorder hierarchy shared with emitters/lights.slang. An internal node has no light;
// next skips its complete subtree. Leaves retain the original analytic-light table row.
struct LightTreeNode {
    DirectX::XMFLOAT3 minimum{};
    std::uint32_t     light_index = invalid_light_index;
    DirectX::XMFLOAT3 maximum{};
    std::uint32_t     next = invalid_light_index;
};

static_assert(sizeof(LightTreeNode) == 32U);
static_assert(offsetof(LightTreeNode, light_index) == 12U && offsetof(LightTreeNode, maximum) == 16U &&
              offsetof(LightTreeNode, next) == 28U);

// Point/spot spheres use conservative range bounds. Directionals and exceptional
// nonfinite/overflowing bounds remain uncullable; no light is dropped or reordered.
std::vector<LightTreeNode> build_light_tree(std::span<AnalyticLight const> lights);

// Non-owning CPU counterpart to shader traversal, useful for inspection and validation.
// Nodes must outlive the iterator. Nonfinite query positions conservatively return all leaves.
class LightTreeIterator {
public:
    LightTreeIterator(std::span<LightTreeNode const> nodes, DirectX::XMFLOAT3 position);
    [[nodiscard]] std::optional<std::uint32_t> next();
    [[nodiscard]] std::size_t visited_nodes() const { return visited_nodes_; }

private:
    std::span<LightTreeNode const> nodes_;
    DirectX::XMFLOAT3              position_;
    std::uint32_t                  cursor_;
    bool                           cull_;
    std::size_t                    visited_nodes_ = 0U;
};
} // namespace tajs::renderer
