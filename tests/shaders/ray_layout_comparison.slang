// Test-only, one BLAS. Same native triangle predicate and 48-byte position
// stream in every pipeline. The binary arm uses the engine's exact stack walk.
import transport.ray_query;

struct Query { float3 origin; float minimum; float3 direction; float maximum; };
StructuredBuffer<Query> queries : register(t4);
ByteAddressBuffer groups : register(t5);
StructuredBuffer<RayTriangleVertices> positions : register(t6);
RWTexture2D<uint4> output_hits : register(u0);
cbuffer Replay : register(b3) { uint rays; uint offset; uint shadow; uint cutout; };
static const uint miss = 0xffffffffu;
static const uint overflow = 0xfffffffeu;
static const uint leaf = 0x80000000u;

struct Hit { uint id; float distance; float2 uv; };

bool visit(RaySegment ray, uint index, inout Hit hit)
{
    const RayTriangleVertices v = positions[index];
    float distance;
    float2 uv;
    bool front;
    if (!ray_triangle_geometry(ray, v, hit.distance, false, false, distance, uv, front))
        return false;
    // The synthetic coverage rule in TajsGodot engine-tests/lab/tinybvh/benchmark.gd.
    if (cutout != 0u && v.source_triangle % 13u == 0u && uv.x + uv.y >= .6)
        return false;
    if (distance < hit.distance || v.source_triangle < hit.id)
    {
        hit.id = v.source_triangle;
        hit.distance = distance;
        hit.uv = uv;
    }
    return shadow != 0u;
}

void binary_walk(RaySegment ray, inout Hit hit)
{
    RayWork stack[32];
    stack[0] = {0u, ray.minimum};
    uint count = 1u;
    [loop] while (count != 0u)
    {
        const RayWork item = stack[--count];
        if (item.entry > hit.distance) continue;
        const RayBvhNode node = ray_blas_node(item.node, 0u);
        if ((node.right_or_count & leaf) != 0u)
        {
            [loop] for (uint j = 0; j < (node.right_or_count & ~leaf); ++j)
                if (visit(ray, node.left_or_first + j, hit)) return;
        }
        else
        {
            if (count > 30u) { hit.id = overflow; return; }
            ray_queue_children(ray, node, ray_blas_node(node.left_or_first, 0u), ray_blas_node(node.right_or_count, 0u),
                    hit.distance, count, stack);
        }
    }
}

uint4 bytes4(uint value) { return (value >> uint4(0u, 8u, 16u, 24u)) & 255u; }

// Each packet covers four siblings, as in ray_packet.
uint packet(RaySegment ray, uint4 header, uint3 lower, uint3 upper, float maximum,
        uint valid, uint first,
        inout float nearest, inout uint selected)
{
    const float3 scale = asfloat(bytes4(header.w).xyz << 23u);
    float4 entry = ray.minimum;
    float4 end = maximum;
    [unroll] for (uint axis = 0u; axis < 3u; ++axis)
    {
        precise float4 lo = asfloat(header[axis]) + float4(bytes4(lower[axis])) * scale[axis];
        precise float4 hi = asfloat(header[axis]) + float4(bytes4(upper[axis])) * scale[axis];
        const float origin = ray.origin[axis];
        if (ray.direction[axis] == 0.0)
            end = select(ray_parallel_outside(lo, hi, origin), -3.402823466e38, end);
        else
        {
            float4 low = lo - origin;
            float4 high = hi - origin;
            float4 a = select(low == 0.0, 0.0, low * ray.inverse_direction[axis]);
            float4 b = select(high == 0.0, 0.0, high * ray.inverse_direction[axis]);
            entry = max(entry, min(a,b));
            end = min(end, max(a,b));
        }
    }
    const uint4 slot = first + uint4(0,1,2,3);
    const bool4 accepted = ray_overlaps_slabs(entry, end) & (slot < valid);
    const uint4 mask = select(accepted, 1u << slot, 0u);
    const float4 d = select(accepted, entry, 3.402823466e38);
    const float t = min(min(d.x,d.y), min(d.z,d.w));
    const uint4 at_minimum = select(d == t, mask, 0u);
    const uint tied = at_minimum.x | at_minimum.y | at_minimum.z | at_minimum.w;
    if (tied != 0u && (t < nearest || selected == 8u))
    {
        selected = uint(firstbitlow(tied));
        nearest = t;
    }
    return mask.x | mask.y | mask.z | mask.w;
}

