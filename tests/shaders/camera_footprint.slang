import materials.camera_footprint;

RWStructuredBuffer<float4> results : register(u0);

[shader("compute")]
[numthreads(64, 1, 1)]
void CameraFootprintProbe(uint3 id : SV_DispatchThreadID)
{
    // One thread per pixel, four records per thread.
    if (id.x >= 8u * 1024u)
        return;
    const uint mode = id.x / 1024u;
    const uint2 pixel = uint2(id.x % 32u, (id.x / 32u) % 32u);
    // Clip XY = world XY. Near at 0.5 m, far at 8 m.
    float3 a = float3(-1.5, -1.25, 2.0);
    float3 b = float3(1.75, -1.0, 3.0);
    float3 c = float3(0.25, 1.5, 1.75);
    if (mode == 1u)
        a = float3(-0.1875, -0.125, 0.125);
    if (mode == 2u)
        a.z = -0.5;
    if (mode == 3u)
        c += float3(0.375, -0.125, 0.625);
    if (mode == 5u)
        b = a;
    if (mode >= 6u)
    {
        const float base_x = mode == 6u ? -0.03125 : 0.15625;
        a = float3(base_x, -0.5, 1.0);
        b = float3(base_x, 0.5, 1.0);
        c = float3(0.25, 0.0, 4.0);
    }
    const float3 w = mode == 4u ? float3(1.0) : float3(a.z, b.z, c.z);
    const float3 depth = (float3(a.z,b.z,c.z) - 0.5) * (mode == 4u ? 1.0 : 8.0) / 7.5;
    CameraFootprint fp;
    const bool valid = camera_footprint(float4(a.xy, depth.x, w.x), float4(b.xy, depth.y, w.y),
            float4(c.xy, depth.z, w.z), float2(pixel) + 0.5, float2(1.0/32.0), fp);
    const uint base = id.x * 4u;
    results[base] = float4(fp.weight, valid ? 1.0 : 0.0);
    if (!valid)
        return;
    const float3 dx = camera_quad_delta(fp.area, fp.step_x, pixel.x & 1u);
    const float3 dy = camera_quad_delta(fp.area, fp.step_y, pixel.y & 1u);
    // The second chart exchanges axes and stretches one by 64:1.
    const float2 edge_b = float2(0.0, 0.125);
    const float2 edge_c = float2(8.0, 0.0);
    results[base+1u] = float4(edge_b*dx.y + edge_c*dx.z, edge_b*dy.y + edge_c*dy.z);
    float3 corner;
    const bool known = camera_sample(fp, float2(0.5, -0.5), corner);
    results[base+2u] = float4(corner, known ? 1.0 : 0.0);
    const float3 shading = normalize(float3(fp.weight.y,fp.weight.z,1.0));
    results[base+3u] = float4(shading,dot(fp.weight,depth)/dot(fp.weight,w));
}
