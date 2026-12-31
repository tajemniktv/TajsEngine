import materials.material_sampling;
import materials.material_layers;
import materials.bump_map;

struct SamplingProbe
{
    uint binding;
    uint operation; // 0 gradients, 1 base level, 2 normal, 3 mirrored, 4 half strength, 5 traced normal, 6 decoded length, 7 bump, 8 coverage alpha, 9 occlusion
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
        if (probe.operation == 8u)
        {
            result[uint2(thread.x, 0)] = sample_alpha(probe.binding, probe.uv);
            return;
        }
        if (probe.operation == 7u)
        {
            // One unit of U spans four metres. V spans two metres.
            float3 dx = float3(4.0 * probe.dx.x, 2.0 * probe.dx.y, 0);
            float3 dy = float3(4.0 * probe.dy.x, 2.0 * probe.dy.y, 0);
            float3 n = material_bump_normal(probe.binding, 1.0, probe.uv, float3(0, 0, 1),
                dx, dy, float3(0), float3(0), probe.dx, probe.dy);
            result[uint2(thread.x, 0)] = float4(n, 1);
            return;
        }
        if (probe.operation == 6u)
        {
            const float3 texel = sample_material_texture_base_level(probe.binding, probe.uv).xyz;
            const float3 value = decode_material_normal(probe.binding, texel);
            result[uint2(thread.x, 0)] = float4(value, length(value));
            return;
        }
        const LayerCoordinates coords = material_coordinates(float4(probe.uv, 0, 0), probe.operation == 5u,
            float4(probe.dx, 0, 0), float4(probe.dy, 0, 0), true);
        if (probe.operation == 9u)
        {
            result[uint2(thread.x, 0)] = material_occlusion(1.0, probe.binding, coords);
            return;
        }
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
