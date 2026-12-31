import materials.pbr;
import transport.path_scattering;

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
    if (id.x >= 256u)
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
    const uint mode = (id.x / 32u) % 4u;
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
        pbr_shading_normal(mapped[chart], geometric, observer, mode == 1u ? 0u : mode == 2u ? 2u : pbr_view_independent);
    material.coat_normal = geometric;
    material.base_color = float3(1);
    material.metallic = 1;
    material.ior = 1.5;
    material.roughness = id.x < 128u ? .25 : .5;
    const float projected = pbr_evaluate_lobes(material, geometric, v, l).metallic_reflection.x;
    results[id.x] = float4(material.normal, projected);
}

// Exercise the same white metal through continuation and direct lighting.
// Each trial consumes one VNDF proposal. Retain rejected trials in the mean.
[shader("compute")]
[numthreads(64, 1, 1)]
void L3MappedSampling(uint3 id : SV_DispatchThreadID)
{
    const uint count = 32768u;
    const uint row = id.x / count;
    if (row >= 48u)
        return;

    const float3 g = float3(0, 0, 1);
    const float3 views[8] = {
        g, g, normalize(float3(-.8, 0, .61)), normalize(float3(-.8, 0, .59)),
        float3(-.96, 0, .28), float3(.96, 0, .28), g, g
    };
    const uint chart = row % 8u;
    const float3 v = views[chart];
    const float3 n = chart == 0u ? g : chart == 6u ? normalize(float3(1, 0, .01)) :
        chart == 7u ? float3(1, 0, 0) : float3(.6, 0, .8);
    const uint policies[3] = {0u, 2u, pbr_view_independent};
    PbrSurface m = {};
    m.normal = pbr_shading_normal(n, g, v, policies[(row / 8u) % 3u]);
    m.tangent = float3(m.normal.z, 0, -m.normal.x);
    m.coat_normal = g;
    m.ior = 1.5;
    m.base_color = float3(1);
    m.metallic = 1;
    m.roughness = row < 24u ? .25 : .5;

    const uint j = id.x % count;
    const float2 xi = float2(float(j) + .5, float(reversebits(j) >> 17u) + .5) / float(count);
    const PathBoundary boundary = {};
    const SurfaceLobes enabled = {true, true, true};
    float3 l, weight;
    float pdf;
    bool refracts;
    const bool valid = path_scatter_surface(m, boundary, g, v, .5, xi, .5, l, weight, refracts, pdf, enabled);
    results[id.x * 2u] = float4(l, valid ? (refracts ? -1.0 : 1.0) : 0.0);
    results[id.x * 2u + 1u] = float4(weight.x, pdf, path_evaluate_direct(m, boundary, g, v, valid ? l : g).x,
        valid ? path_reflection_pdf(m, boundary, v, l) : 0.0);
}

// Directional input of unit normal irradiance. Return radiance, leaving
// the outgoing opening projection and the incident flux to the host.
[shader("compute")]
[numthreads(64, 1, 1)]
void L3OpeningPower(uint3 id : SV_DispatchThreadID)
{
    const uint elevations = 4096u, azimuths = 384u;
    if (id.x >= 2u * elevations * azimuths)
        return;

    const float z = (float((id.x / azimuths) % elevations) + .5) / elevations;
    const float phi = 2.0 * pbr_pi * (float(id.x % azimuths) + .5) / azimuths;
    const float3 view = float3(sqrt(1.0 - z * z) * float2(cos(phi), sin(phi)), z);
    const float3 light = float3(.96, 0, .28);
    const float3 geometric = float3(0, 0, 1);
    const uint policies[3] = {0u, 2u, pbr_view_independent};
    PbrSurface m = {};
    m.normal = m.coat_normal = geometric;
    m.base_color = float3(1);
    m.metallic = 1;
    m.ior = 1.5;
    m.roughness = id.x < elevations * azimuths ? .25 : .5;
    const SurfaceLobes enabled = {true, true, true};
    float3 diffuse;
    float4 value = 0.0;
    value.x = pbr_composable_direct(m, geometric, view, light, enabled, diffuse).x;
    for (uint k = 0; k < 3u; ++k)
    {
        for (uint wall = 0; wall < 2u; ++wall)
        {
            const float3 mapped = float3(wall == 0u ? .6 : -.6, 0, .8);
            m.normal = pbr_shading_normal(mapped, geometric, view, policies[k]);
            value[k + 1u] += .5 * pbr_composable_direct(m, geometric, view, light, enabled, diffuse).x;
        }
    }
    results[id.x] = value;
}
