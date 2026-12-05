struct Bounds
{
    float3 minimum;
    float3 maximum;
};

struct Batch
{
    uint first;
    uint count;
    uint index_count;
};

cbuffer Cull : register(b0)
{
    float4 planes[6];
    uint instance_stride;
};

ByteAddressBuffer instances : register(t0);
StructuredBuffer<Bounds> bounds : register(t1);
StructuredBuffer<Batch> batches : register(t2);
RWByteAddressBuffer visible_instances : register(u0);
RWByteAddressBuffer draw_arguments : register(u1);

groupshared uint visibility_bits[2];

bool camera_visible(Bounds box)
{
    [unroll]
    for (uint i = 0; i < 6; ++i)
    {
        float4 plane = planes[i];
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

void copy_instance(uint source, uint destination)
{
    uint source_bytes = source * instance_stride;
    uint destination_bytes = destination * instance_stride;
    uint offset = 0;
    for (; offset + 16 <= instance_stride; offset += 16)
    {
        visible_instances.Store4(destination_bytes + offset, instances.Load4(
                        source_bytes + offset));
    }
    for (; offset < instance_stride; offset += 4)
    {
        visible_instances.Store(destination_bytes + offset, instances.Load(source_bytes + offset));
    }
}

[numthreads(64, 1, 1)]
void CullInstances(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    Batch batch = batches[group.x];
    uint visible_count = 0;
    uint word = lane / 32;
    uint bit = 1u <<(lane % 32);
    // Each group owns one batch. Prefix counts preserve input order across waves and chunks.
    for (uint chunk = 0; chunk < batch.count; chunk += 64)
    {
        if (lane < 2)
        {
            visibility_bits[lane] = 0;
        }
        GroupMemoryBarrierWithGroupSync();

        uint offset = chunk + lane;
        uint source = batch.first + offset;
        bool visible = false;
        if (offset < batch.count)
        {
            visible = camera_visible(bounds[source]);
        }
        if (visible)
        {
            InterlockedOr(visibility_bits[word], bit);
        }
        GroupMemoryBarrierWithGroupSync();

        uint lower = visibility_bits[0];
        uint upper = visibility_bits[1];
        GroupMemoryBarrierWithGroupSync();
        if (visible)
        {
            uint prefix = word == 0 ? countbits(lower &(bit - 1)) : countbits(lower) + countbits(
                    upper &(bit - 1));
            copy_instance(source, batch.first + visible_count + prefix);
        }
        visible_count += countbits(lower) + countbits(upper);
    }
    if (lane == 0)
    {
        // The batch's bound index buffer starts at its own zero. Vertex rows use the batch's reserved range.
        uint address = group.x * 20u;
        draw_arguments.Store4(address, uint4(batch.index_count, visible_count, 0, 0));
        draw_arguments.Store(address + 16u, batch.first);
    }
}
