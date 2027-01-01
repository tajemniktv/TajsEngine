import materials.pbr;

RWStructuredBuffer<float4> results : register(u0);

// Measured areas per unit opening. The area-weighted normals must sum
// to +Z. This is a test of a footprint, never a guess from one normal.
struct Footprint
{
    float3 normals[3];
    float3 areas;
};

Footprint footprint(uint chart)
{
    Footprint f;
    f.normals[0] = float3(.6, 0, .8);
    f.normals[1] = float3(-.6, 0, .8);
    f.normals[2] = float3(0, 0, 1);
    f.areas = float3(.625, .625, 0);
    if (chart == 1u)
    {
        f.normals[1] = float3(-.8, 0, .6);
        f.areas = float3(.8, .6, 0);
    }
    else if (chart == 2u)
        f.areas = float3(0, 0, 1);
    else if (chart == 3u)
        f.areas = float3(5, 5, 4) / 12.0;
    return f;
}

PbrSurface metal(float3 n, float roughness)
{
    PbrSurface m = {};
    m.normal = m.coat_normal = n;
    m.tangent = float3(n.z, 0, -n.x);
    m.base_color = float3(1);
    m.metallic = 1;
    m.ior = 1.5;
    m.roughness = roughness;
    return m;
}

float3 projected_areas(Footprint f, float3 w)
{
    return f.areas * max(0.0, float3(dot(f.normals[0], w), dot(f.normals[1], w), dot(f.normals[2], w)));
}

