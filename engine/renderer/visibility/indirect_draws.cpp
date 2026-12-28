#include "engine/renderer/visibility/indirect_draws.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::renderer {
namespace {
using DirectX::XMFLOAT4;
using Argument = D3D12_DRAW_INDEXED_ARGUMENTS;
static_assert(sizeof(Argument) == 20U);
static_assert(sizeof(IdentityDraw) == 24U && offsetof(IdentityDraw, arguments) == 4U);

constexpr unsigned draw_stride(bool identity) { return identity ? sizeof(IdentityDraw) : sizeof(Argument); }
static_assert(sizeof(CullingBounds) == 32U && offsetof(CullingBounds, casts_shadows) == 24U);
static_assert(sizeof(CullingBlock) == 24U && offsetof(CullingBlock, first_argument) == 16U);
static_assert(sizeof(CullingCommand) == 36U && offsetof(CullingCommand, first_index) == 16U);
static_assert(sizeof(CullingVolume) == 112U);

template <typename T> T read(std::span<std::byte const> data, std::size_t offset) {
    T value;
    std::memcpy(&value, data.data() + offset, sizeof(T));
    return value;
}
} // namespace

CullingVolume culling_volume(DirectX::XMFLOAT4X4 const& m, float left, float right, float bottom, float top) {
    // Row-vector projection and D3D depth [0,w]. Keep planes unnormalized:
    // an infinite-range light can have a degenerate far-plane normal.
    return {.planes = {XMFLOAT4{m._11 - left * m._14, m._21 - left * m._24, m._31 - left * m._34, m._41 - left * m._44},
                       XMFLOAT4{right * m._14 - m._11, right * m._24 - m._21, right * m._34 - m._31, right * m._44 - m._41},
                       XMFLOAT4{m._12 - bottom * m._14, m._22 - bottom * m._24, m._32 - bottom * m._34, m._42 - bottom * m._44},
                       XMFLOAT4{top * m._14 - m._12, top * m._24 - m._22, top * m._34 - m._32, top * m._44 - m._42},
                       XMFLOAT4{m._13, m._23, m._33, m._43}, XMFLOAT4{m._14 - m._13, m._24 - m._23, m._34 - m._33, m._44 - m._43}}};
}

CullingVolume shadow_volume(DirectX::XMFLOAT4X4 const& m, unsigned extent, float error_texels) {
    auto volume = culling_volume(m);
    if (!extent || !(error_texels > 0) || !std::isfinite(error_texels))
        return volume;
    // Orthogonal light axes. Include radial displacement at the full
    // projection corner for point faces and spot cones. A scissor never
    // changes this bound, even if a single atlas page is refreshed.
    float const scale = std::max(std::hypot(m._11, m._21, m._31), std::hypot(m._12, m._22, m._32));
    float const depth = std::hypot(m._14, m._24, m._34);
    if (scale > 0.F && std::isfinite(scale) && std::isfinite(depth)) {
        float const factor = 2.F * error_texels / (float(extent) * std::hypot(scale, depth, depth));
        volume.shadow_tolerance = {factor * m._14, factor * m._24, factor * m._34, factor * m._44};
    }
    return volume;
}

