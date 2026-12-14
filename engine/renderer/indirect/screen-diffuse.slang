module screen_diffuse;

import frame.frame_data;
import frame.atmosphere_view;
import emitters.environment;
import materials.environment_lighting;
import indirect.probe_grid;

Texture2D<float4> diffuse_source : register(t2);
Texture2D<float4> diffuse_response : register(t3);
public Texture2D<float4> geometric_normal : register(t123);
public Texture2D<float> camera_depth : register(t142);
public Texture2D<float4> shading_normal : register(t143);

float border_confidence(float2 pixel, float2 dimensions)
{
    const float2 margin = min(pixel, dimensions - pixel);
    return smoothstep(0.5, 6.0, min(margin.x, margin.y));
}

// The atlas stores cosine-convolved lobes, not individual incident rays.
// Use their angular variation to partition the *existing* world irradiance
// among sectors. This cannot recover finer detail than the six lobes contain.
float3 directional_estimate(ProbeIrradiance field, float3 direction)
{
    const float3 weights = direction * direction;
    return (direction.x < 0.0 ? field.lobes[1] : field.lobes[0]) * weights.x +
           (direction.y < 0.0 ? field.lobes[3] : field.lobes[2]) * weights.y +
           (direction.z < 0.0 ? field.lobes[5] : field.lobes[4]) * weights.z;
}

// Each screen direction approximates one azimuthal sector on the receiver.
// Integrating cos(theta) dOmega up to a horizon at elevation h gives a
// fraction sin(h)^2. Only a higher horizon can cover more of this sector.
// Never renormalize away missing sectors: those retain environment diffuse.
float4 gather_diffuse(float2 pixel, float2 dimensions, float3 world, float3 geometric,
        float3 normal, float radius, float radius_pixels, ProbeIrradiance field,
        bool directional, out float3 covered_fraction)
{
    static const int sectors = 12;
    static const int steps = 5;
    const float bias = world_ray_bias(world);
    float4 result = 0.0;
    float3 total = 0.0;
    float3 covered = 0.0;
    const float3 right = normalize(float3(view_projection[0][0], view_projection[1][0], view_projection[2][0]));
    const float3 up = normalize(float3(view_projection[0][1], view_projection[1][1], view_projection[2][1]));
    const float3 view = surface_view_direction(world);
    [loop] for (int sector = 0; sector < sectors; ++sector)
    {
        const float angle = (float(sector) + 0.25) * (6.28318530718 / float(sectors));
        const float2 axis = float2(cos(angle), sin(angle));
        float horizon = 0.0;
        float4 bins = 0.0;
        // Stagger the quadratic radial samples across sectors. Keep the
        // pattern stable on still frames, even without temporal reconstruction.
        const float phase = 0.25 + 0.5 * frac(float(sector) * 0.618034);
        [loop] for (int step = 0; step < steps; ++step)
        {
            const float t = (float(step) + phase) / float(steps);
            const float2 point = floor(pixel + axis * (1.0 + t * t * radius_pixels)) + 0.5;
            if (any(point < 0.0) || any(point >= dimensions))
            {
                break;
            }
            const int3 texel = int3(int2(point), 0);
            const float depth = camera_depth.Load(texel);
            const float4 plane = geometric_normal.Load(texel);
            if (!(depth < 1.0 && dot(plane.xyz, plane.xyz) > 0.5))
            {
                continue;
            }
            const float3 offset = surface_position(point, depth, plane) - world;
            const float distance_squared = dot(offset, offset);
            if (!(distance_squared < radius * radius && dot(geometric, offset) > bias))
            {
                continue;
            }
            const float distance = sqrt(distance_squared);
            const float3 direction = offset / distance;
            const float elevation = saturate(dot(normal, direction));
            const float coverage = elevation * elevation;
            if (coverage <= horizon)
            {
                continue;
            }
            // A depth discontinuity or back-facing patch may hide farther
            // samples but cannot supply a reliable radiance in this direction.
            const float facing = smoothstep(0.02, 0.25, -dot(plane.xyz, direction));
            const float range = 1.0 - smoothstep(0.5 * radius, radius, distance);
            const float confidence = facing * range * border_confidence(point, dimensions);
            const float weight = (coverage - horizon) * confidence;
            if (directional)
            {
                // Exact fractional overlap with four equal cosine-measure
                // elevation bands. Rejected samples never remove a world term.
                const float4 index = float4(0, 1, 2, 3);
                bins += (saturate(coverage * 4.0 - index) - saturate(horizon * 4.0 - index)) * confidence;
            }
            horizon = coverage;
            result += float4(diffuse_source.Load(texel).rgb, 1.0) * weight;
        }
        if (directional)
        {
            // Intersect this screen-space slice with the tangent plane.
            const float3 radial = right * axis.x - up * axis.y;
            float3 tangent = cross(cross(view, radial), normal);
            if (dot(tangent, tangent) < 1e-10)
            {
                tangent = cross(normal, abs(normal.z) < 0.9 ? float3(0, 0, 1) : float3(0, 1, 0));
            }
            tangent = normalize(tangent);
            [unroll] for (int band = 0; band < 4; ++band)
            {
                const float height_squared = (float(band) + 0.5) * 0.25;
                const float3 direction = normal * sqrt(height_squared) + tangent * sqrt(1.0 - height_squared);
                const float3 estimate = directional_estimate(field, direction);
                total += estimate;
                covered += estimate * bins[band];
            }
        }
    }
    result /= float(sectors);
    // Normalize separately per channel to preserve integrated energy. For a
    // constant field this reduces to the geometric fraction on every channel.
    covered_fraction = directional ? saturate((covered + 1e-8 * result.a) / (total + 1e-8)) : float3(result.a);
    return result;
}

