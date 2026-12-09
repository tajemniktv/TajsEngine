import materials.material_sampling;

struct SamplingProbe
{
    uint binding;
    uint base_level;
    float2 uv;
    float2 dx;
    float2 dy;
};

StructuredBuffer<SamplingProbe> probes : register(t0, space2);
RWTexture2D<float4> result : register(u0);
cbuffer ProbeCount : register(b1) { uint probe_count; };

[shader("compute")]
[numthreads(64, 1, 1)]
void TextureSampling(uint3 thread : SV_DispatchThreadID)
{
    if (thread.x >= probe_count) { return; }
    const SamplingProbe probe = probes[thread.x];
    result[uint2(thread.x, 0)] = probe.base_level != 0u
        ? sample_material_texture_base_level(probe.binding, probe.uv)
        : sample_material_texture_grad(probe.binding, probe.uv, probe.dx, probe.dy);
}
