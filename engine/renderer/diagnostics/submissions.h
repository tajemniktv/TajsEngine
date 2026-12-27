#pragma once

#include <cstdint>

namespace tajs::renderer {
// CPU counts are indexed by consuming pass. Optional GPU counts describe
// the entire culling dispatch, including ranges unused by a later pass.
struct GeometrySubmissions {
    std::uint64_t batches = 0;
    std::uint64_t bindings = 0;
    std::uint64_t direct = 0;
    std::uint64_t indirect = 0;
    std::uint64_t primitive_base_calls = 0;
    std::uint64_t candidates = 0;
    std::uint64_t direct_fallbacks = 0;
    std::uint64_t gpu_commands = 0;
    std::uint64_t rejected = 0;
    bool          gpu_counts_valid = false;
};
} // namespace tajs::renderer
