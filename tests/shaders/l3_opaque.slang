import materials.pbr;

RWStructuredBuffer<float4> results : register(u0);

[shader("compute")]
[numthreads(64, 1, 1)]
void L3Opaque(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= 800u)
        return;
    const float3 directions[5] = {
        float3(0, 0, 1), float3(.6, 0, .8), float3(0, -.8, .6),
        float3(-.96, 0, .28), float3(0, 0, -1)
    };
    const uint pair = id.x / 4u;
    const uint preset = pair / 25u;
    PbrSurface material = {};
    material.normal = material.coat_normal = float3(0, 0, 1);
    material.base_color = float3(.125, .5, .875);
    material.roughness = preset == 6u ? 0.0 : preset == 7u ? 0.045 : preset == 3u ? 1.0 : .5;
    material.ior = preset == 0u ? 1.0 : preset == 4u ? 2.0 : 1.5;
    material.specular_factor = preset == 4u ? .75 : 1;
    material.specular_color = preset == 4u ? float3(.25, 1, .5) : float3(1);
    material.metallic = preset == 2u ? 1 : preset == 3u ? .375 : 0;
    material.unlit = preset == 5u;
    const PbrLobes lobes = pbr_evaluate_lobes(material, material.normal,
        directions[(pair / 5u) % 5u], directions[pair % 5u]);
    const uint lobe = id.x % 4u;
    const float3 value = lobe == 0u ? lobes.diffuse :
        lobe == 1u ? lobes.dielectric_reflection :
        lobe == 2u ? lobes.metallic_reflection : lobes.layers;
    results[id.x] = float4(value, 1);
}