// Return projected response and continuous density per steradian.
// For a groove both visible intervals start at the crest. Condition
// their intersection on seeing the wall. The PDF has no shadow factor.
float2 evaluate(Footprint f, float r, float3 v, float3 l)
{
    if (v.z <= 0.0 || l.z <= 0.0)
        return 0.0;
    const float3 eye = projected_areas(f, v);
    const float3 light = projected_areas(f, l);
    const float av = dot(eye, float3(1));
    const float al = dot(light, float3(1));
    float2 value = 0.0;
    [unroll]
    for (uint i = 0; i < 3u; ++i)
    {
        if (eye[i] > 0.0 && light[i] > 0.0)
        {
            const PbrSurface m = metal(f.normals[i], r);
            value += (eye[i] / av) * float2(pbr_evaluate_lobes(m, m.normal, v, l).metallic_reflection.x,
                pbr_surface_reflection_pdf(m, v, l));
        }
    }
    value.x *= min(1.0, (l.z * av) / (v.z * al));
    return value;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void L3FacetDirections(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= 80u)
        return;
    const float3 g = float3(0, 0, 1), s = float3(.6, 0, .8), a = float3(.96, 0, .28);
    const float3 views[10] = {g, g, g, g, a, a, a, s, g, g};
    const float3 lights[10] = {g, normalize(float3(.8, 0, .61)), normalize(float3(.8, 0, .59)),
        a, g, a, float3(-.96, 0, .28), s, float3(1, 0, 0), -g};
    const float3 v = views[id.x % 10u], l = lights[id.x % 10u];
    const Footprint f = footprint((id.x / 10u) % 4u);
    const float r = id.x < 40u ? .25 : .5;
    results[id.x] = float4(evaluate(f, r, v, l), evaluate(f, r, l, v));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void L3FacetPower(uint3 id : SV_DispatchThreadID)
{
    const uint elevations = 4096u, azimuths = 384u;
    if (id.x >= 2u * elevations * azimuths)
        return;
    const float z = (float((id.x / azimuths) % elevations) + .5) / elevations;
    const float phi = 2.0 * pbr_pi * (float(id.x % azimuths) + .5) / azimuths;
    const float3 w = float3(sqrt(1.0 - z * z) * float2(cos(phi), sin(phi)), z);
    const float3 v = float3(.96, 0, .28);
    const float r = id.x < elevations * azimuths ? .25 : .5;
    const Footprint f = footprint(0u);
    results[id.x] = float4(evaluate(f, r, w, v), evaluate(f, r, v, w));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void L3FacetSampling(uint3 id : SV_DispatchThreadID)
{
    const uint count = 65536u;
    const uint row = id.x / count;
    if (row >= 10u)
        return;
    const float3 views[5] = {float3(0, 0, 1), float3(.6, 0, .8), normalize(float3(.8, 0, .61)),
        normalize(float3(.8, 0, .59)), float3(.96, 0, .28)};
    const float3 v = views[row % 5u];
    const float r = row < 5u ? .25 : .5;
    const Footprint f = footprint(0u);
    const float3 eye = projected_areas(f, v);
    // Stratify the wall choice, then take a separate 2D sequence on each wall.
    const uint split = uint(round(count * eye.x / (eye.x + eye.y)));
    const uint j = id.x % count;
    const uint wall = j < split ? 0u : 1u;
    const uint k = wall == 0u ? j : j - split;
    const float2 xi = float2((float(k) + .5) / float(wall == 0u ? split : count - split),
        (float(reversebits(k) >> 16u) + .5) / count);
    const PbrSurface m = metal(f.normals[wall], r);
    const float3 l = reflect(-v, pbr_sample_surface_normal(m, v, xi));
    float local = 0.0;
    float2 value = 0.0;
    if (dot(m.normal, l) > 0.0)
    {
        // Keep the selected wall's first reflection even if it cannot exit.
        local = pbr_evaluate_lobes(m, m.normal, v, l).metallic_reflection.x / pbr_surface_reflection_pdf(m, v, l);
        value = evaluate(f, r, v, l);
    }
    results[2u * id.x] = float4(l, wall);
    results[2u * id.x + 1u] = float4(value, value.y > 0.0 ? value.x / value.y : 0.0, local);
}

// Sample a unit-depth cavity over its horizontal chart. Each wall has
// unit slope. Convexity makes clearing the rim sufficient for visibility.
// Offsets are horizontal travel per unit rise in the two directions.
float4 relief_sample(float2 p, float2 size, float2 eye, float2 light, float roughness, out float local)
{
    const float2 edge = min(p, size - p);
    const float depth = min(1.0, min(edge.x, edge.y));
    float3 n = float3(0, 0, 1);
    if (depth < 1.0)
    {
        if (edge.x < edge.y)
            n.x = p.x < size.x * .5 ? 1.0 : -1.0;
        else
            n.y = p.y < size.y * .5 ? 1.0 : -1.0;
    }
    const float2 exit_eye = p + depth * eye;
    const float2 exit_light = p + depth * light;
    const bool seen = all(exit_eye >= 0.0) && all(exit_eye <= size);
    const bool lit = all(exit_light >= 0.0) && all(exit_light <= size);
    // Area and opening projection cancel the two normalizations.
    const float projected = seen ? max(0.0, dot(n, float3(eye, 1))) : 0.0;
    const float incident = lit ? max(0.0, dot(n, float3(light, 1))) : 0.0;
    PbrSurface m = metal(normalize(n), roughness);
    m.tangent = normalize(m.tangent);
    local = pbr_evaluate_lobes(m, m.normal, normalize(float3(eye, 1)),
        normalize(float3(light, 1))).metallic_reflection.x;
    return float4(projected, incident, lit ? projected * local : 0.0, exit_eye.x);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void L3ReliefProfile(uint3 id : SV_DispatchThreadID)
{
    const uint count = 1024u;
    const uint row = id.x / count;
    if (row >= 4u)
        return;

    const float x = 8.0 * (float(id.x % count) + .5) / count;
    const float split = row == 0u ? 4.0 : 3.0;
    const float start = x < split ? 0.0 : split;
    const float end = x < split ? split : 8.0;
    const bool glossy = (row == 2u && x >= 5.0 && x < 6.0) || (row == 3u && x >= 1.0 && x < 2.0);
    const float roughness = glossy ? .25 : .5;
    float local;
    float4 value = relief_sample(float2(x - start, 2), float2(end - start, 4),
        float2(2, 0), float2(-2, 0), roughness, local);
    value.w += start;
    results[2u * id.x] = value;
    results[2u * id.x + 1u] = float4(roughness, local, 0, 0);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void L3ReliefSquare(uint3 id : SV_DispatchThreadID)
{
    const uint side = 512u;
    const uint row = id.x / (side * side);
    if (row >= 6u)
        return;
    const float2 eyes[6] = {float2(2, 0), float2(0, 2), float2(0, 2), float2(2, 0), float2(0, 1.5), float2(0)};
    const float2 lights[6] = {float2(0, 2), float2(2, 0), float2(-2, 0), float2(0, 1.5), float2(2, 0), float2(2, 2)};
    const float2 cell = float2(id.x % side, (id.x / side) % side);
    float4 sum = 0.0;
    // Straddle the crease instead of assigning the diagonal to one wall.
    for (uint j = 0; j < 2u; ++j)
    {
        const float2 p = (cell + float2(.5, .25 + j * .5)) * (4.0 / side);
        float local;
        float4 value = relief_sample(p, float2(4), eyes[row], lights[row], .5, local);
        const bool floor_patch = all(abs(p - 2.0) < 1.0);
        value.w = floor_patch && value.x > 0.0 && value.y > 0.0 ? 1.0 : 0.0;
        sum += value;
    }
    results[id.x] = .5 * sum;
}
