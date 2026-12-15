import transport.ray_query;

struct Query
{
    float3 origin;
    uint root;
};
StructuredBuffer<Query> queries : register(t4);
RWStructuredBuffer<uint4> hits : register(u0);

[numthreads(1, 1, 1)]
void ValidateGpuBvh(uint3 id : SV_DispatchThreadID)
{
    const Query query = queries[id.x];
    const RaySegment ray = ray_segment(query.origin, float3(0, 0, 1), 0.0);
    uint triangle = 0xffffffffu;
    float maximum = 100.0;
    float2 uv = 0.0;
    RayWork stack[32] = {};
    uint pending = 0;
    float entry;
    const RayBvhNode root = ray_blas_node(query.root, 0u);
    const bool compressed = (root.left_or_first & 0x80000000u) != 0u;
    uint2 groups[16] = {};
    if (ray_intersects_bounds(ray, root, maximum, entry))
    {
        if (compressed)
            groups[pending++] = uint2(root.left_or_first & 0x7fffffffu, 0u);
        else
            stack[pending++] = {query.root, entry};
    }
    [loop] while (pending != 0u)
    {
        RayBvhNode node;
        if (compressed)
        {
            uint2 group = groups[--pending];
            if (group.y == 0u)
                group.y = ray_compressed_mask(ray, group.x, 0u, maximum, 0u);
            if (group.y == 0u) continue;
            const uint slot = uint(firstbitlow(group.y));
            group.y &= group.y - 1u;
            if (group.y != 0u) groups[pending++] = group;
            node = ray_compressed_child(group.x, slot, 0u);
            if ((node.right_or_count & 0x80000000u) == 0u)
            {
                groups[pending++] = uint2(node.left_or_first, 0u);
                continue;
            }
        }
        else
        {
            const RayWork work = stack[--pending];
            if (work.entry > maximum) continue;
            node = ray_blas_node(work.node, 0u);
            if ((node.right_or_count & 0x80000000u) == 0u)
            {
                ray_queue_children(ray, node, ray_blas_node(node.left_or_first, 0u), ray_blas_node(node.right_or_count, 0u),
                        maximum, pending, stack);
                continue;
            }
        }
        for (uint i = 0; i < (node.right_or_count & 0x7fffffffu); ++i)
        {
            const RayTriangleVertices vertices = ray_vertices(node.left_or_first + i, 0u);
            float distance;
            float2 barycentrics;
            bool front;
            if (ray_triangle_geometry(ray, vertices, maximum, false, false, distance, barycentrics, front))
            {
                triangle = vertices.source_triangle;
                maximum = distance;
                uv = barycentrics;
            }
        }
    }
    hits[id.x] = uint4(triangle, asuint(maximum), asuint(uv));
}
