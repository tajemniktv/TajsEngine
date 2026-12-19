import materials.pbr;
import transport.path_scattering;

RWStructuredBuffer<float4> results : register(u0);

[shader("compute")]
[numthreads(64, 1, 1)]
void L3Sampling(uint3 thread : SV_DispatchThreadID)
{
    const uint i = thread.x;
    if (i >= 24576u) return;
    const uint scenario = i / 4096u;
    PbrSurface material = {};
    material.normal = float3(0, 0, 1);
    material.coat_normal = material.normal;
    material.tangent = float3(1, 0, 0);
    material.ior = 1.5;
    material.base_color = float3(0.25);
    material.metallic = scenario >= 2u ? 0.5 : 1.0;
    material.roughness = (scenario & 1u) == 0u ? 0.5 : 1.0;
    const float nv = scenario == 4u ? 0.5 : scenario == 5u ? 0.125 : 1.0;
    const float3 view = float3(sqrt(1.0 - nv * nv), 0, nv);
    if (scenario >= 4u)
    {
        material.base_color = float3(1);
        material.roughness = 1.0;
        material.metallic = 1.0;
    }
    const PathBoundary boundary = {};
    const SurfaceLobes enabled = {true, true, true};
    const float choice = (i & 2048u) == 0u ? 0.49 : 0.51;
    const float2 xi = float2((float((i >> 8u) & 7u) + 0.5) / 8.0, (float(i & 255u) + 0.5) / 256.0);
    float3 direction, weight;
    float pdf;
    bool refracts;
    const bool valid = path_scatter_surface(material, boundary, material.normal, view,
        choice, xi, 0.5, direction, weight, refracts, pdf, enabled);
    results[2u * i] = float4(direction, valid ? (refracts ? -1.0 : 1.0) : 0.0);
    results[2u * i + 1u] = float4(weight, pdf);
}
