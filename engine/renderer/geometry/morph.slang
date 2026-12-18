// MeshVertex is 72 bytes. The immutable input appends one float3 delta
// per vertex. The output appends tightly packed previous positions.
ByteAddressBuffer bind_pose : register(t0);
RWByteAddressBuffer vertices : register(u0);
cbuffer MorphConstants : register(b0)
{
    uint count;
    float weight;
    float previous_weight;
};

[numthreads(64, 1, 1)]
void MorphPositions(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= count)
        return;
    uint address = id.x * 72;
    uint motion = count * 72 + id.x * 12;
    float3 base = asfloat(bind_pose.Load3(address));
    float3 delta = asfloat(bind_pose.Load3(motion));
    precise float3 current = base + delta * weight;
    precise float3 previous = base + delta * previous_weight;
    vertices.Store3(address, asuint(current));
    [unroll]
    for (uint i = 12; i < 72; i += 12)
        vertices.Store3(address + i, bind_pose.Load3(address + i));
    vertices.Store3(motion, asuint(previous));
}
