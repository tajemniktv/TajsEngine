import transport.ray_query;

struct MeshBuild
{
    float3 minimum;
    uint first;
    float3 maximum;
    uint count;
    uint root;
};

StructuredBuffer<MeshBuild> meshes : register(t4);
ByteAddressBuffer positions : register(t5);
StructuredBuffer<RayBvhNode> previous_nodes : register(t6);
RWStructuredBuffer<RayBvhNode> output_nodes : register(u0);

cbuffer Controls : register(b0, space4)
{
    uint triangle_stride;
    uint refit;
    uint first_job;
    uint merge_trees;
};

// A group handles a contiguous chunk of triangles or a range of child
// jobs from an earlier dispatch. No group waits for a peer to finish.
groupshared uint slots[1024];
groupshared float3 lower_bounds[1024];
groupshared float3 upper_bounds[1024];

RayBvhNode leaf_bounds(uint first, uint count)
{
    RayBvhNode node;
    node.left_or_first = first;
    node.right_or_count = 0x80000000u | count;
    node.minimum = asfloat(positions.Load3(first * triangle_stride));
    node.maximum = node.minimum;
    for (uint i = 0; i < count; ++i)
    {
        const uint base = (first + i) * triangle_stride;
        const float3 a = asfloat(positions.Load3(base));
        const float3 b = asfloat(positions.Load3(base + 16u));
        const float3 c = asfloat(positions.Load3(base + 32u));
        node.minimum = min(node.minimum, min(a, min(b, c)));
        node.maximum = max(node.maximum, max(a, max(b, c)));
    }
    return node;
}

uint spread_bits(uint value)
{
    value = (value | (value << 8u)) & 0x0000f00fu;
    value = (value | (value << 4u)) & 0x000c30c3u;
    return (value | (value << 2u)) & 0x00049249u;
}

uint leaf_key(MeshBuild mesh, uint leaf)
{
    const RayBvhNode node = leaf_bounds(mesh.first + 4u * leaf, min(4u, mesh.count - 4u * leaf));
    // Half extents avoid overflow across the full finite float range. A
    // collapsed axis contributes zero. The low ten bits break all ties.
    const float3 lo = 0.5 * mesh.minimum;
    const float3 extent = max(0.5 * mesh.maximum - lo, float3(1.e-30));
    const float3 center = 0.25 * node.minimum + 0.25 * node.maximum;
    const uint3 q = uint3(127.0 * saturate((center - lo) / extent));
    const uint code = spread_bits(q.x) | (spread_bits(q.y) << 1u) | (spread_bits(q.z) << 2u);
    return (code << 10u) | leaf;
}

