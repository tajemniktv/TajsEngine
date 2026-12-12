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
