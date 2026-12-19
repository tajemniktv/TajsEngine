import materials.pbr;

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
    if (i >= 64u + 4u * 65536u) return;
    const float cosines[4] = {0.0784, 0.2116, 0.5329, 1.0};
    const bool angular = i < 64u;
    const uint cell = angular ? i : i - 64u;
    const float nv = cosines[angular ? cell / 16u : cell / 65536u];
    const float nl = angular ? cosines[(cell / 4u) % 4u] : (float(cell % 256u) + 0.5) / 256.0;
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
