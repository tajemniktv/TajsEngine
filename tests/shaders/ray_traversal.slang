import transport.ray_query;

// Test-only single-BLAS workload. The production triangle layout and geometry
// predicates stay fixed across traversal and lane ordering experiments.
struct Query
{
    float3 origin;
    float minimum;
    float3 direction;
    float maximum;
};

StructuredBuffer<Query> queries : register(t4);
StructuredBuffer<uint> parents : register(t5);
RWTexture2D<uint4> results : register(u0);
cbuffer Controls : register(b3)
{
    uint query_count;
};

static const uint invalid = 0xffffffffu;
static const uint leaf_flag = 0x80000000u;
static const uint short_stack = 1u;
static const uint stackless = 2u;
static const uint four_wide = 3u;
static const uint sorted = 4u;
groupshared uint keys[64];

struct Result
{
    uint triangle;
    float distance;
    float2 uv;
    uint overflows;
    uint visits;
    uint groups_of_four;
};

bool visit_leaf(RaySegment ray, RayBvhNode node, bool any_hit, inout Result result)
{
    const uint end = node.left_or_first + (node.right_or_count & ~leaf_flag);
    for (uint index = node.left_or_first; index < end; ++index)
    {
        const RayTriangleVertices vertices = ray_vertices(index, 0u);
        float distance;
        float2 uv;
        bool front;
        if (ray_triangle_geometry(ray, vertices, result.distance, false, false, distance, uv, front))
        {
            result.triangle = vertices.source_triangle;
            result.distance = distance;
            result.uv = uv;
            if (any_hit)
            {
                return true;
            }
        }
    }
    return false;
}

// Reconstruct the near-first child order on return from a subtree. Once the
// nearest distance shrinks enough to reject a child, it also rejects farther siblings.
uint ordered_pair(RaySegment ray, RayBvhNode node, float maximum, out RayWork first, out RayWork second)
{
    first.node = node.left_or_first;
    second.node = node.right_or_count;
    bool left = ray_intersects_bounds(ray, ray_blas_node(first.node, 0u), maximum, first.entry);
    bool right = ray_intersects_bounds(ray, ray_blas_node(second.node, 0u), maximum, second.entry);
    if (right && (!left || second.entry < first.entry))
    {
        RayWork tmp = first;
        first = second;
        second = tmp;
    }
    return uint(left) + uint(right);
}

bool walk_parents(RaySegment ray, uint root, bool any_hit, inout Result result)
{
    uint cursor = root;
    const uint stop = parents[root];
    uint previous = stop;
    [loop] while (cursor != stop)
    {
        const uint parent = parents[cursor];
        const RayBvhNode node = ray_blas_node(cursor, 0u);
        ++result.visits;
        uint next = parent;
        if ((node.right_or_count & leaf_flag) != 0u)
        {
            if (visit_leaf(ray, node, any_hit, result))
            {
                return true;
            }
        }
        else
        {
            RayWork first, second;
            uint count = ordered_pair(ray, node, result.distance, first, second);
            if (previous == parent && count != 0u)
            {
                next = first.node;
            }
            else if (count == 2u && previous == first.node)
            {
                next = second.node;
            }
        }
        previous = cursor;
        cursor = next;
    }
    return false;
}

void walk_short(RaySegment ray, RayWork root, bool any_hit, inout Result result)
{
    RayWork stack[2];
    stack[0] = root;
    uint pending = 1u;
    [loop] while (pending != 0u)
    {
        RayWork work = stack[--pending];
        if (work.entry > result.distance)
        {
            continue;
        }
        const RayBvhNode node = ray_blas_node(work.node, 0u);
        ++result.visits;
        if ((node.right_or_count & leaf_flag) != 0u)
        {
            if (visit_leaf(ray, node, any_hit, result))
            {
                return;
            }
            continue;
        }
        RayWork first, second;
        uint count = ordered_pair(ray, node, result.distance, first, second);
        if (pending + count > 2u)
        {
            ++result.overflows;
            if (walk_parents(ray, work.node, any_hit, result))
            {
                return;
            }
            continue;
        }
        if (count == 2u)
        {
            stack[pending++] = second;
        }
        if (count != 0u)
        {
            stack[pending++] = first;
        }
    }
}

void expand_child(RaySegment ray, RayWork child, float maximum, inout uint pending, inout RayWork stack[32])
{
    const RayBvhNode node = ray_blas_node(child.node, 0u);
    if ((node.right_or_count & leaf_flag) != 0u)
    {
        stack[pending++] = child;
    }
    else
    {
        ray_queue_children(ray, node, ray_blas_node(node.left_or_first, 0u), ray_blas_node(node.right_or_count, 0u),
                maximum, pending, stack);
    }
}

