import materials.pbr;

RWStructuredBuffer<float4> results : register(u0);

[shader("compute")]
[numthreads(64, 1, 1)]
void L3Film(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= 108u + 4u * 81920u) return;
    const float thicknesses[4] = {0, 100, 375, 800};
    PbrSurface m = {};
    m.metallic = 1;
    m.ior = 1.5;
    m.base_color = float3(.65, .25, .1);
    m.iridescence_ior = 1.3;
    if (id.x >= 108u)
    {
        // Integrate over GGX slopes instead of undersampling the specular peak.
        const uint cell = (id.x - 108u) % 81920u;
        const uint side = cell < 16384u ? 128u : 256u;
        const uint j = cell < 16384u ? cell : cell - 16384u;
        const float roughness[4] = {0.045, 0.1, 0.25, 0.75};
        m.roughness = roughness[(id.x - 108u) / 81920u];
        m.normal = m.coat_normal = float3(0, 0, 1);
        m.iridescence = 1.0;
        m.iridescence_thickness_nm = 800.0;
        const float alpha = m.roughness * m.roughness;
        const float theta = (float(j % side) + 0.5) * (0.5 * pbr_pi / float(side));
        const float phi = (float(j / side) + 0.5) * (2.0 * pbr_pi / float(side));
        const float3 v = float3(sqrt(63.0) / 8.0, 0, 0.125);
        const float3 h0 = float3(alpha * sin(theta) * float2(cos(phi), sin(phi)), cos(theta));
        const float len = length(h0);
        const float3 h = h0 / len;
        const float3 l = reflect(-v, h);
        const float jacobian = 4.0 * max(dot(v, h), 0.0) * pbr_pi * pbr_pi *
                alpha * alpha * sin(theta) / (len * len * len);
        const float3 projected = pbr_evaluate_lobes(m, m.normal, v, l).metallic_reflection;
        results[id.x] = float4(projected * jacobian, 1);
        return;
    }
    m.iridescence = 0.5 * float(id.x / 36u);
    m.iridescence_thickness_nm = thicknesses[(id.x / 9u) % 4u];
    float cosine = float(id.x % 9u) / 8.0;
    results[id.x] = float4(pbr_surface_fresnel(m, cosine), 1);
}
