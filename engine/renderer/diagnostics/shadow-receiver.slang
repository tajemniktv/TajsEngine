module shadow_receiver;

#ifndef TAJS_SHADOW_RECEIVER
#define TAJS_SHADOW_RECEIVER 0
#endif

// The first three words hold the immutable request. Visibility writes the
// primary shadow path. Lighting writes the actual receiver and attenuation,
// plus the path for a selected local light. No binding in ordinary variants.
#if TAJS_SHADOW_RECEIVER
RWByteAddressBuffer receiver_sample : register(u0, space3);
#endif

public struct ShadowEvidence
{
    public uint flags;
    public uint region;
    public float next_weight;
    public float map_value;
    public float ray_weight;
    public float3 origin;
    public float maximum;
    public float3 direction;
    public uint caster;
    public float4 comparison;
    public float3 bias;
    public float3 geometric;
    public float3 smooth_normal;
};

public bool select_shadow_receiver(float2 pixel, uint row, float3 world)
{
#if TAJS_SHADOW_RECEIVER
    if (all(uint2(pixel) == receiver_sample.Load2(0u)))
    {
        uint previous;
        receiver_sample.InterlockedAdd(12u, 1u, previous);
        if (previous == 0u)
        {
            receiver_sample.Store(16u, row);
            receiver_sample.Store3(20u, asuint(world));
            return true;
        }
    }
#endif
    return false;
}

public void record_receiver_visibility(bool selected, uint light, uint selection, float visibility)
{
#if TAJS_SHADOW_RECEIVER
    if (selected && (light == 0xffffffffu || light == receiver_sample.Load(8u)))
    {
        receiver_sample.Store2(32u, uint2(selection, asuint(visibility)));
    }
#endif
}

public void record_shadow_evidence(float2 pixel, uint light, ShadowEvidence evidence)
{
#if TAJS_SHADOW_RECEIVER
    if (all(uint3(uint2(pixel), light) == receiver_sample.Load3(0u)))
    {
        uint previous;
        receiver_sample.InterlockedAdd(40u, 1u, previous);
        if (previous == 0u)
        {
            receiver_sample.Store(44u, evidence.flags);
            receiver_sample.Store(48u, evidence.region);
            receiver_sample.Store3(52u, asuint(float3(evidence.next_weight, evidence.map_value, evidence.ray_weight)));
            receiver_sample.Store3(64u, asuint(evidence.origin));
            receiver_sample.Store(76u, asuint(evidence.maximum));
            receiver_sample.Store3(80u, asuint(evidence.direction));
            receiver_sample.Store(92u, evidence.caster);
            receiver_sample.Store4(96u, asuint(evidence.comparison));
            receiver_sample.Store3(112u, asuint(evidence.bias));
            receiver_sample.Store3(124u, asuint(evidence.geometric));
            receiver_sample.Store3(136u, asuint(evidence.smooth_normal));
        }
    }
#endif
}
