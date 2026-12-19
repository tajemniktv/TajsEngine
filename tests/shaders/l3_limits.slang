import materials.pbr;
import transport.path_volume;

RWStructuredBuffer<float4> results : register(u0);

[shader("compute")]
[numthreads(64, 1, 1)]
void L3Limits(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= 8u * 65536u) return;
    uint row = (id.x / 65536u) % 4u;
    uint j = id.x % 65536u;
    const float roughness[4] = {0.045, 0.1, 0.25, 0.5};
    const float slopes[4] = {1.0, 0.8, 0.6, 0.28};
    const float phase[4] = {-0.9, -0.5, 0.0, 0.9};
    const float3 n = float3(0, 0, 1);
    PbrSurface m = {};
    m.normal = m.coat_normal = n;
    m.ior = 1.5;
    m.base_color = float3(1);
    m.metallic = 1;
    m.roughness = roughness[row];

    // Slope-space quadrature. Keep the transverse component at full precision.
    float r2 = roughness[row] * roughness[row];
    float u = (float(j) + 0.5) / 65536.0 / (1.0 + r2 * r2);
    float t = r2 * sqrt(u / (1.0 - u));
    float3 l = float3(2.0 * t, 0, 1.0 - t*t) / (1.0 + t*t);
    if (id.x >= 4u * 65536u)
    {
        const float base = pbr_surface_reflection_pdf(m, n, l);
        const float coat = pbr_ggx_reflection_pdf(n, n, l, r2);
        // At the exact horizon the geometric normal takes over.
        float tilt = (float(j) - 32768.0) / 32768.0;
        float3 mapped = float3(sqrt(1.0 - tilt * tilt), 0, tilt);
        float3 visible = pbr_visible_normal(mapped, n, float3(1, 0, 0));
        float3 back = pbr_visible_normal(mapped, n, float3(-1, 0, 0));
        results[id.x] = float4(base, coat, visible.z, back.z);
        return;
    }
    float sharp = pbr_evaluate_lobes(m, n, n, l).metallic_reflection.x;

    // Uniform solid angle on the geometric hemisphere.
    float z = (float(j % 256u) + 0.5) / 256.0;
    float phi = (float(j / 256u) + 0.5) * 2.0 * pbr_pi / 256.0;
    float3 light = float3(sqrt(1.0 - z*z) * float2(cos(phi), sin(phi)), z);
    float c = slopes[row];
    m.normal = float3(sqrt(1.0 - c*c), 0, c);
    m.metallic = 0;
    float diffuse = pbr_evaluate_lobes(m, n, n, light).diffuse.x;
    float below = pbr_evaluate_lobes(m, n, n, -light).diffuse.x;

    float mu = (float(j) + 0.5) / 32768.0 - 1.0;
    float hg = path_hg_phase(n, float3(sqrt(1.0 - mu*mu), 0, mu), phase[row]);
    results[id.x] = float4(sharp, diffuse, below, hg);
}
