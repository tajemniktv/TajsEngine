import materials.pbr;

RWStructuredBuffer<float4> results : register(u0);

[shader("compute")]
[numthreads(64, 1, 1)]
void L3Axes(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= 972u) return;
    const float3 directions[9] = {
        float3(0, 0, 1), float3(.8, 0, .6), float3(-.8, 0, .6),
        float3(0, .8, .6), float3(0, -.8, .6),
        float3(.48, .64, .6), float3(-.48, -.64, .6),
        float3(.96, 0, .28), float3(-.96, 0, .28)
    };
    const uint axis = (id.x / 81u) % 4u;
    const uint retro = id.x / 324u;
    PbrSurface m = {};
    m.normal = m.coat_normal = float3(0, 0, 1);
    m.tangent = axis == 2u ? float3(0, 1, 0) :
                axis == 3u ? float3(.6, .8, 0) : float3(1, 0, 0);
    m.base_color = float3(.125, .5, .875);
    m.metallic = 1.0;
    m.ior = 1.5;
    m.roughness = .5;
    m.anisotropy = axis == 0u ? 0.0 : .75;
    m.retroreflection = retro == 0u ? 0.0 : retro == 1u ? .375 : 1.0;

    const float3 v = directions[(id.x / 9u) % 9u];
    const float3 l = directions[id.x % 9u];
    const PbrLobes lobes = pbr_evaluate_lobes(m, m.normal, v, l);
    results[id.x] = float4(lobes.metallic_reflection, pbr_base_reflection_pdf(m, v, l));
}