void sort_leaves(MeshBuild mesh, uint lane, uint leaves)
{
    uint size = 1u;
    while (size < leaves)
    {
        size <<= 1u;
    }
    for (uint i = lane; i < size; i += 256u)
    {
        uint key = 0xffffffffu;
        if (i < leaves)
        {
            key = leaf_key(mesh, i);
        }
        slots[i] = key;
    }
    GroupMemoryBarrierWithGroupSync();
    [loop] for (uint length = 2u; length <= size; length <<= 1u)
    {
        [loop] for (uint step = length >> 1u; step != 0u; step >>= 1u)
        {
            for (uint i = lane; i < size; i += 256u)
            {
                const uint other = i ^ step;
                if (other > i)
                {
                    const uint left = slots[i];
                    const uint right = slots[other];
                    if ((left > right) == ((i & length) == 0u))
                    {
                        slots[i] = right;
                        slots[other] = left;
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
}

[numthreads(256, 1, 1)]
void BuildGpuBvh(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    const MeshBuild mesh = meshes[first_job + group.x];
    const uint leaves = merge_trees != 0u ? mesh.count : (mesh.count + 3u) / 4u;
    if (merge_trees == 0u && refit == 0u)
    {
        sort_leaves(mesh, lane, leaves);
    }

    // Leaf addresses and all children are absolute. Keep the prior leaf
    // permutation on refit even when the spatial ordering changes.
    for (uint i = lane; i < leaves; i += 256u)
    {
        if (merge_trees != 0u)
        {
            const uint child = meshes[mesh.first + i].root;
            const RayBvhNode node = output_nodes[child];
            slots[i] = child;
            lower_bounds[i] = node.minimum;
            upper_bounds[i] = node.maximum;
            continue;
        }
        const uint index = mesh.root + leaves - 1u + i;
        uint first;
        if (refit != 0u)
        {
            first = previous_nodes[index].left_or_first;
        }
        else
        {
            first = mesh.first + 4u * (slots[i] & 1023u);
        }
        const RayBvhNode leaf = leaf_bounds(first, min(4u, mesh.first + mesh.count - first));
        output_nodes[index] = leaf;
        slots[i] = index;
        lower_bounds[i] = leaf.minimum;
        upper_bounds[i] = leaf.maximum;
    }
    GroupMemoryBarrierWithGroupSync();

    // Reduce adjacent Morton ranges into a balanced binary tree, promoting
    // an unpaired tail unchanged. Each level occupies the preceding run of
    // node addresses. A group contributes at most ten levels.
    uint active = leaves;
    [loop] for (uint step = 1u; step < leaves; step <<= 1u)
    {
        const uint remaining = (active + 1u) / 2u;
        for (uint pair = lane; pair < active / 2u; pair += 256u)
        {
            const uint left = pair * 2u * step;
            const uint right = left + step;
            const uint index = mesh.root + remaining - 1u + pair;
            RayBvhNode node;
            node.minimum = min(lower_bounds[left], lower_bounds[right]);
            node.maximum = max(upper_bounds[left], upper_bounds[right]);
            node.left_or_first = slots[left];
            node.right_or_count = slots[right];
            output_nodes[index] = node;
            slots[left] = index;
            lower_bounds[left] = node.minimum;
            upper_bounds[left] = node.maximum;
        }
        active = remaining;
        GroupMemoryBarrierWithGroupSync();
    }
}

struct PartitionJob
{
    uint first;
    uint count;
    uint root;
    uint base;
    uint root_split;
};
StructuredBuffer<PartitionJob> partition_jobs : register(t7);
StructuredBuffer<uint> partition_words : register(t8);
groupshared uint other_end[256];

// Each lane owns a contiguous leaf or a finished subtree. A split depth
// describes the common ancestor across the boundary immediately to its
// right. At each depth sibling ranges are disjoint, including their ends.
[numthreads(256, 1, 1)]
void BuildPartitionedBvh(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    const PartitionJob job = partition_jobs[first_job + group.x];
    uint word = 0u;
    if (lane < job.count)
    {
        word = partition_words[job.first + lane];
        const uint index = job.count == 1u ? job.root : job.base + lane;
        RayBvhNode node;
        if ((word & 0x80000000u) != 0u)
        {
            node = output_nodes[index];
        }
        else
        {
            uint first = (word >> 2u) & 0x03ffffffu;
            uint count = (word & 3u) + 1u;
            if (refit != 0u)
            {
                const RayBvhNode prior = previous_nodes[index];
                first = prior.left_or_first;
                count = prior.right_or_count & 0x7fffffffu;
            }
            node = leaf_bounds(first, count);
            output_nodes[index] = node;
        }
        other_end[lane] = lane;
        slots[lane] = index;
        lower_bounds[lane] = node.minimum;
        upper_bounds[lane] = node.maximum;
    }

    [loop] for (uint level = 8u; level != 0u; --level)
    {
        GroupMemoryBarrierWithGroupSync();
        if (lane + 1u < job.count && ((word >> 28u) & 7u) == level - 1u)
        {
            const uint left = other_end[lane];
            const uint right = lane + 1u;
            const uint last = other_end[right];
            const uint index = level == 1u ? job.root :
                    job.base + job.count + lane - uint(lane > job.root_split);
            RayBvhNode parent;
            parent.minimum = min(lower_bounds[left], lower_bounds[right]);
            parent.maximum = max(upper_bounds[left], upper_bounds[right]);
            parent.left_or_first = slots[left];
            parent.right_or_count = slots[right];
            output_nodes[index] = parent;
            slots[left] = index;
            lower_bounds[left] = parent.minimum;
            upper_bounds[left] = parent.maximum;
            other_end[left] = last;
            other_end[last] = left;
        }
    }
}

// Immutable job words followed by absolute leaf references or child job indices.
// u1 retains exact maxima until parent reduction. The unquantized minima are
// already stored as the origin of each group in u0.
RWStructuredBuffer<float3> group_maxima : register(u1);

uint4 compressed_job(uint index)
{
    const uint offset = index * 4u;
    return uint4(partition_words[offset], partition_words[offset + 1u],
                 partition_words[offset + 2u], partition_words[offset + 3u]);
}

uint3 compressed_scale(float3 origin, float3 high)
{
    // One byte multiplied by a normal power of two is exact. Recheck the
    // envelope with traversal precision, including near-total cancellation.
    const uint3 exponent = max(asuint(abs(high - origin)) >> 23u, 8u) - 7u;
    precise float3 decoded = origin + 255.0 * asfloat(exponent << 23u);
    return exponent + select(decoded < high, 1u, 0u);
}

uint3 compressed_code(float3 value, float3 origin, uint3 exponent, bool upper)
{
    const float3 scale = asfloat(exponent << 23u);
    uint3 code = uint3(clamp((value - origin) / scale, 0.0, 255.0));
    precise float3 decoded = origin + float3(code) * scale;
    if (upper)
        code = min(255u, code + select(decoded < value, 1u, 0u));
    else
        code = max(1u, code + select(decoded > value, 0u, 1u)) - 1u;
    // A conservative endpoint is always legal, even if a rounded estimate
    // missed by more than one. The final compare mirrors ray_packet().
    precise float3 corrected = origin + float3(code) * scale;
    return upper ? select(corrected < value, 255u, code) : select(corrected > value, 0u, code);
}

groupshared uint3 group_lower[64];
groupshared uint3 group_upper[64];

// A compact group spans five 16-byte blocks. Adjacent groups can share a
// 32-byte node slot, so use a separate UAV stride to avoid overlapping writes.
RWStructuredBuffer<uint4> compact_nodes : register(u2);

void write_node(uint index, RayBvhNode node, bool compact)
{
    if (compact)
    {
        compact_nodes[index * 2u] = uint4(asuint(node.minimum), node.left_or_first);
        compact_nodes[index * 2u + 1u] = uint4(asuint(node.maximum), node.right_or_count);
    }
    else
        output_nodes[index] = node;
}

// The immutable plan already orders siblings and triangle spans spatially.
// Inner links use rank within the inner mask. Leaf links select one to three
// adjacent bits in the 24-bit triangle mask relative to the first leaf.
void write_compact(uint4 job, uint lane, float3 low, uint3 exponent, uint3 low0, uint3 low1, uint3 high0, uint3 high1)
{
    uint inner = 0u;
    uint4 links = 0u;
    uint triangles = 0u;
    [unroll] for (uint slot = 0u; slot < 8u; ++slot)
    {
        if (slot < job.w)
        {
            const uint reference = slots[lane + slot];
            uint code;
            if ((reference & 0x80000000u) != 0u)
            {
                if (triangles == 0u)
                    links.y = reference & 0x1fffffffu;
                const uint count = 1u + ((reference >> 29u) & 3u);
                code = (((1u << count) - 1u) << 5u) | triangles;
                triangles += count;
            }
            else
            {
                if (inner == 0u)
                    links.x = reference;
                inner |= 1u << slot;
                code = 56u + slot;
            }
            links[2u + slot / 4u] |= code << (8u * (slot % 4u));
        }
    }
    const uint header = exponent.x | (exponent.y << 8u) | (exponent.z << 16u) | (inner << 24u);
    compact_nodes[job.y] = uint4(asuint(low), header);
    compact_nodes[job.y + 1u] = links;
    compact_nodes[job.y + 2u] = uint4(low0.x, low1.x, low0.y, low1.y);
    compact_nodes[job.y + 3u] = uint4(low0.z, low1.z, high0.x, high1.x);
    compact_nodes[job.y + 4u] = uint4(high0.y, high1.y, high0.z, high1.z);
}

void build_groups(uint3 group, uint lane, bool compact)
{
    // Eight independent groups per wave-sized batch. Lanes beyond a partial
    // batch join both barriers but must neither read nor write another job.
    const uint job_index = first_job + group.x * 8u + lane / 8u;
    const uint slot = lane & 7u;
    const uint first_lane = lane - slot;
    const uint child_base = refit;
    const uint job_end = merge_trees;
    uint4 job = 0u;
    RayBvhNode child = {};
    uint reference = 0u;
    if (job_index < job_end)
    {
        job = compressed_job(job_index);
        if (slot < job.w)
        {
            reference = partition_words[child_base + job.z + slot];
            if ((reference & 0x80000000u) != 0u)
            {
                child = leaf_bounds(reference & 0x1fffffffu, ((reference >> 29u) & 3u) + 1u);
            }
            else
            {
                const uint address = compressed_job(reference).y;
                child.minimum = compact ? asfloat(compact_nodes[address].xyz) : output_nodes[address].minimum;
                child.maximum = group_maxima[reference];
                reference = address;
            }
        }
    }
    slots[lane] = reference;
    lower_bounds[lane] = child.minimum;
    upper_bounds[lane] = child.maximum;
    GroupMemoryBarrierWithGroupSync();

    float3 low = lower_bounds[first_lane];
    float3 high = upper_bounds[first_lane];
    [unroll] for (uint i = 1u; i < 8u; ++i)
    {
        if (i < job.w)
        {
            low = min(low, lower_bounds[first_lane + i]);
            high = max(high, upper_bounds[first_lane + i]);
        }
    }
    const uint3 exponent = compressed_scale(low, high);
    group_lower[lane] = slot < job.w ? compressed_code(child.minimum, low, exponent, false) : uint3(0u);
    group_upper[lane] = slot < job.w ? compressed_code(child.maximum, low, exponent, true) : uint3(0u);
    GroupMemoryBarrierWithGroupSync();

    if (slot != 0u || job_index >= job_end) return;
    if (job.w == 1u)
    {
        write_node(job.x, child, compact);
        return;
    }
    group_maxima[job_index] = high;
    if (job.x != 0x80000000u)
    {
        RayBvhNode root;
        root.minimum = low;
        root.maximum = high;
        root.left_or_first = job.y | 0x80000000u;
        root.right_or_count = compact ? 80u : 8u;
        write_node(job.x, root, compact);
    }

    // Match spatial_slots in the CPU encoder. Only lane zero of this
    // group writes these eight slots, after the last group barrier.
    uint permutation[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    uint remaining = (1u << job.w) - 1u;
    [loop] for (uint dst = 0u; dst < (compact ? 0u : job.w); ++dst)
    {
        int best = 2000;
        uint winner = 0u;
        [loop] for (uint bits = remaining; bits != 0u; bits &= bits - 1u)
        {
            const uint i = uint(firstbitlow(bits));
            const int3 center = int3(group_lower[lane + i] + group_upper[lane + i]);
            const int score = ((dst & 4u) != 0u ? -center.x : center.x)
                    + ((dst & 2u) != 0u ? -center.y : center.y)
                    + ((dst & 1u) != 0u ? -center.z : center.z);
            if (score < best)
            {
                best = score;
                winner = i;
            }
        }
        remaining &= ~(1u << winner);
        // Keep source cells intact until all winners have been selected.
        permutation[dst] = winner;
    }
    uint3 low0 = 0u, low1 = 0u, high0 = 0u, high1 = 0u;
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        low0 |= group_lower[lane + permutation[i]] << (8u * i);
        low1 |= group_lower[lane + permutation[i + 4u]] << (8u * i);
        high0 |= group_upper[lane + permutation[i]] << (8u * i);
        high1 |= group_upper[lane + permutation[i + 4u]] << (8u * i);
    }
    if (compact)
    {
        write_compact(job, lane, low, exponent, low0, low1, high0, high1);
        return;
    }
    RayBvhNode a, b, links;
    a.minimum = low;
    a.left_or_first = exponent.x | (exponent.y << 8u) | (exponent.z << 16u) | (job.w << 24u);
    a.maximum = asfloat(uint3(low0.x, low1.x, high0.x));
    a.right_or_count = high1.x;
    b.minimum = asfloat(uint3(low0.y, low1.y, high0.y));
    b.left_or_first = high1.y;
    b.maximum = asfloat(uint3(low0.z, low1.z, high0.z));
    b.right_or_count = high1.z;
    links.minimum = asfloat(uint3(slots[lane + permutation[0u]], slots[lane + permutation[1u]], slots[lane + permutation[2u]]));
    links.left_or_first = slots[lane + permutation[3u]];
    links.maximum = asfloat(uint3(slots[lane + permutation[4u]], slots[lane + permutation[5u]], slots[lane + permutation[6u]]));
    links.right_or_count = slots[lane + permutation[7u]];
    output_nodes[job.y] = a;
    output_nodes[job.y + 1u] = b;
    output_nodes[job.y + 2u] = links;
}

[numthreads(64, 1, 1)]
void BuildCompressedBvh(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    build_groups(group, lane, false);
}

[numthreads(64, 1, 1)]
void BuildCompactBvh(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    build_groups(group, lane, true);
}