void walk_stack(RaySegment ray, RayWork root, bool wide, bool any_hit, inout Result result)
{
    RayWork stack[32];
    stack[0] = root;
    uint pending = 1u;
    [loop] while (pending != 0u)
    {
        RayWork work = stack[--pending];
        if (work.entry > result.distance)
        {
            continue;
        }
        const RayBvhNode node = ray_blas_node(work.node, 0u);
        ++result.visits;
        if ((node.right_or_count & leaf_flag) != 0u)
        {
            if (visit_leaf(ray, node, any_hit, result))
            {
                return;
            }
            continue;
        }
        if (wide && pending > 28u)
        {
            ++result.overflows;
            if (walk_parents(ray, work.node, any_hit, result))
            {
                return;
            }
            continue;
        }
        const uint base = pending;
        ray_queue_children(ray, node, ray_blas_node(node.left_or_first, 0u), ray_blas_node(node.right_or_count, 0u),
                result.distance, pending, stack);
        // Collapse two binary levels on demand without changing either atlas.
        if (wide && pending > base)
        {
            uint count = pending - base;
            RayWork a = stack[base];
            RayWork b = stack[base + count - 1u];
            pending = base;
            expand_child(ray, a, result.distance, pending, stack);
            if (count == 2u)
            {
                expand_child(ray, b, result.distance, pending, stack);
            }
            if (pending == base + 4u)
            {
                ++result.groups_of_four;
            }
        }
    }
}

// One group-local bitonic sort by direction octant with stable input order.
uint sorted_slot(uint slot, uint lane)
{
    uint key = invalid;
    if (slot < query_count)
    {
        float3 d = queries[slot].direction;
        uint octant = uint(d.x < 0) | (uint(d.y < 0) << 1u) | (uint(d.z < 0) << 2u);
        key = (octant << 6u) | lane;
    }
    keys[lane] = key;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint length = 2u; length <= 64u; length <<= 1u)
    {
        [unroll] for (uint step = length >> 1u; step != 0u; step >>= 1u)
        {
            uint other = lane ^ step;
            if (other > lane)
            {
                uint left = keys[lane];
                uint right = keys[other];
                if ((left > right) == ((lane & length) == 0u))
                {
                    keys[lane] = right;
                    keys[other] = left;
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
    return keys[lane] == invalid ? invalid : slot - lane + (keys[lane] & 63u);
}

Result trace_query(uint index, uint mode, bool any_hit)
{
    const Query query = queries[index];
    const RaySegment ray = ray_segment(query.origin, query.direction, query.minimum);
    Result result = {};
    result.triangle = invalid;
    result.distance = query.maximum;
    RayWork root;
    root.node = 0u;
    if (ray_intersects_bounds(ray, ray_blas_node(0u, 0u), query.maximum, root.entry))
    {
        if (mode == short_stack)
        {
            walk_short(ray, root, any_hit, result);
        }
        else if (mode == stackless)
        {
            walk_parents(ray, 0u, any_hit, result);
        }
        else
        {
            walk_stack(ray, root, mode == four_wide, any_hit, result);
        }
    }
    return result;
}

[numthreads(64, 1, 1)]
void ValidateRayTraversal(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    uint index = id.x;
    if (id.y == sorted)
    {
        index = sorted_slot(index, lane);
    }
    if (index >= query_count)
    {
        return;
    }
    const Result result = trace_query(index, id.y, id.z != 0u);
    const uint row = (id.y + 5u * id.z) * 2u;
    results[uint2(index, row)] = uint4(result.triangle, asuint(result.distance), asuint(result.uv));
    results[uint2(index, row + 1u)] = uint4(result.overflows, result.visits, result.groups_of_four, id.x);
}

// Each timed pipeline has a constant traversal and hit policy. Only the sorted
// variant uses group memory. Do not retain visit or overflow counters here.
void measure_query(uint slot, uint lane, uint mode, bool any_hit)
{
    uint index = slot;
    if (mode == sorted)
    {
        index = sorted_slot(slot, lane);
    }
    if (index >= query_count)
    {
        return;
    }
    const Result hit = trace_query(index, mode, any_hit);
    // The test BLAS has only 128 triangles. Use the high byte to verify the
    // producing lane after scatter, keeping one 16-byte result per ray.
    const uint tagged_id = (hit.triangle & 0x00ffffffu) | ((lane + 1u) << 24u);
    const uint offset = index + (mode + 5u * uint(any_hit)) * query_count;
    results[uint2(offset % 1024u, offset / 1024u)] = uint4(tagged_id, asuint(hit.distance), asuint(hit.uv));
}

[numthreads(64, 1, 1)]
void ValidateRayBinaryClosest(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    measure_query(id.x, lane, 0u, false);
}

[numthreads(64, 1, 1)]
void ValidateRayShortClosest(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    measure_query(id.x, lane, short_stack, false);
}

[numthreads(64, 1, 1)]
void ValidateRayStacklessClosest(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    measure_query(id.x, lane, stackless, false);
}

[numthreads(64, 1, 1)]
void ValidateRayWideClosest(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    measure_query(id.x, lane, four_wide, false);
}

[numthreads(64, 1, 1)]
void ValidateRaySortedClosest(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    measure_query(id.x, lane, sorted, false);
}

[numthreads(64, 1, 1)]
void ValidateRayBinaryShadow(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    measure_query(id.x, lane, 0u, true);
}

[numthreads(64, 1, 1)]
void ValidateRayShortShadow(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    measure_query(id.x, lane, short_stack, true);
}

[numthreads(64, 1, 1)]
void ValidateRayStacklessShadow(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    measure_query(id.x, lane, stackless, true);
}

[numthreads(64, 1, 1)]
void ValidateRayWideShadow(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    measure_query(id.x, lane, four_wide, true);
}

[numthreads(64, 1, 1)]
void ValidateRaySortedShadow(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    measure_query(id.x, lane, sorted, true);
}
