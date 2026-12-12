#ifndef TAJS_WAVE_CULLING
#define TAJS_WAVE_CULLING 0
#endif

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
    uint source_first;
    uint first_index;
};

cbuffer Cull : register(b0)
{
    float4 planes[6];
    uint instance_stride;
    uint frustum_enabled;
    uint occlusion_enabled;
    uint pyramid_mips;
    row_major float4x4 view_projection;
    uint2 viewport_size;
    uint2 pyramid_size;
};

ByteAddressBuffer instances : register(t0);
StructuredBuffer<Bounds> bounds : register(t1);
StructuredBuffer<Batch> batches : register(t2);
Texture2D<float> depth_pyramid : register(t3);
RWByteAddressBuffer visible_instances : register(u0);
RWByteAddressBuffer draw_arguments : register(u1);

groupshared uint visibility_bits[2];

bool camera_visible(Bounds box)
{
    if (frustum_enabled == 0u)
    {
        return true;
    }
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
    const uint2 first = uint2(clamp(floor(minimum) - 2.0, 0.0, float2(viewport_size - 1u)));
    const uint2 last = uint2(clamp(ceil(maximum) + 2.0, 0.0, float2(viewport_size - 1u)));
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
            visible = camera_visible(bounds[source]) && depth_visible(bounds[source]);
        }
#if TAJS_WAVE_CULLING
        // Reduce group-index masks, not wave-lane ballots: stable compaction
        // must not assume a particular lane count or lane-to-thread ordering.
        const uint lower_mask = WaveActiveBitOr(visible && word == 0u ? bit : 0u);
        const uint upper_mask = WaveActiveBitOr(visible && word == 1u ? bit : 0u);
        if (WaveIsFirstLane())
        {
            InterlockedOr(visibility_bits[0], lower_mask);
            InterlockedOr(visibility_bits[1], upper_mask);
        }
#else
        if (visible)
        {
            InterlockedOr(visibility_bits[word], bit);
        }
#endif
        GroupMemoryBarrierWithGroupSync();

        uint lower = visibility_bits[0];
        uint upper = visibility_bits[1];
        GroupMemoryBarrierWithGroupSync();
        if (visible)
        {
            uint prefix = word == 0 ? countbits(lower &(bit - 1)) : countbits(lower) + countbits(
                    upper &(bit - 1));
            copy_instance(batch.source_first + offset, batch.first + visible_count + prefix);
        }
        visible_count += countbits(lower) + countbits(upper);
    }
    if (lane == 0)
    {
        // Each command has its own range in the mesh and in the compacted stream.
        uint address = group.x * 20u;
        draw_arguments.Store4(address, uint4(batch.index_count, visible_count, batch.first_index, 0));
        draw_arguments.Store(address + 16u, batch.first);
    }
}