IndirectDrawLayout IndirectDrawLayout::prepare(std::span<CullingBatch> batches, std::vector<CullingCommand> commands,
                                               std::size_t bounds_count, std::size_t source_count) {
    if (bounds_count > std::numeric_limits<unsigned>::max() / sizeof(Argument)) {
        throw std::invalid_argument("Indirect draws exceed the GPU buffer address range.");
    }

    IndirectDrawLayout result;
    result.commands = std::move(commands);
    result.blocks.reserve(batches.size());
    std::size_t source = 0, row = 0, command = 0;
    for (auto& batch : batches) {
        if (batch.first != source || !batch.count || batch.count > source_count - source || batch.first_command != command ||
            !batch.command_count || batch.command_count > result.commands.size() - command) {
            throw std::invalid_argument("Visibility batches must cover contiguous nonempty source and command ranges.");
        }
        batch.submission_span = 1;
        unsigned first_index = 0;
        for (auto& range : std::span(result.commands).subspan(command, batch.command_count)) {
            // Parent commands can live in another page. The shader uses the
            // child's placement offset when fetching the parent bounds.
            if (range.parent != ~0U && (range.parent >= result.commands.size() || result.commands[range.parent].count != range.count))
                throw std::invalid_argument("Invalid replacement parent placement range.");
            if (range.first != row || range.source_first != source || range.count != batch.count || range.count > bounds_count - row ||
                !range.index_count || range.first_index != first_index || range.index_count > batch.index_count - first_index) {
                throw std::invalid_argument("Invalid mesh range in a visibility batch.");
            }
            range.index_base = batch.first_index;
            range.vertex_base = batch.base_vertex;
            first_index += range.index_count;
            row += range.count;
        }
        if (first_index != batch.index_count) {
            throw std::invalid_argument("Visibility commands must cover the entire mesh index buffer.");
        }
        // A whole batch of one needs only one lane. Pack those batches at
        // the end so a wave can cull multiple unrelated meshes at once.
        auto const rows = batch.count * batch.command_count;
        if (rows > 1) {
            batch.first_block = static_cast<unsigned>(result.blocks.size());
            auto const base = static_cast<unsigned>(row) - rows;
            // Keep replacement tests parallel even for a single dense instance.
            bool const hierarchy = std::ranges::any_of(std::span(result.commands).subspan(command, batch.command_count),
                                                       [](auto const& c) { return c.parent != ~0U; });
            // Bound serial mask reductions per workgroup for repeated meshes.
            // Keep both rows of a replacement pair in the same dispatch block.
            auto const limit = hierarchy && batch.command_count > 2          ? 64U
                               : batch.command_count <= 2 && batch.count > 1 ? instance_block_rows
                                                                             : block_rows;
            for (unsigned first = 0; first < rows; first += limit) {
                result.blocks.push_back({batch.first_command, batch.command_count, first, std::min(limit, rows - first), base + first});
            }
            batch.block_count = static_cast<unsigned>(result.blocks.size()) - batch.first_block;
        }
        source += batch.count;
        command += batch.command_count;
    }
    if (row != bounds_count || source != source_count || command != result.commands.size()) {
        throw std::invalid_argument("Visibility publication has unused bounds, commands or instances.");
    }
    // Stable runs only. Never reorder meshes around another binding or a
    // different coverage policy. Clusters and instances keep their own merge rules.
    for (std::size_t first = 0; first < batches.size();) {
        auto&      leader = batches[first];
        auto const compatible = [&](CullingBatch const& batch) {
            return leader.pool && batch.pool == leader.pool && batch.count == 1 && batch.command_count == 1;
        };
        std::size_t end = first;
        while (end < batches.size() && end - first < block_rows && compatible(batches[end]))
            ++end;
        if (end - first < 2) {
            ++first;
            continue;
        }
        leader.submission_span = static_cast<unsigned>(end - first);
        leader.first_block = static_cast<unsigned>(result.blocks.size());
        leader.block_count = 1;
        result.blocks.push_back({leader.first_command, 0, 0, leader.submission_span, result.commands[leader.first_command].first});
        for (auto& tail : batches.subspan(first + 1, end - first - 1)) {
            tail.submission_span = 0;
            tail.first_block = leader.first_block;
        }
        first = end;
    }
    result.regular_blocks = static_cast<unsigned>(result.blocks.size());
    for (auto& batch : batches) {
        if (batch.submission_span == 1 && batch.count == 1 && batch.command_count == 1) {
            batch.first_block = static_cast<unsigned>(result.blocks.size());
            batch.block_count = 1;
            result.blocks.push_back({batch.first_command, 1, 0, 1, result.commands[batch.first_command].first});
        }
    }
    auto const header = result.blocks.size() * 2U * sizeof(unsigned);
    bool const clustered = result.commands.size() > batches.size();
    auto const camera_bytes = header + row * draw_stride(clustered);
    if (camera_bytes > std::numeric_limits<unsigned>::max()) {
        throw std::invalid_argument("Indirect count and draw buffers exceed 32-bit addressing.");
    }
    result.view_bytes = static_cast<unsigned>(header + row * sizeof(Argument));
    result.camera_bytes = static_cast<unsigned>(camera_bytes);
    return result;
}

