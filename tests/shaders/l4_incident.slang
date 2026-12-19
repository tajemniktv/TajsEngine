import emitters.lights;

RWStructuredBuffer<float4> results : register(u0);

[shader("compute")]
[numthreads(64, 1, 1)]
void L4Incident(uint3 id : SV_DispatchThreadID)
{
    // Two rows per case. Probe the query interval even on dark directions.
    if (id.x >= 2u * 6u * 10u * 17u) return;
    const uint index = id.x / 2u;
    const uint mode = index / 170u;
    const uint stepIndex = (index / 17u) % 10u;
    const float distances[10] = {0, 0.125, 0.5, 1, 2, 4, 7.999, 8, 8.001, 32};
    const float cosine = float(index % 17u) * 0.125 - 1.0;
    AnalyticLight light = {};
    light.kind = min(mode, 3u);
    light.direction = float3(sqrt(1.0 - cosine * cosine), 0, cosine);
    light.position = float3(1, -2, 0);
    light.range = mode == 4u ? 0.0 : 8.0;
    light.outer_cosine = 0.25;
    light.inner_cosine = 0.75;
    if (mode == 5u)
    {
        // Narrow aperture. Sample both sides of its axis and cutoff.
        const float sine = cosine / 32.0;
        light.direction = float3(sine, 0, sqrt(1.0 - sine * sine));
        light.inner_cosine = 36.0;
    }
    light.radiance = float3(2, 3, 7);
    const float3 receiver = float3(1, -2, distances[stepIndex]);
    float3 direction, incident;
    float distance;
    const bool activeLight = analytic_light_incident(light, receiver, direction, incident, distance);
    results[id.x] = (id.x & 1u) == 0u ? float4(incident, activeLight ? 1.0 : 0.0) : float4(direction, distance);
}
