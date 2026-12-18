// MeshVertex records, target-major position deltas, per-vertex skin
// ranges and joint/weight pairs. Parameters hold two consecutive poses.
ByteAddressBuffer bind_pose : register(t0);
ByteAddressBuffer poses : register(t1);
RWByteAddressBuffer vertices : register(u0);
cbuffer MorphConstants : register(b0)
{
    uint count;
    uint targets;
    uint skinned;
    uint pose_stride;
};

float3 unit_or(float3 v, float3 fallback)
{
    float l = dot(v, v);
    return isfinite(l) && l > 1e-20 ? v / sqrt(l) : fallback;
}

struct AffineRows
{
    float4 x, y, z, t;
};

AffineRows blend(uint2 range, uint start, uint influence_base)
{
    AffineRows rows = (AffineRows)0;
    for (uint j = 0; j < range.y; ++j)
    {
        uint2 influence = bind_pose.Load2(influence_base + (range.x + j) * 8);
        uint offset = start + targets * 4 + influence.x * 64;
        float weight = asfloat(influence.y);
        rows.x += weight * asfloat(poses.Load4(offset));
        rows.y += weight * asfloat(poses.Load4(offset + 16));
        rows.z += weight * asfloat(poses.Load4(offset + 32));
        rows.t += weight * asfloat(poses.Load4(offset + 48));
    }
    return rows;
}

float3 transform_point(float3 p, AffineRows m)
{
    precise float4 q = p.z * m.z + m.t;
    q = p.y * m.y + q;
    q = p.x * m.x + q;
    return q.xyz / q.w;
}

float3 deform_vertex(uint3 id)
{
    uint address = id.x * 72;
    uint motion = count * 72 + id.x * 12;
    precise float3 current = asfloat(bind_pose.Load3(address));
    precise float3 previous = current;
    for (uint i = 0; i < targets; ++i)
    {
        float3 delta = asfloat(bind_pose.Load3(motion + i * count * 12));
        current += delta * asfloat(poses.Load(i * 4));
        previous += delta * asfloat(poses.Load(pose_stride + i * 4));
    }
    float3 n = asfloat(bind_pose.Load3(address + 12));
    float4 t = asfloat(bind_pose.Load4(address + 32));
    if (skinned != 0)
    {
        uint ranges = count * (72 + targets * 12);
        uint2 range = bind_pose.Load2(ranges + id.x * 8);
        uint influences = ranges + count * 8;
        AffineRows m = blend(range, 0, influences);
        current = transform_point(current, m);
        previous = transform_point(previous, blend(range, pose_stride, influences));
        // Match CPU cofactor transport even for rank-two transforms.
        float3 cx = cross(m.y.xyz, m.z.xyz);
        float3 cy = cross(m.z.xyz, m.x.xyz);
        float3 cz = cross(m.x.xyz, m.y.xyz);
        float handedness = dot(m.x.xyz, cx) < 0.0 ? -1.0 : 1.0;
        n = (n.x * cx + n.y * cy + n.z * cz) * handedness;
        t.xyz = t.x * m.x.xyz + t.y * m.y.xyz + t.z * m.z.xyz;
        t.w *= handedness;
    }
    n = unit_or(n, float3(0, 1, 0));
    float3 axis = abs(n.y) < .9 ? float3(0, 1, 0) : float3(1, 0, 0);
    t.xyz = unit_or(t.xyz - n * dot(n, t.xyz), unit_or(cross(axis, n), float3(1, 0, 0)));
    vertices.Store3(address, asuint(current));
    vertices.Store3(address + 12, asuint(n));
    vertices.Store2(address + 24, bind_pose.Load2(address + 24));
    vertices.Store4(address + 32, asuint(t));
    vertices.Store2(address + 48, bind_pose.Load2(address + 48));
    vertices.Store4(address + 56, bind_pose.Load4(address + 56));
    vertices.Store3(motion, asuint(previous));
    return current;
}

// A tail lane participates in every barrier with an empty interval.
groupshared float3 group_min[64];
groupshared float3 group_max[64];

void reduce_bounds(uint lane, float3 lo, float3 hi, uint slot)
{
    group_min[lane] = lo;
    group_max[lane] = hi;
    [unroll]
    for (uint stride = 32; stride != 0; stride >>= 1)
    {
        GroupMemoryBarrierWithGroupSync();
        if (lane < stride)
        {
            group_min[lane] = min(group_min[lane], group_min[lane + stride]);
            group_max[lane] = max(group_max[lane], group_max[lane + stride]);
        }
    }
    if (lane == 0)
    {
        uint address = count * 84 + slot * 24;
        vertices.Store3(address, asuint(group_min[0]));
        vertices.Store3(address + 12, asuint(group_max[0]));
    }
}

[numthreads(64, 1, 1)]
void MorphPositions(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex, uint3 group : SV_GroupID)
{
    float3 lo = asfloat(0x7f7fffffu);
    float3 hi = -lo;
    if (id.x < count)
    {
        lo = deform_vertex(id);
        hi = lo;
    }
    reduce_bounds(lane, lo, hi, count <= 64 ? 0 : group.x + 1);
}

[numthreads(64, 1, 1)]
void MorphBounds(uint lane : SV_GroupIndex)
{
    float3 lo = asfloat(0x7f7fffffu);
    float3 hi = -lo;
    for (uint group = lane; group < (count + 63) / 64; group += 64)
    {
        uint address = count * 84 + (group + 1) * 24;
        lo = min(lo, asfloat(vertices.Load3(address)));
        hi = max(hi, asfloat(vertices.Load3(address + 12)));
    }
    reduce_bounds(lane, lo, hi, 0);
}

// The selected instance shares local bounds with all other placements of this
// pose. The destination keeps the CPU publication's role and error fields.
cbuffer Placement : register(b1)
{
    float4 basis_x;
    float4 basis_y;
    float4 basis_z;
    float4 translation;
    uint destination_row;
};

[numthreads(1, 1, 1)]
void TransformMorphBounds()
{
    float3 lo = asfloat(bind_pose.Load3(0));
    float3 hi = asfloat(bind_pose.Load3(12));
    float3 center = lo * .5 + hi * .5;
    float3 half_size = hi * .5 - lo * .5;
    float3 extent = abs(basis_x.xyz) * half_size.x + abs(basis_y.xyz) * half_size.y + abs(basis_z.xyz) * half_size.z;
    float3 world = translation.xyz + center.z * basis_z.xyz + center.y * basis_y.xyz + center.x * basis_x.xyz;
    vertices.Store3(destination_row * 32, asuint(world - extent));
    vertices.Store3(destination_row * 32 + 12, asuint(world + extent));
}