uint children(RaySegment ray, uint base, float maximum, out uint selected)
{
    uint4 header = groups.Load4(base);
    uint3 lo0, lo1, hi0, hi1;
    uint valid = header.w >> 24u;
    {
        const uint4 x = groups.Load4(base + 16u);
        const uint4 y = groups.Load4(base + 32u);
        const uint4 z = groups.Load4(base + 48u);
        lo0 = uint3(x.x, y.x, z.x); lo1 = uint3(x.y, y.y, z.y);
        hi0 = uint3(x.z, y.z, z.z); hi1 = uint3(x.w, y.w, z.w);
    }
    selected = 8u;
    float nearest = maximum;
    uint mask = packet(ray,header,lo0,hi0,maximum,valid,0u,nearest,selected);
    mask |= packet(ray,header,lo1,hi1,maximum,valid,4u,nearest,selected);
    return mask;
}

void near_walk(RaySegment ray, inout Hit hit)
{
    uint2 stack[16];
    stack[0] = 0u;
    uint count = 0u;
    uint base = 32u;
    [loop] for (;;)
    {
        uint slot;
        uint mask = children(ray, base, hit.distance, slot);
        [loop] for (;;)
        {
            if (mask == 0u)
            {
                if (count == 0u) return;
                const uint2 old = stack[--count];
                base = old.x;
                mask = old.y;
                slot = uint(firstbitlow(mask));
            }
            mask &= ~(1u << slot);
            if (mask != 0u)
            {
                if (count == 16u) { hit.id = overflow; return; }
                stack[count++] = uint2(base, mask);
            }
            uint first, length;
            {
                const uint child_link = groups.Load(base + 64u + slot * 4u);
                if ((child_link & leaf) == 0u) { base = child_link * 32u; break; }
                first = child_link & 0x1fffffffu;
                length = 1u + ((child_link >> 29u) & 3u);
            }
            [loop] for (uint j = 0; j < length; ++j)
                if (visit(ray, first + j, hit)) return;
            mask = 0u;
        }
    }
}

// An octant XOR reverses each signed axis of the spatially assigned slots.
uint octant_bits(uint mask, uint order)
{
    if ((order & 1u) != 0u) mask = ((mask & 0x55u) << 1u) | ((mask & 0xaau) >> 1u);
    if ((order & 2u) != 0u) mask = ((mask & 0x33u) << 2u) | ((mask & 0xccu) >> 2u);
    if ((order & 4u) != 0u) mask = ((mask & 0x0fu) << 4u) | (mask >> 4u);
    return mask;
}

void native_walk(RaySegment ray, bool ordered, bool batch, inout Hit hit)
{
    const uint order = ordered ? ((uint(ray.direction.x < 0) << 2u) |
            (uint(ray.direction.y < 0) << 1u) | uint(ray.direction.z < 0)) : 0u;
    uint2 stack[16];
    stack[0] = 0u;
    uint count = 0u;
    uint base = 32u;
    [loop] for (;;)
    {
        uint unused;
        uint mask = octant_bits(children(ray, base, hit.distance, unused), order);
        if (batch)
        {
            uint pending = mask;
            [loop] while (pending != 0u)
            {
                const uint bit = uint(firstbitlow(pending));
                pending &= pending - 1u;
                const uint child = groups.Load(base + 64u + 4u * (bit ^ order));
                if ((child & leaf) != 0u)
                {
                    mask &= ~(1u << bit);
                    const uint length = 1u + ((child >> 29u) & 3u);
                    [loop] for (uint j = 0; j < length; ++j)
                        if (visit(ray, (child & 0x1fffffffu) + j, hit)) return;
                }
            }
        }
        [loop] for (;;)
        {
            if (mask == 0u)
            {
                if (count == 0u) return;
                const uint2 old = stack[--count];
                base = old.x;
                mask = old.y;
            }
            const uint bit = uint(firstbitlow(mask));
            mask &= mask - 1u;
            const uint child = groups.Load(base + 64u + 4u * (bit ^ order));
            if (!batch && (child & leaf) != 0u)
            {
                const uint length = 1u + ((child >> 29u) & 3u);
                [loop] for (uint j = 0; j < length; ++j)
                    if (visit(ray, (child & 0x1fffffffu) + j, hit)) return;
                continue;
            }
            if (mask != 0u)
            {
                if (count == 16u) { hit.id = overflow; return; }
                stack[count++] = uint2(base, mask);
            }
            base = child * 32u;
            break;
        }
    }
}

