import materials.material_sampling;
import materials.material_layers;

struct SamplingProbe
{
    uint binding;
    uint operation; // 0 gradients, 1 base level, 2 normal, 3 mirrored, 4 half strength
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
    if (probe.operation >= 2u)
    {
        const LayerCoordinates coords = material_coordinates(float4(probe.uv, 0, 0), false,
            float4(probe.dx, 0, 0), float4(probe.dy, 0, 0), true);
        const float sign = probe.operation == 3u ? -1.0 : 1.0;
        const float scale = probe.operation == 4u ? 0.5 : 1.0;
        result[uint2(thread.x, 0)] = float4(material_normal_map(float3(0, 0, 1), float4(1, 0, 0, sign),
            probe.binding, scale, coords), 1.0);
        return;
    }
    result[uint2(thread.x, 0)] = probe.operation != 0u
        ? sample_material_texture_base_level(probe.binding, probe.uv)
        : sample_material_texture_grad(probe.binding, probe.uv, probe.dx, probe.dy);
}