namespace {
// A 64-lane chunk preserves original instance order. Partition by its longest
// axis and store membership instead of permuting placement or draw IDs.
// The two internal boxes carry the low and high halves of the left-child
// mask in their role words. Real eligibility always comes from leaf rows.
template <class Read> void append_spatial_children(std::vector<CullingBounds>& bounds, CullingBlock const& block, Read const& read) {
    static_assert(IndirectDrawLayout::block_rows == 64U * 64U);
    auto const stride = block.command_count;
    auto const placements = block.row_count / stride;
    for (unsigned offset = 0; offset < placements; offset += 64) {
        auto const n = std::min(64U, placements - offset);
        auto const begin = block.first_row / stride + offset;
        auto       empty = [] {
            auto hi = std::numeric_limits<float>::max();
            return CullingBounds{{hi, hi, hi}, {-hi, -hi, -hi}, 0U};
        };
        auto include = [](CullingBounds& box, CullingBounds const& child) {
            using namespace DirectX;
            XMStoreFloat3(&box.min, XMVectorMin(XMLoadFloat3(&box.min), XMLoadFloat3(&child.min)));
            XMStoreFloat3(&box.max, XMVectorMax(XMLoadFloat3(&box.max), XMLoadFloat3(&child.max)));
        };
        CullingBounds extent = empty();
        for (unsigned i = 0; i < n; ++i) {
            include(extent, read(block.first_command, begin + i));
            if (stride == 2)
                include(extent, read(block.first_command + 1, begin + i));
        }
        auto     size = DirectX::XMVectorSubtract(DirectX::XMLoadFloat3(&extent.max), DirectX::XMLoadFloat3(&extent.min));
        unsigned axis = DirectX::XMVectorGetY(size) > DirectX::XMVectorGetX(size) ? 1U : 0U;
        if (DirectX::XMVectorGetZ(size) > DirectX::XMVectorGetByIndex(size, axis))
            axis = 2;
        auto center = [axis](CullingBounds const& box) {
            return DirectX::XMVectorGetByIndex(DirectX::XMLoadFloat3(&box.min), axis) * .5F +
                   DirectX::XMVectorGetByIndex(DirectX::XMLoadFloat3(&box.max), axis) * .5F;
        };
        float const   pivot = center(extent);
        CullingBounds halves[]{empty(), empty()};
        for (unsigned i = 0; i < n; ++i) {
            bool  left = center(read(block.first_command, begin + i)) < pivot;
            auto& half = halves[left ? 0 : 1];
            include(half, read(block.first_command, begin + i));
            if (stride == 2)
                include(half, read(block.first_command + 1, begin + i));
            if (left)
                halves[i / 32].casts_shadows |= 1U << (i % 32);
        }
        for (auto& half : halves) {
            if (half.min.x > half.max.x) {
                half.min = extent.min;
                half.max = extent.max;
            }
            bounds.push_back(half);
        }
    }
}
template <class Read>
void build_parent(std::vector<CullingBounds>& bounds, CullingBlock const& block, std::span<CullingCommand const> commands,
                  Read const& read) {
    bool camera_eligible = block.command_count == 1;
    auto lo = DirectX::XMVectorReplicate(std::numeric_limits<float>::max());
    auto hi = DirectX::XMVectorNegate(lo);
    for (unsigned i = 0; i < block.row_count; ++i) {
        unsigned const row = block.first_row + i;
        auto const     command = block.first_command + (block.command_count ? row % block.command_count : i);
        auto const&    child = read(command, block.command_count ? row / block.command_count : 0);
        camera_eligible &= (child.casts_shadows & 2U) == 0;
        lo = DirectX::XMVectorMin(lo, DirectX::XMLoadFloat3(&child.min));
        hi = DirectX::XMVectorMax(hi, DirectX::XMLoadFloat3(&child.max));
    }

    auto& parent = bounds.emplace_back();
    DirectX::XMStoreFloat3(&parent.min, lo);
    DirectX::XMStoreFloat3(&parent.max, hi);
    // Keep camera and shadow eligibility on the original children.
    parent.casts_shadows = 1U;
    auto const& first = commands[block.first_command];
    // Only unconditional camera ranges can bypass the per-placement tests.
    if (camera_eligible && first.parent == ~0U && first.refine_below_w == 0.F)
        parent.casts_shadows |= 8U;
    bool const pair = block.command_count == 2 && first.parent == block.first_command + 1 && commands[first.parent].parent == ~0U;
    if ((block.command_count == 1 || pair) && block.row_count >= 256U * block.command_count) {
        parent.casts_shadows |= 4U;
        append_spatial_children(bounds, block, read);
    }
}
} // namespace

void IndirectDrawLayout::append_parents(std::vector<CullingBounds>& bounds) {
    if (bounds.size() != row_count())
        throw std::invalid_argument("Group bounds require the original culling rows.");
    for (auto& block : std::span(blocks).first(regular_blocks)) {
        // A parent must eliminate at least two iterations to amortize
        // its own projection. Never change instance or primitive order.
        if (block.row_count < 128)
            continue;
        block.parent_bounds = static_cast<unsigned>(bounds.size());
        build_parent(bounds, block, commands,
                     [&](unsigned command, unsigned i) -> CullingBounds const& { return bounds[commands[command].first + i]; });
    }
}

