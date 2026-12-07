#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace tajs::ecs {
using Revision = std::uint64_t;
inline constexpr std::uint32_t invalid_slot = std::numeric_limits<std::uint32_t>::max();

// A process-local handle. Persistent scene/asset identities are stored separately.
struct Entity {
    std::uint32_t slot = invalid_slot;
    std::uint32_t generation = 0;
    std::uint64_t world = 0;

    explicit operator bool() const noexcept { return slot != invalid_slot && generation != 0 && world != 0; }
    bool operator==(Entity const&) const = default;
};

struct EntityHash {
    std::size_t operator()(Entity entity) const noexcept {
        auto const identity = (static_cast<std::uint64_t>(entity.generation) << 32U) | entity.slot;
        auto const mixed = identity ^ (entity.world + 0x9e3779b97f4a7c15ULL + (identity << 6U) + (identity >> 2U));
        return static_cast<std::size_t>(mixed ^ (mixed >> 32U));
    }
};

struct ChangeCursor {
    std::uint64_t epoch = 0;
    Revision      revision = 0;
    Revision      structural_revision = 0;
};
} // namespace tajs::ecs
