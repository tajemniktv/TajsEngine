module relief;

import frame.frame_data;
import frame.raster_surface;
import materials.material_layers;
import materials.material_sampling;
import materials.surface_eval;

// Per-viewport inspection of a normalized height binding. The geometric
// hit is the highest point. A negative signed metre scale inverts the map.
float relief_depth(uint binding, float2 uv, float scale)
{
    const float h = saturate(sample_material_height(binding, uv));
    return scale > 0.0 ? 1.0 - h : h;
}

// Project one metre of tangent travel onto both UV sets using the same
// triangle differentials. Preserve each material binding's own transform.
float4 chart_travel(SurfaceDerivatives d, float3 direction, float3 n, float determinant)
{
    const float x = dot(cross(direction, d.world_y), n);
    const float y = dot(cross(d.world_x, direction), n);
    return (x * d.uv_x + y * d.uv_y) / determinant;
}

// A grazing ray can pass through a crest before the first uniform step.
// Concentrate the same layer budget near the original surface on both rays.
float layer_depth(uint i)
{
    const float t = float(i) / 32.0;
    return t * t;
}

float crossing(uint binding, float2 uv, float scale, float2 delta, bool limited)
{
    float lo = 0.0;
    float before = relief_depth(binding, uv, scale);
    if (before == 0.0)
        return 0.0;
    [loop] for (uint i = 1u; i <= 32u; ++i)
    {
        float hi = layer_depth(i);
        const float after = relief_depth(binding, uv + delta * hi, scale) - hi;
        if (after <= 0.0)
        {
            if (limited)
                return lerp(lo, hi, before / (before - after));
            [loop] for (uint j = 0u; j < 5u; ++j)
            {
                const float mid = (lo + hi) * .5;
                if (relief_depth(binding, uv + delta * mid, scale) > mid)
                    lo = mid;
                else
                    hi = mid;
            }
            return .5 * (lo + hi);
        }
        lo = hi;
        before = after;
    }
    return 1.0;
}

public struct ReliefConnection
{
    public uint binding;
    public float scale;
    public float start;
    public float2 uv_correction;
    public float3 point;
    public float determinant;
    public SurfaceDerivatives chart;
};

// The finite light may lie inside the recess. End the height query at
// that light even if the ray never crosses the original triangle plane.
bool masked(uint binding, float2 hit, float scale, float start, float span, float2 to_light)
{
    [loop] for (uint j = 1u; j < 32u; ++j)
    {
        const float rise = span * (1.0 - layer_depth(32u - j));
        if (relief_depth(binding, hit + rise * to_light, scale) + 1.0 / 1024.0 < start - rise)
            return true;
    }
    return false;
}

public bool relief_occluded(ReliefConnection relief, float4 uv, float3 n, float3 light,
        float distance, out float2 exit_uv)
{
    const float nl = dot(n, light);
    const float4 toward = chart_travel(relief.chart, light, n, relief.determinant) * (abs(relief.scale) / nl);
    const uint binding = relief.binding;
    const float2 receiver = texture_uv(binding, uv) + relief.uv_correction;
    exit_uv = receiver + relief.start * texture_uv(binding, toward);
    const float2 delta = texture_uv_gradient(binding, texture_uv(binding, toward));
    const float span = min(relief.start, distance * nl / abs(relief.scale));
    return masked(binding, transform_texture_uv(binding, receiver), relief.scale, relief.start, span, delta);
}

// Only the visibility-buffer comparison shaders call this. Leave the hit,
// coverage and the original footprint derivatives alone. A guide needs
// the eye crossing, never a second visibility query.
public float apply_relief(inout Surface input, SurfaceDerivatives d, float3 n, bool test_sun,
        out ReliefConnection relief)
{
    relief = {};
    const uint mode = (indirect_work.w >> 6u) & 7u;
    if (mode == 0u)
        return 1.0;
    const GpuAdvancedMaterial m = advanced_materials[input.source_row];
    const uint binding = m.scatter_maps.w;
    const float scale = m.scatter_retroreflection.w;
    if (binding == 0u || scale == 0.0 || material_uses_hair(surface_layers(input)))
        return 1.0;
    const float3 view = surface_view_direction(input.world);
    const float nv = dot(n, view);
    const float det = dot(cross(d.world_x, d.world_y), n);
    const float2 a = texture_uv_gradient(binding, texture_uv(binding, d.uv_x));
    const float2 b = texture_uv_gradient(binding, texture_uv(binding, d.uv_y));
    const float chart = a.x * b.y - a.y * b.x;
    if (!(nv > 1e-5 && abs(det) > 1e-20 && abs(chart) > 1e-20) || !isfinite(det) || !isfinite(chart))
        return 1.0;
    const bool limited = mode == 1u;
    const float4 travel = -chart_travel(d, view, n, det) * (abs(scale) / (limited ? 1.0 : nv));
    const float2 uv = transform_texture_uv(binding, texture_uv(binding, input.uv));
    const float2 delta = texture_uv_gradient(binding, texture_uv(binding, travel));
    if (!all(isfinite(travel)) || !all(isfinite(delta)))
        return 1.0;
    const float depth = crossing(binding, uv, scale, delta, limited);
    input.uv += depth * travel;

    if (mode == 4u && depth > 0.0)
    {
        relief.binding = binding;
        relief.scale = scale;
        relief.start = relief_depth(binding, uv + depth * delta, scale);
        // The last bisection midpoint can still be above the sampled floor.
        // Project both the ray and its UV from the same metric depth.
        relief.uv_correction = texture_uv(binding, (relief.start - depth) * travel);
        relief.point = input.world - view * (abs(scale) * relief.start / nv);
        relief.determinant = det;
        relief.chart = d;
        return 1.0;
    }
    const float3 light = direction_to_light.xyz;
    const float nl = dot(n, light);
    if (mode != 3u || !test_sun || nl <= 1e-5 || depth <= 0.0)
        return 1.0;
    const float4 toward = chart_travel(d, light, n, det) * (abs(scale) / nl);
    const float2 to_light = texture_uv_gradient(binding, texture_uv(binding, toward));
    const float2 hit = uv + depth * delta;
    // Start at the sampled surface to avoid treating search error as
    // occlusion. Use a fixed contact bias in normalized depth.
    const float start = relief_depth(binding, hit, scale);
    return masked(binding, hit, scale, start, start, to_light) ? 0.0 : 1.0;
}