void store_hit(uint index, Hit hit)
{
    const uint word = offset + index;
    output_hits[uint2(word % 1024u, word / 1024u)] = uint4(hit.id, asuint(hit.distance), asuint(hit.uv));
}

void replay(uint index, uint mode)
{
    if (index >= rays) return;
    const Query q = queries[index];
    const RaySegment ray = ray_segment(q.origin, q.direction, q.minimum);
    Hit hit = {miss, q.maximum, float2(0)};
    if (mode == 0u) binary_walk(ray, hit);
    else if (mode == 1u) near_walk(ray, hit);
    else native_walk(ray, mode != 5u && mode != 8u, mode == 5u || mode == 6u, hit);
    store_hit(index, hit);
}

[numthreads(64, 1, 1)] void ValidateLayoutBinary(uint3 id : SV_DispatchThreadID) { replay(id.x, 0u); }
[numthreads(64, 1, 1)] void ValidateLayoutNative(uint3 id : SV_DispatchThreadID) { replay(id.x, 1u); }

[numthreads(64, 1, 1)] void ValidateLayoutFixed(uint3 id : SV_DispatchThreadID) { replay(id.x, 8u); }
[numthreads(64, 1, 1)] void ValidateLayoutDirection(uint3 id : SV_DispatchThreadID) { replay(id.x, 4u); }
[numthreads(64, 1, 1)] void ValidateLayoutBatch(uint3 id : SV_DispatchThreadID) { replay(id.x, 5u); }
[numthreads(64, 1, 1)] void ValidateLayoutBoth(uint3 id : SV_DispatchThreadID) { replay(id.x, 6u); }

RWByteAddressBuffer queue_head : register(u1);

// Include reset and synchronization in the timing. Waves consume adjacent queries.
[numthreads(128, 1, 1)] void ValidateLayoutReset(uint3 id : SV_DispatchThreadID)
{
    queue_head.Store(id.x * 4u, 0u);
}

void persistent(uint mode)
{
    [loop] for (;;)
    {
        uint first = 0u;
        if (WaveIsFirstLane())
            queue_head.InterlockedAdd(0u, WaveGetLaneCount(), first);
        first = WaveReadLaneFirst(first);
        if (first >= rays) return;
        replay(first + WaveGetLaneIndex(), mode);
    }
}

[numthreads(64, 1, 1)] void ValidateLayoutQueue(uint3 id : SV_DispatchThreadID) { persistent(6u); }

// Remap each 64-lane group to an 8x8 tile of the 192x192 replay.
// For bounce rays these are tiles of the compacted stream, not screen pixels.
[numthreads(64, 1, 1)] void ValidateLayoutTile(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    const uint x = (group.x % 24u) * 8u + lane % 8u;
    const uint y = (group.x / 24u) * 8u + lane / 8u;
    replay(y * 192u + x, 6u);
}

// Fused local direction sorting. Charge histogram, scatter, synchronization
// and original-index output to the same interval as traversal.
groupshared uint histogram[8];
groupshared uint ordered[256];

[numthreads(256, 1, 1)] void ValidateLayoutBin(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    if (lane < 8u) histogram[lane] = 0u;
    const float3 d = queries[id.x].direction;
    const uint bin = (uint(d.x < 0) << 2u) | (uint(d.y < 0) << 1u) | uint(d.z < 0);
    GroupMemoryBarrierWithGroupSync();
    uint rank;
    InterlockedAdd(histogram[bin], 1u, rank);
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint i = 0u; i < 7u; ++i)
        rank += i < bin ? histogram[i] : 0u;
    ordered[rank] = id.x;
    GroupMemoryBarrierWithGroupSync();
    replay(ordered[lane], 6u);
}

// 128 private queues. An idle wave steals a packet from the next group.
// Monotonic cursors mean a single circuit suffices. No inter-group waiting.
[numthreads(64, 1, 1)] void ValidateLayoutSteal(uint3 group : SV_GroupID)
{
    const uint length = rays / 128u;
    [loop] for (uint step = 0u; step < 128u; ++step)
    {
        const uint victim = (group.x + step) % 128u;
        [loop] for (;;)
        {
            uint first = 0u;
            if (WaveIsFirstLane())
                queue_head.InterlockedAdd(victim * 4u, WaveGetLaneCount(), first);
            first = WaveReadLaneFirst(first);
            if (first >= length) break;
            const uint local = first + WaveGetLaneIndex();
            if (local < length) replay(victim * length + local, 6u);
        }
    }
}