void IndirectDrawLayout::rebuild_parent(unsigned index, std::vector<CullingBounds>& output,
                                        std::function<CullingBounds(unsigned, unsigned)> const& read) const {
    build_parent(output, blocks.at(index), commands, read);
}

unsigned IndirectDrawLayout::argument_offset(unsigned block, bool identity) const {
    return static_cast<unsigned>(blocks.size() * 2U * sizeof(unsigned) + blocks[block].first_argument * draw_stride(identity));
}

std::vector<unsigned> IndirectDrawLayout::counts(std::span<std::byte const> data, bool identity,
                                                 std::span<std::uint8_t> visible_rows) const {
    if (data.size() != (identity ? camera_bytes : view_bytes) || (identity && !has_clusters()))
        throw std::invalid_argument("Unexpected indirect draw readback size.");
    if (!visible_rows.empty() && visible_rows.size() != row_count()) {
        throw std::invalid_argument("Indirect visibility flags must cover every bound.");
    }
    std::ranges::fill(visible_rows, 0U);
    std::vector<unsigned> result(commands.size());
    for (unsigned index = 0; index < blocks.size(); ++index) {
        auto const& block = blocks[index];
        auto const  draws = read<unsigned>(data, count_offset(index));
        if (draws > block.row_count)
            throw std::runtime_error("Indirect command count exceeds its reserved block.");
        bool const packed = !block.command_count;
        bool const primitive_base = identity && block.needs_primitive_base();
        auto const ranges = std::span(commands).subspan(block.first_command, packed ? block.row_count : block.command_count);
        auto       next = block.first_row;
        for (unsigned i = 0; i < draws; ++i) {
            auto const address = argument_offset(index, identity) + i * draw_stride(primitive_base);
            auto const draw = read<Argument>(data, address + (primitive_base ? offsetof(IdentityDraw, arguments) : 0U));
            if (packed) {
                unsigned const offset = draw.StartInstanceLocation - ranges.front().source_first;
                if (offset >= ranges.size() || offset < next || draw.InstanceCount != 1 ||
                    draw.StartIndexLocation != ranges[offset].index_base || draw.BaseVertexLocation != ranges[offset].vertex_base ||
                    draw.IndexCountPerInstance != ranges[offset].index_count) {
                    throw std::runtime_error("Invalid compacted mesh draw.");
                }
                result[block.first_command + offset] = 1;
                if (!visible_rows.empty())
                    visible_rows[ranges[offset].first] = 1;
                next = offset + 1;
                continue;
            }
            bool const pair = block.command_count == 2 && ranges.front().parent == block.first_command + 1 && ranges.back().parent == ~0U;
            auto const local = draw.StartIndexLocation - ranges.front().index_base;
            if (primitive_base && read<unsigned>(data, address) != local / 3U) {
                throw std::runtime_error("Indirect visibility draw lost its first primitive.");
            }
            auto const start = std::ranges::lower_bound(ranges, local, {}, &CullingCommand::first_index);
            if (start == ranges.end() || local != start->first_index || draw.BaseVertexLocation != start->vertex_base ||
                draw.StartInstanceLocation < start->source_first || !draw.InstanceCount || !draw.IndexCountPerInstance ||
                (block.command_count != 1 && !pair && draw.InstanceCount != 1) ||
                (pair && draw.IndexCountPerInstance != start->index_count)) {
                throw std::runtime_error("Indirect draw does not match a source range.");
            }
            auto const instance = draw.StartInstanceLocation - start->source_first;
            if (instance >= start->count || draw.InstanceCount > start->count - instance)
                throw std::runtime_error("Indirect instance range exceeds its source batch.");
            auto const first = static_cast<unsigned>(start - ranges.begin());
            auto       last = first;
            auto       remaining = draw.IndexCountPerInstance;
            while (remaining && last < block.command_count && ranges[last].index_count <= remaining) {
                remaining -= ranges[last].index_count;
                result[block.first_command + last] += draw.InstanceCount;
                if (!visible_rows.empty()) {
                    std::ranges::fill(visible_rows.subspan(ranges[last].first + instance, draw.InstanceCount), 1U);
                }
                ++last;
            }
            auto const row = instance * block.command_count + (pair ? 0U : first);
            auto const consumed = (pair ? 2U : last - first) * draw.InstanceCount;
            if (remaining || row < next || row + consumed > block.first_row + block.row_count)
                throw std::runtime_error("Indirect draws overlap, are out of order or exceed their block.");
            next = row + consumed;
        }
    }
    return result;
}
} // namespace tajs::renderer
