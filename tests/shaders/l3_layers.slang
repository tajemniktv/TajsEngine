import materials.pbr;
import transport.path_scattering;

RWStructuredBuffer<float4> results : register(u0);

float3 direction(float cosine, float azimuth)
{
    return float3(sqrt(1.0 - cosine * cosine) * float2(cos(azimuth), sin(azimuth)), cosine);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void L3Layers(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x;
    if (i >= 64u + 63u * 65536u) return;
    const float cosines[4] = {0.0784, 0.2116, 0.5329, 1.0};
    const bool angular = i < 64u;
    const uint cell = angular ? i : i - 64u;
    const uint row = cell / 65536u;
    const float views[7] = {0.0001, 0.001, 0.005, 0.01, 0.05, 0.125, 0.5};
    const float widths[7] = {0.07, 0.1, 0.15, 0.2, 0.3, 0.75, 1.0};
    const float nv = row < 4u ? cosines[angular ? cell / 16u : row] :
        row < 53u ? views[(row - 4u) % 7u] : 0.125;
    const float u = (float(cell % 256u) + 0.5) / 256.0;
    const float nl = angular ? cosines[(cell / 4u) % 4u] : row >= 4u && row < 53u ? u * u : u;
    const float phi = angular ? float(cell % 4u) * pbr_pi / 4.0 :
        (float((cell / 256u) % 256u) + 0.5) * (2.0 * pbr_pi / 256.0);
    const float3 v = direction(nv, 0);
    const float3 l = direction(nl, phi);
    PbrSurface m = {};
    m.normal = m.coat_normal = float3(0, 0, 1);
    m.tangent = float3(1, 0, 0);
    m.base_color = float3(1);
    m.roughness = 0.5;
    m.ior = 1.0;
    if (row >= 60u)
    {
        // At normal incidence these give three equal proposal weights.
        m.base_color = 0.02;
        m.coat = 0.5;
        m.coat_roughness = 0.5;
        m.sheen_color = 0.1;
        m.sheen_roughness = 1.0;
        float3 outgoing, weight;
        float pdf;
        bool refracts;
        const PathBoundary boundary = {};
        const SurfaceLobes enabled = {true, true, true};
        const float2 xi = float2(u, (float((cell / 256u) % 256u) + 0.5) / 256.0);
        // Sweep each third of the proposal CDF, including both edges.
        const float choice = (float(row - 60u) + (float(cell % 65536u) + 0.5) / 65536.0) / 3.0;
        const bool valid = path_scatter_surface(m, boundary, m.normal, m.normal, choice, xi, 0.5,
                outgoing, weight, refracts, pdf, enabled);
        results[i] = valid ? float4(outgoing.x, outgoing.z, refracts ? -1.0 : weight.x, pdf) : float4(0);
        return;
    }
    if (row >= 53u)
    {
        m.base_color = 0.0;
        m.sheen_color = 1.0;
        m.sheen_roughness = widths[row - 53u];
        float3 outgoing, weight;
        float pdf;
        bool refracts;
        const PathBoundary boundary = {};
        const SurfaceLobes enabled = {true, true, true};
        const float2 xi = float2(nl, (float((cell / 256u) % 256u) + 0.5) / 256.0);
        const bool valid = path_scatter_surface(m, boundary, m.normal, v, 0.5, xi, 0.5,
                outgoing, weight, refracts, pdf, enabled);
        results[i] = valid ? float4(outgoing.x, outgoing.z, refracts ? -1.0 : weight.x, pdf) : float4(0);
        return;
    }
    if (row >= 4u)
    {
        m.sheen_color = 1.0;
        m.sheen_roughness = widths[(row - 4u) / 7u];
        const PbrLobes f = pbr_evaluate_lobes(m, m.normal, v, l);
        const PbrLobes r = pbr_evaluate_lobes(m, m.normal, l, v);
        results[i] = float4(f.layers.r, f.diffuse.r, r.layers.r * nl / nv, pbr_sheen_albedo(nv, m.sheen_roughness));
        return;
    }
    m.coat = 1.0;
    m.coat_roughness = 0.5;
    m.sheen_roughness = 1.0;
    const float coat = pbr_evaluate_lobes(m, m.normal, v, l).layers.r;
    m.coat = 0;
    m.sheen_color = float3(1);
    const float sheen = pbr_evaluate_lobes(m, m.normal, v, l).layers.r;
    m.coat = 0.5;
    m.sheen_color = float3(0.75, 0.5, 0.25);
    const PbrLobes pair = pbr_evaluate_lobes(m, m.normal, v, l);
    results[i] = float4(coat, sheen, pair.layers.g, pair.diffuse.g);
}
