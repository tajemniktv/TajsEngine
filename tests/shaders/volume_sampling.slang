import transport.path_volume;

RWTexture2D<float4> volume_results : register(u0);

float test_g(uint row)
{
    const float values[11] = {-0.99999994, -0.999, -0.9, -0.5, -0.000001,
            0.0, 0.000001, 0.5, 0.9, 0.999, 0.99999994};
    return values[row];
}

[shader("compute")]
[numthreads(64, 1, 1)]
void VolumeSampling(uint3 thread : SV_DispatchThreadID)
{
    uint width, height;
    volume_results.GetDimensions(width, height);
    if (thread.x >= width || thread.y >= height) { return; }
    const float xi = (float(thread.x) + 0.5) / float(width);
    if (thread.y < 11u)
    {
        const float g = test_g(thread.y);
        const float3 direction = path_sample_hg(float3(0, 0, 1), g, float2(xi, frac(float(thread.x) * 0.61803398875)));
        volume_results[thread.xy] = float4(direction.z, length(direction), path_hg_phase(float3(0, 0, 1), direction, g), xi);
        return;
    }
    if (thread.y == 18u)
    {
        const float rho = float(thread.x) / float(width - 1u);
        const float g = float(int(thread.x % 3u) - 1) * 0.75;
        volume_results[thread.xy] = float4(path_scattering_albedo(float3(rho, rho * rho, 1.0 - rho), 0.7, g), 1.0);
        return;
    }
    if (thread.y == 19u)
    {
        const float3 color = float3(1e-36, 1e-30, 1e-24);
        volume_results[thread.xy] = float4(path_volume_extinction(color, 1.0 + xi), 1.0);
        return;
    }
    const uint row = thread.y - 11u;
    float3 extinction = row == 0u ? float3(1) : row == 1u ? float3(0, 0.5, 2) :
            row == 2u ? float3(0.3, 0.7, 2) : row == 3u ? float3(0) :
            row == 4u ? float3(1e-30, 2e-30, 0) : row == 5u ? float3(1e30, 5e29, 2e30) : float3(1, 2, 3);
    const float3 albedo = row == 0u ? float3(0.8) : row == 6u ? float3(0) : float3(0.3, 0.7, 0.95);
    const float maximum = row == 0u ? 2.0 : row == 4u ? 1e30 : row == 5u ? 1e-30 : 1.25;
    const int active_channel = row == 2u ? 1 : -1;
    const float channel_choice = (float(thread.x % 3u) + 0.5) / 3.0;
    const float distance_choice = (float(thread.x / 3u) + 0.5) / float(width / 3u);
    const PathVolumeSample sample = path_sample_volume(extinction, albedo, maximum, channel_choice, distance_choice, active_channel);
    volume_results[thread.xy] = float4(sample.weight, sample.scattered ? 1.0 : 0.0);
}
