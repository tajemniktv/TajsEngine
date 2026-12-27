#ifndef TAJS_WAVE_CULLING
#define TAJS_WAVE_CULLING 0
#endif

struct Bounds
{
    float3 minimum;
    float3 maximum;
    uint casts_shadows;
    float shadow_error_m;
};

struct Command
{
    uint first;
    uint count;
    uint index_count;
    uint source_first;
    uint first_index;
    uint index_base;
    int vertex_base;
    uint parent;
    float refine_below_w;
};

struct Block
{
    uint first_command;
    uint command_count;
    uint first_row;
    uint row_count;
    uint first_argument;
    uint parent_bounds;
};

struct Volume
{
    float4 planes[6];
    float4 shadow_tolerance;
};

cbuffer Cull : register(b0)
{
    float4 planes[6];
    uint regular_blocks;
    uint frustum_enabled;
    uint occlusion_enabled;
    uint pyramid_mips;
    row_major float4x4 view_projection;
    uint2 viewport_size;
    uint predicate_offset;
    uint recovery;
    uint block_count;
    uint view_bytes;
    uint shadow_views;
    uint identity_draws;
    uint sparse_groups;
};

StructuredBuffer<Block> blocks : register(t0);
StructuredBuffer<Bounds> bounds : register(t1);
StructuredBuffer<Command> commands : register(t2);
Texture2D<float> depth_pyramid : register(t3);
StructuredBuffer<Volume> light_volumes : register(t4);
RWByteAddressBuffer draw_arguments : register(u0);

groupshared uint visibility_bits[2];

bool inside_volume(Bounds box, uint view)
{
    if (shadow_views != 0u ? (box.casts_shadows & 1u) == 0u : (box.casts_shadows & 2u) != 0u)
    {
        return false;
    }
    if (frustum_enabled == 0u)
    {
        return true;
    }
    [unroll]
    for (uint i = 0; i < 6; ++i)
    {
        float4 plane = planes[i];
        if (shadow_views != 0u)
        {
            plane = light_volumes[view].planes[i];
        }
        float4 support = float4(plane.x < 0 ? box.minimum.x : box.maximum.x,
                plane.y < 0 ? box.minimum.y : box.maximum.y,
                plane.z < 0 ? box.minimum.z : box.maximum.z, 1.0);
        float tolerance = 1e-6 * dot(abs(plane), abs(support));
        if (dot(plane, support) < -tolerance)
        {
            return false;
        }
    }
    return true;
}

bool depth_visible(Bounds box)
{
    if (occlusion_enabled == 0u)
    {
        return true;
    }
    float2 minimum = 1e30;
    float2 maximum = -1e30;
    float closest = 1.0;
    [unroll]
    for (uint corner = 0u; corner < 8u; ++corner)
    {
        const float3 world = float3((corner & 1u) != 0u ? box.maximum.x : box.minimum.x,
                (corner & 2u) != 0u ? box.maximum.y : box.minimum.y,
                (corner & 4u) != 0u ? box.maximum.z : box.minimum.z);
        const float4 clip = mul(float4(world, 1.0), view_projection);
        // Near-plane and eye-plane intersections require clipping the box. Keep
        // those candidates; a projected corner bound is not conservative there.
        if (!all(isfinite(clip)) || clip.w <= 1e-5 || clip.z <= 1e-5)
        {
            return true;
        }
        const float3 projected = clip.xyz / clip.w;
        const float2 pixel = (projected.xy * float2(0.5, -0.5) + 0.5) * float2(viewport_size);
        minimum = min(minimum, pixel);
        maximum = max(maximum, pixel);
        closest = min(closest, projected.z);
    }
    if (any(maximum < 0.0) || any(minimum >= float2(viewport_size)))
    {
        return true;
    }
    // Cover pixel-center/raster rounding and the entire AABB projection. Any
    // uncovered pixel has depth 1 and prevents rejection; no subpixel discard.
    // The guard covers at least three pixels on any axis of length >= 3,
    // so the old full-resolution level could never satisfy the 2x2 test.
    // Smaller viewports reduce to a single cell containing all pixels.
    const uint2 first = uint2(clamp(floor(minimum) - 2.0, 0.0, float2(viewport_size - 1u))) >> 1u;
    const uint2 last = uint2(clamp(ceil(maximum) + 2.0, 0.0, float2(viewport_size - 1u))) >> 1u;
    uint mip = 0u;
    while (mip + 1u < pyramid_mips && any((last >> mip) - (first >> mip) > 1u))
    {
        ++mip;
    }
    const uint2 a = first >> mip;
    const uint2 b = last >> mip;
    // All cells covering the footprint are included. Sampling its center alone
    // can miss a hole or a coarse-level boundary and is not conservative.
    const float farthest = max(max(depth_pyramid.Load(int3(a, mip)), depth_pyramid.Load(int3(b.x, a.y, mip))),
            max(depth_pyramid.Load(int3(a.x, b.y, mip)), depth_pyramid.Load(int3(b, mip))));
    return !isfinite(farthest) || closest <= farthest + 2e-5;
}

