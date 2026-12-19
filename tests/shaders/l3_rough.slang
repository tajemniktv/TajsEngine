import materials.pbr;
import transport.path_dielectric;

RWStructuredBuffer<float4> results : register(u0);

[shader("compute")]
[numthreads(64, 1, 1)]
void L3Rough(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x;
    if (i >= 262144u) return;
    if (i == 0u)
    {
        results[262144] = float4(path_rgb_ior(1.5, 2.0, 0), path_rgb_ior(1.5, 2.0, 1),
                                 path_rgb_ior(1.5, 2.0, 2), path_rgb_ior(1.5, 2.0, -1));
    }
    const uint scenario = i / 65536u;
    const float v = (scenario & 1u) == 0u ? 0.8 : 0.5;
    const float3 view = float3(sqrt(1.0 - v*v), 0, v);
    PathInterface boundary = {};
    boundary.from_ior = scenario >= 2u ? 1.5 : 1.0;
    boundary.to_ior = scenario >= 2u ? 1.0 : 1.5;
    boundary.material_ior = 1.5;
    PbrSurface glass = {};
    glass.normal = float3(0, 0, 1);
    glass.ior = glass.interface_ior = 1.5;
    glass.specular_color = float3(1);
    glass.specular_factor = 1.0;
    glass.roughness = 0.75;
    const float z = (float(i & 255u) + 0.5) / 256.0;
    const float phi = (float((i >> 8u) & 255u) + 0.5) * (2.0 * pbr_pi / 256.0);
    const float2 xy = sqrt(1.0 - z*z) * float2(cos(phi), sin(phi));
    const PathInterfaceEvaluation r = path_evaluate_interface(boundary, glass, view, float3(xy, z));
    const PathInterfaceEvaluation t = path_evaluate_interface(boundary, glass, view, float3(xy, -z));
    results[i] = float4(r.density, r.scattering.x, t.density, t.scattering.x);
}
