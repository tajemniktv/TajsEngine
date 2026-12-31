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

// Exercise the frame decision independently of textures and packed guides.
// Two adjacent records keep the chosen frame fixed while exchanging V and L.
[shader("compute")]
[numthreads(64, 1, 1)]
void L3MappedHorizon(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= 192u)
        return;

    const float3 geometric = float3(0, 0, 1);
    const float3 tilted = float3(.6, 0, .8);
    const float3 mapped[8] = {
        geometric, tilted, tilted, tilted, float3(.6, 0, -.8),
        normalize(float3(1, 0, .01)), float3(1, 0, 0), tilted
    };
    const float3 lights[8] = {
        float3(-.96, 0, .28), normalize(float3(-.8, 0, .61)),
        normalize(float3(-.8, 0, .59)), float3(-.96, 0, .28),
        float3(.96, 0, .28), tilted, tilted, float3(.96, 0, -.28)
    };
    const uint chart = (id.x / 4u) % 8u;
    const uint mode = (id.x / 32u) % 3u;
    const float3 observer = (id.x & 2u) == 0u ? geometric : lights[chart];
    const float3 v = (id.x & 1u) == 0u ? geometric : lights[chart];
    const float3 l = (id.x & 1u) == 0u ? lights[chart] : geometric;
    // A light below the surface tests reflection leakage only.
    if (observer.z <= 0.0 || v.z <= 0.0)
    {
        results[id.x] = float4(0.0);
        return;
    }

    PbrSurface material = {};
    material.normal = mode == 0u ? mapped[chart] :
        pbr_visible_normal(mapped[chart], geometric, observer, mode == 1u ? 0u : 2u);
    material.coat_normal = geometric;
    material.base_color = float3(1);
    material.metallic = 1;
    material.ior = 1.5;
    material.roughness = id.x < 96u ? .25 : .5;
    const float projected = pbr_evaluate_lobes(material, geometric, v, l).metallic_reflection.x;
    results[id.x] = float4(material.normal, projected);
}