// Use group indices for the masks. Wave size and wave lane mapping must
// never change draw order or select a different winner at equal depth.
uint2 group_mask(bool present, uint lane)
{
    if (lane < 2u)
    {
        visibility_bits[lane] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    uint word = lane / 32u;
#if TAJS_WAVE_CULLING
    // Arithmetic masking keeps both reductions converged even on sparse
    // waves. Short-circuit predicates can split a wave op across branches.
    const uint mask = uint(present) << (lane % 32u);
    const uint lower = WaveActiveBitOr(mask * (1u - word));
    const uint upper = WaveActiveBitOr(mask * word);
    if (WaveIsFirstLane())
    {
        InterlockedOr(visibility_bits[0], lower);
        InterlockedOr(visibility_bits[1], upper);
    }
#else
    if (present)
    {
        InterlockedOr(visibility_bits[word], 1u << (lane % 32u));
    }
#endif
    GroupMemoryBarrierWithGroupSync();
    const uint2 result = uint2(visibility_bits[0], visibility_bits[1]);
    GroupMemoryBarrierWithGroupSync();
    return result;
}

uint prefix(uint2 bits, uint lane)
{
    const uint lower = (1u << (lane % 32u)) - 1u;
    return lane < 32u ? countbits(bits.x & lower) : countbits(bits.x) + countbits(bits.y & lower);
}

uint run_length(uint2 bits, uint lane)
{
    const uint word = lane < 32u ? bits.x : bits.y;
    const uint stops = ~word & (0xffffffffu << (lane % 32u));
    if (stops != 0u)
    {
        return uint(firstbitlow(stops)) - lane % 32u;
    }
    if (lane < 32u && bits.y != 0xffffffffu)
    {
        return 32u - lane + uint(firstbitlow(~bits.y));
    }
    return 64u - lane;
}

void emit_draw(uint base, Block block, uint draw, uint indices, uint instances, Command first, uint source)
{
    // Blocks reserve a common stride. Pack whole meshes as ordinary indexed
    // draws even when another block in the same camera uses primitive bases.
    const uint start = base + block_count * 8u + block.first_argument * (20u + 4u * identity_draws);
    const bool primitive_base = identity_draws != 0u && block.command_count > 1u;
    uint address = start + draw * (primitive_base ? 24u : 20u);
    if (primitive_base)
    {
        draw_arguments.Store(address, first.first_index / 3u);
        address += 4u;
    }
    draw_arguments.Store4(address, uint4(indices, instances, first.index_base + first.first_index, asuint(first.vertex_base)));
    draw_arguments.Store(address + 16u, source);
}

// Use current frustum planes even when the depth pyramid uses the previous view.
// Parent boxes contain descendants and thresholds increase up the tree, so
// testing the immediate parent is sufficient for an all-resident cut.
bool refines(Command cmd, uint instance, uint view)
{
    if (cmd.refine_below_w == 0.0 || (shadow_views == 0u && cmd.refine_below_w < 0.0))
        return false;
    const Bounds box = bounds[cmd.first + instance];
    if (shadow_views != 0u)
    {
        const float4 limit = light_volumes[view].shadow_tolerance;
        const float3 corner = lerp(box.maximum, box.minimum, step(float3(0.0), limit.xyz));
        const float tolerance = dot(limit, float4(corner, 1.0));
        if (any(limit.xyz != 0.0) && dot(light_volumes[view].planes[4], float4(corner, 1.0)) <= 0.0)
            return true;
        return !(box.shadow_error_m > 0.0 && box.shadow_error_m <= tolerance);
    }
    const float4 w = (planes[0] + planes[1]) * 0.5;
    const float3 nearest = lerp(box.maximum, box.minimum, step(float3(0.0), w.xyz));
    // Camera clip Z is the D3D near half-space, including orthographic
    // projections where W is constant. Keep the finest available surface
    // wherever a group intersects the near plane.
    const float4 near_plane = planes[4];
    const float3 closest = lerp(box.maximum, box.minimum, step(float3(0.0), near_plane.xyz));
    return dot(near_plane, float4(closest, 1.0)) <= 0.0 ||
            dot(w, float4(nearest, 1.0)) < cmd.refine_below_w;
}

bool selected_group(Command cmd, uint instance, uint view)
{
    if (refines(cmd, instance, view))
        return false;
    if (cmd.parent == 0xffffffffu)
        return true;
    // A missing child forces the nearest complete ancestor to replace
    // every sibling subtree, even if a deeper descendant could refine.
    if (sparse_groups != 0u && shadow_views == 0u)
    {
        uint ancestor = cmd.parent;
        while (ancestor != 0xffffffffu)
        {
            const Command parent = commands[ancestor];
            if (!refines(parent, instance, view))
                return false;
            ancestor = parent.parent;
        }
        return true;
    }
    return refines(commands[cmd.parent], instance, view);
}

// A newly admitted row can precede a predicted depth tie, so even one
// new bit requires ordered replay. Dropping rows needs no replay: the
// current pyramid proves those rows cannot win.
void require_replay()
{
    uint unused;
    draw_arguments.InterlockedOr(predicate_offset, 1u, unused);
}

void compare_prediction(Block block, uint work, uint chunk, uint count, uint2 bits, uint lane)
{
    if (predicate_offset == 0u || lane != 0u)
        return;

    // Blocks can be packed out of source order. Full chunks have disjoint
    // 64-row intervals, hence distinct start/64 indices. Reserve a separate
    // tail word per regular block for a partial chunk.
    const uint slot = chunk + 64u <= count
        ? regular_blocks + (block.first_argument + chunk) / 64u
        : work;
    const uint address = predicate_offset + 8u + slot * 8u;
    if (recovery == 0u)
        draw_arguments.Store2(address, bits);
    else if (any((bits & ~draw_arguments.Load2(address)) != 0u))
        require_replay();
}

bool visible(Bounds box, uint view)
{
    return inside_volume(box, view) && depth_visible(box);
}

// One lane computes the surviving membership for each 64-placement
// chunk. A block never contains more than 4096 placement rows.
groupshared uint2 spatial_masks[64];
// Only independent, camera-eligible placements can be accepted together.
bool fully_inside_camera(Bounds box)
{
    if ((box.casts_shadows & 8u) == 0u || shadow_views != 0u || occlusion_enabled != 0u || predicate_offset != 0u)
        return false;
    [unroll]
    for (uint i = 0u; i < 6u; ++i)
    {
        const float4 plane = planes[i];
        const float4 nearest = float4(lerp(box.maximum, box.minimum, step(float3(0.0), plane.xyz)), 1.0);
        if (dot(plane, nearest) <= 1e-6 * dot(abs(plane), abs(nearest)))
            return false;
    }
    return true;
}
groupshared uint group_result;
bool spatial_candidate(bool grouped, uint chunk, uint lane)
{
    if (!grouped) return true;
    return (spatial_masks[chunk / 64u][lane / 32u] & (1u << (lane % 32u))) != 0u;
}
[numthreads(64, 1, 1)]
void CullInstances(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    const uint work = group.x + group.z * 65535u;
    const uint base = group.y * view_bytes;
    if (predicate_offset != 0u && recovery == 0u && work == 0u && lane == 0u)
        draw_arguments.Store2(predicate_offset, uint2(0u, 0u));
    if (work >= regular_blocks)
    {
        // Singleton batches share a group and reference the source VB directly.
        const uint index = regular_blocks + (work - regular_blocks) * 64u + lane;
        if (index < block_count)
        {
            const Block block = blocks[index];
            const Command command = commands[block.first_command];
            // A single pinned range can still have a parent in another page.
            const bool pass = selected_group(command, 0u, group.y) && visible(bounds[command.first], group.y);
            if (pass)
            {
                emit_draw(base, block, 0u, command.index_count, 1u, command, command.source_first);
            }
            draw_arguments.Store(base + index * 4u, pass ? 1u : 0u);
            const uint address = base + (block_count + index) * 4u;
            if (predicate_offset != 0u && recovery != 0u && pass && draw_arguments.Load(address) != 0u)
                require_replay();
            draw_arguments.Store(address, pass ? 0u : 1u);
        }
        return;
    }

    const Block block = blocks[work];
    // One conservative test for the entire spatial range before any
    // per-instance decisions. All lanes take the same branch.
    bool grouped = false;
    if (block.row_count >= 128u && block.parent_bounds != 0xffffffffu)
    {
        if (lane == 0u)
        {
            const Bounds parent = bounds[block.parent_bounds];
            group_result = inside_volume(parent, group.y) ? 0u : 1u;
            if (fully_inside_camera(parent))
                group_result = 2u;
        }
        GroupMemoryBarrierWithGroupSync();
        if (group_result != 0u)
        {
            if (lane == 0u)
            {
                const bool accepted_block = group_result == 2u;
                if (accepted_block)
                {
                    const Command first = commands[block.first_command];
                    emit_draw(base, block, 0u, first.index_count, block.row_count, first, first.source_first + block.first_row);
                }
                draw_arguments.Store(base + work * 4u, accepted_block ? 1u : 0u);
                draw_arguments.Store(base + (block_count + work) * 4u, accepted_block ? 0u : block.row_count);
            }
            return;
        }
        grouped = (bounds[block.parent_bounds].casts_shadows & 4u) != 0u;
        if (grouped)
        {
            if (lane * 64u * block.command_count < block.row_count)
            {
                const uint address = block.parent_bounds + 1u + lane * 2u;
                Bounds left = bounds[address];
                Bounds right = bounds[address + 1u];
                const uint2 membership = uint2(left.casts_shadows, right.casts_shadows);
                left.casts_shadows = 1u;
                right.casts_shadows = 1u;
                spatial_masks[lane] = (inside_volume(left, group.y) ? membership : uint2(0u, 0u)) |
                    (inside_volume(right, group.y) ? ~membership : uint2(0u, 0u));
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
    uint draws = 0u;
    uint accepted = 0u;
    if (block.command_count == 0u)
    {
        // Independent, already ordered meshes in one geometry binding.
        // Compact visible rows without merging neighboring primitive domains.
        for (uint chunk = 0u; chunk < block.row_count; chunk += 64u)
        {
            const uint row = chunk + lane;
            const Command cmd = commands[block.first_command + min(row, block.row_count - 1u)];
            const bool pass = row < block.row_count && selected_group(cmd, 0u, group.y) && visible(bounds[cmd.first], group.y);
            const uint2 bits = group_mask(pass, lane);
            compare_prediction(block, work, chunk, block.row_count, bits, lane);
            if (pass)
                emit_draw(base, block, draws + prefix(bits, lane), cmd.index_count, 1u, cmd, cmd.source_first);
            draws += countbits(bits.x) + countbits(bits.y);
        }
        if (lane == 0u)
        {
            draw_arguments.Store(base + work * 4u, draws);
            draw_arguments.Store(base + (block_count + work) * 4u, block.row_count - draws);
        }
        return;
    }
    // A leaf and its sole replacement are mutually exclusive. Process one
    // placement per lane and merge adjacent winners of the same range.
    // Keep alternating winners and holes in original source order.
    bool pair = false;
    if (block.command_count == 2u)
        pair = commands[block.first_command].parent == block.first_command + 1u &&
               commands[block.first_command + 1u].parent == 0xffffffffu;
    if (pair)
    {
        const Command exact = commands[block.first_command];
        const Command coarse = commands[block.first_command + 1u];
        for (uint chunk = 0u; chunk < block.row_count / 2u; chunk += 64u)
        {
            const uint instance = block.first_row / 2u + chunk + lane;
            bool fine = false;
            bool pass = false;
            if (chunk + lane < block.row_count / 2u && spatial_candidate(grouped, chunk, lane))
            {
                fine = refines(coarse, instance, group.y);
                pass = visible(bounds[(fine ? exact.first : coarse.first) + instance], group.y);
            }
            const uint2 a = group_mask(pass && fine, lane);
            const uint2 b = group_mask(pass && !fine, lane);
            // The current frustum drives refinement identically in both
            // passes. Only visibility changes, so one bit per placement.
            compare_prediction(block, work, chunk, block.row_count / 2u, a | b, lane);
            const uint2 prior_a = uint2(a.x << 1u, (a.y << 1u) | (a.x >> 31u));
            const uint2 prior_b = uint2(b.x << 1u, (b.y << 1u) | (b.x >> 31u));
            const uint2 starts = (a & ~prior_a) | (b & ~prior_b);
            if ((starts[lane / 32u] & (1u << (lane % 32u))) != 0u)
            {
                const Command cmd = commands[block.first_command + uint(!fine)];
                emit_draw(base, block, draws + prefix(starts, lane), cmd.index_count,
                        run_length(fine ? a : b, lane), cmd, cmd.source_first + instance);
            }
            draws += countbits(starts.x) + countbits(starts.y);
            accepted += countbits(a.x | b.x) + countbits(a.y | b.y);
        }
        if (lane == 0u)
        {
            draw_arguments.Store(base + work * 4u, draws);
            draw_arguments.Store(base + (block_count + work) * 4u, block.row_count - accepted);
        }
        return;
    }
    uint dense_instances = 0u;
    for (uint chunk = 0u; chunk < block.row_count; chunk += 64u)
    {
        const uint row = block.first_row + chunk + lane;
        const uint cluster = row % block.command_count;
        const uint instance = row / block.command_count;
        const Command first = commands[block.first_command + cluster];
        bool pass = false;
        if (chunk + lane < block.row_count && spatial_candidate(grouped, chunk, lane))
        {
            pass = selected_group(first, instance, group.y) && visible(bounds[first.first + instance], group.y);
        }
        const uint2 bits = group_mask(pass, lane);
        compare_prediction(block, work, chunk, block.row_count, bits, lane);
        accepted += countbits(bits.x) + countbits(bits.y);
        const uint active = min(block.row_count - chunk, 64u);
        if (block.command_count == 1u && countbits(bits.x) + countbits(bits.y) == active)
        {
            // Consecutive fully visible instance chunks cost just one draw.
            dense_instances += active;
            if (chunk + active == block.row_count)
            {
                if (lane == 0u)
                {
                    emit_draw(base, block, draws, first.index_count, dense_instances, first,
                            first.source_first + block.first_row + chunk + active - dense_instances);
                }
                ++draws;
            }
            continue;
        }
        if (dense_instances != 0u)
        {
            if (lane == 0u)
            {
                emit_draw(base, block, draws, first.index_count, dense_instances, first,
                        first.source_first + block.first_row + chunk - dense_instances);
            }
            ++draws;
            dense_instances = 0u;
        }
        const uint2 previous = uint2(bits.x << 1u, (bits.y << 1u) | (bits.x >> 31u));
        uint2 starts = bits & ~previous;
        const uint bit = 1u << (lane % 32u);
        if (block.command_count > 1u)
        {
            // Never merge index ranges belonging to different instances.
            starts = group_mask(pass && (cluster == 0u || (previous[lane / 32u] & bit) == 0u), lane);
        }
        if ((starts[lane / 32u] & bit) != 0u)
        {
            const uint run = run_length(bits, lane);
            const uint draw = draws + prefix(starts, lane);
            uint indices = first.index_count;
            if (block.command_count > 1u)
            {
                const uint last_cluster = cluster + min(run, block.command_count - cluster) - 1u;
                const Command last = commands[block.first_command + last_cluster];
                indices = last.first_index + last.index_count - first.first_index;
            }
            emit_draw(base, block, draw, indices, block.command_count == 1u ? run : 1u, first,
                    first.source_first + instance);
        }
        draws += countbits(starts.x) + countbits(starts.y);
    }
    if (lane == 0u)
    {
        draw_arguments.Store(base + work * 4u, draws);
        draw_arguments.Store(base + (block_count + work) * 4u, block.row_count - accepted);
    }
}
