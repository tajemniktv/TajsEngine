import materials.pbr;
import transport.path_scattering;

RWStructuredBuffer<float4> results : register(u0);

// Midpoint quadrature with uniform solid angle. Neutral white inputs let us
// compare both consumers and split the reflected and transmitted power.
[shader("compute")]
[numthreads(64, 1, 1)]
void L3Energy(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x;
    if (i >= 24u * (4096u + 16384u)) return;
    const uint cell = i % 20480u;
    const uint side = cell < 4096u ? 64u : 128u;
    const uint index = cell < 4096u ? cell : cell - 4096u;
    const uint row = i / 20480u;
    const uint kind = row / 3u;
    const float nv = row % 3u == 0u ? 1.0 : row % 3u == 1u ? 0.5 : 0.125;
    const float3 v = float3(sqrt(1.0 - nv * nv), 0, nv);
    const float z = (float(index / side) + 0.5) / float(side);
    const float phi = 2.0 * pbr_pi * (float(index % side) + 0.5) / float(side);
    const float2 xy = sqrt(1.0 - z * z) * float2(cos(phi), sin(phi));
    PbrSurface m = {};
    m.normal = float3(0, 0, 1);
    m.coat_normal = m.normal;
    m.tangent = float3(1, 0, 0);
    m.roughness = kind == 1u ? 1.0 : 0.75;
    m.base_color = float3(1);
    m.metallic = kind == 1u || kind == 6u ? 1.0 : 0.0;
    m.ior = 1.5;
    m.specular_factor = kind == 0u || kind == 2u ? 0.0 : 1.0;
    m.specular_color = float3(1);
    m.diffuse_transmission = kind == 2u ? 0.375 : 0.0;
    m.diffuse_transmission_color = float3(1);
    m.coat = kind == 4u ? 1.0 : 0.0;
    m.coat_roughness = 0.75;
    m.sheen_color = kind == 5u ? float3(1) : float3(0);
    m.sheen_roughness = 0.75;
    m.anisotropy = kind == 6u ? 0.75 : 0.0;
    m.retroreflection = kind == 7u ? 1.0 : 0.0;
    SurfaceLobes enabled = {true, true, true};
    PathBoundary boundary = {};
    float4 power = 0.0;
    [unroll] for (uint sideIndex = 0; sideIndex < 2; ++sideIndex)
    {
        const float3 l = float3(xy, sideIndex == 0u ? z : -z);
        float3 diffuse;
        float3 direct = pbr_composable_direct(m, m.normal, v, l, enabled, diffuse);
        float3 path = path_evaluate_direct(m, boundary, m.normal, v, l, enabled);
        power[sideIndex * 2u] = direct.x;
        power[sideIndex * 2u + 1u] = path.x;
    }
    results[i] = power;
}