public float3 compose_screen_diffuse(float3 color, float2 pixel, float radius, float strength, bool show_weights, bool show_radiance)
{
    const int3 texel = int3(int2(pixel), 0);
    const float4 response = diffuse_response.Load(texel);
    const float depth = camera_depth.Load(texel);
    if (!(depth < 1.0 && any(response.rgb > 0.0)) || !composable_diffuse_indirect_enabled())
    {
        return show_weights || show_radiance ? float3(0.0) : color;
    }
    uint width, height;
    camera_depth.GetDimensions(width, height);
    const float2 dimensions = float2(width, height);
    const float4 geometry = geometric_normal.Load(texel);
    const float3 normal = shading_normal.Load(texel).xyz;
    if (!(dot(geometry.xyz, geometry.xyz) > 0.5 && dot(normal, normal) > 0.5))
    {
        return show_weights || show_radiance ? float3(0.0) : color;
    }
    const float3 world = surface_position(pixel, depth, geometry);
    const float projection_scale = length(float3(view_projection[0][1], view_projection[1][1], view_projection[2][1]));
    const float clip_w = camera_clip_distances.z != 0.0 ? 1.0 : camera_linear_depth(depth);
    const float radius_pixels = min(max(dimensions.x, dimensions.y), radius * projection_scale * dimensions.y * 0.5 / clip_w);
    const bool screen = strength > 0.0 && radius > 0.0;
    const bool directional = screen && probe_dimensions.w != 0u;
    ProbeIrradiance probes = probe_irradiance(world, geometry.xyz, directional);
    const float residual = (1.0 - probes.coverage) * response.a;
    const float3 baseline = diffuse_baseline(normalize(normal), probes.value, probes.coverage, response.a);
    if (directional && residual > 0.0)
    {
        // Fill unwritten or nonresident cells only. A valid black probe is
        // occluded, so its share never leaks through from the environment.
        [unroll] for (uint axis = 0u; axis < probe_axis_count; ++axis)
        {
            float3 basis = 0.0;
            basis[axis / 2u] = (axis & 1u) != 0u ? -1.0 : 1.0;
            probes.lobes[axis] += environment_diffuse(basis) * residual;
        }
    }
    float3 covered = 0.0;
    float4 bounce = 0.0;
    if (screen)
    {
        bounce = gather_diffuse(pixel, dimensions, world, normalize(geometry.xyz), normalize(normal),
                radius, radius_pixels, probes, directional, covered);
    }
    const float blend = saturate(strength) * border_confidence(pixel, dimensions);
    if (show_weights)
    {
        // Coverage, independent of tint and directional radiance.
        const float s = saturate(bounce.a * blend);
        return float3(s, (1.0 - s) * probes.coverage, (1.0 - s) * (1.0 - probes.coverage));
    }
    const float3 throughput = response.rgb * surface_atmosphere_transmittance(pixel, depth);
    const float3 delta = (bounce.rgb - baseline * covered) * blend;
    return max(0.0, show_radiance ? (baseline + delta) * throughput : color + delta * throughput);
}
