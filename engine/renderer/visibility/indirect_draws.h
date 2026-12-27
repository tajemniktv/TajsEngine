#pragma once

#include <d3d12.h>
#include <DirectXMath.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <functional>
#include <vector>

namespace tajs::renderer {
struct CullingBounds {
    DirectX::XMFLOAT3 min;
    DirectX::XMFLOAT3 max;
    unsigned          casts_shadows;
    float             shadow_error_m = 0.F;
};

// A batch keeps mesh / pipeline bindings fixed. Both camera and shadow
// commands address the original vertex and instance buffers directly.
struct CullingBatch {
    unsigned      first;
    unsigned      count;
    unsigned      index_count;
    unsigned      first_command = 0;
    unsigned      command_count = 1;
    unsigned      first_block = 0;
    unsigned      block_count = 0;
    unsigned      first_index = 0;
    int           base_vertex = 0;
    std::uint64_t pool = 0;
    // Number of adjacent singleton meshes submitted by the leader.
    unsigned submission_span = 1;
    bool     cluster_bounds = false;
};

struct CullingCommand {
    bool operator==(CullingCommand const&) const = default;
    unsigned first;
    unsigned count;
    unsigned index_count;
    unsigned source_first;
    unsigned first_index;
    unsigned index_base = 0;
    int      vertex_base = 0;
    unsigned parent = ~0U;
    float    refine_below_w = 0.F;
};

// One group owns a bounded range of instance-major (instance, cluster) pairs.
// A zero command_count denotes independent packed singleton meshes, one per row.
// The table of bounds is cluster-major so all instances share index ranges.
struct CullingBlock {
    bool operator==(CullingBlock const&) const = default;
    unsigned first_command;
    unsigned command_count;
    unsigned first_row;
    unsigned row_count;
    unsigned first_argument;
    unsigned parent_bounds = ~0U;

    // Packed meshes and whole-instance blocks always start at local primitive zero.
    [[nodiscard]] bool needs_primitive_base() const { return command_count > 1; }
};

// Only visibility subranges consume a root constant before each draw.
struct IdentityDraw {
    unsigned                     first_primitive;
    D3D12_DRAW_INDEXED_ARGUMENTS arguments;
};

struct CullingVolume {
    std::array<DirectX::XMFLOAT4, 6U> planes;
    // Dot with a world position to get the projection's allowed error in metres.
    DirectX::XMFLOAT4 shadow_tolerance{};
};

CullingVolume shadow_volume(DirectX::XMFLOAT4X4 const& matrix, unsigned extent, float error_texels = .5F);
CullingVolume culling_volume(DirectX::XMFLOAT4X4 const& matrix, float left = -1.F, float right = 1.F, float bottom = -1.F, float top = 1.F);

// Each view has command and rejection counts per block, followed by space
// for the worst case of one indirect draw per candidate. No CPU readback
// or append counter reset is needed to submit the next view.
struct IndirectDrawLayout {
    static constexpr unsigned   block_rows = 4096;
    static constexpr unsigned   instance_block_rows = 1024;
    static constexpr unsigned   shadow_budget = 64U * 1024U * 1024U;
    std::vector<CullingCommand> commands;
    std::vector<CullingBlock>   blocks;
    unsigned                    view_bytes = 0;
    unsigned                    camera_bytes = 0;
    [[nodiscard]] bool has_clusters() const { return camera_bytes != view_bytes; }
    unsigned regular_blocks = 0;
    [[nodiscard]] unsigned dispatch_groups() const {
        return regular_blocks + (static_cast<unsigned>(blocks.size()) - regular_blocks + 63U) / 64U;
    }

    static IndirectDrawLayout prepare(std::span<CullingBatch> batches, std::vector<CullingCommand> commands, std::size_t bounds_count,
                                      std::size_t source_count);
    // Append conservative spatial parents after the original row table.
    // Generated bounds cannot use host-computed parents.
    void append_parents(std::vector<CullingBounds>& bounds);
    // Reader addresses a command and an instance offset within that command.
    void rebuild_parent(unsigned index, std::vector<CullingBounds>& output,
                        std::function<CullingBounds(unsigned, unsigned)> const& read) const;
    [[nodiscard]] unsigned shadow_capacity() const { return view_bytes ? shadow_budget / view_bytes : 0U; }
    [[nodiscard]] unsigned count_offset(unsigned block) const { return block * sizeof(unsigned); }
    // Mixed camera blocks reserve the largest stride. Inside a block the
    // records are tightly packed at the stride of its own command signature.
    [[nodiscard]] unsigned argument_offset(unsigned block, bool identity) const;
    // Explicit diagnostics only. Decode merged draws back to the same per-
    // cluster counts for all visibility providers and verify source ranges.
    [[nodiscard]] std::size_t row_count() const { return commands.empty() ? 0U : commands.back().first + commands.back().count; }
    // When supplied, visible_rows receives one flag per bound in command-major order.
    [[nodiscard]] std::vector<unsigned> counts(std::span<std::byte const> data, bool identity,
                                               std::span<std::uint8_t> visible_rows = {}) const;
};
} // namespace tajs::renderer
