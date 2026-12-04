module probe_grid;

import frame.frame_data;

Texture2D<float4> diffuse_probe_atlas : register(t126);

public static const uint probe_axis_count = 6u;

public bool probe_grid_valid() {
    return probe_dimensions.w != 0u &&
           all(probe_dimensions.xyz >= 1u) && all(probe_dimensions.xyz <= 256u) &&
           probe_dimensions.x * probe_dimensions.y <= 16384u &&
           all(isfinite(probe_origin_spacing)) && isfinite(probe_controls.x) &&
           probe_origin_spacing.w > 0.0 && probe_controls.x > 0.0;
}

uint2 probe_texel(uint3 cell, uint axis) {
    return uint2(cell.x + cell.y * probe_dimensions.x, cell.z * probe_axis_count + axis);
}

float4 probe_lobe(uint3 cell, uint axis) {
    const float4 value = diffuse_probe_atlas.Load(int3(probe_texel(cell, axis), 0));
    return all(isfinite(value)) ? float4(max(value.rgb, 0.0), saturate(value.a)) : 0.0;
}

float4 probe_directional_lobes(uint3 cell, float3 direction) {
    const uint3 axis = uint3(direction.x < 0.0 ? 1u : 0u,
                             direction.y < 0.0 ? 3u : 2u,
                             direction.z < 0.0 ? 5u : 4u);
    const float3 weights = direction * direction;
    return probe_lobe(cell, axis.x) * weights.x +
           probe_lobe(cell, axis.y) * weights.y +
           probe_lobe(cell, axis.z) * weights.z;
}

// Returns E / pi, including the authored probe strength but no surface albedo or AO.
public float3 probe_irradiance(float3 world, float3 geometric_normal) {
    const float normal_squared = dot(geometric_normal, geometric_normal);
    if (!probe_grid_valid() || !all(isfinite(world)) ||
        !isfinite(probe_controls.y) || probe_controls.y <= 0.0 ||
        !isfinite(normal_squared) || normal_squared < 1e-12) {
        return 0.0;
    }
    uint width, height;
    diffuse_probe_atlas.GetDimensions(width, height);
    const uint3 dimensions = probe_dimensions.xyz;
    if (width != dimensions.x * dimensions.y || height != dimensions.z * probe_axis_count) {
        return 0.0;
    }

    const float3 normal = geometric_normal * rsqrt(normal_squared);
    const float spacing = probe_origin_spacing.w;
    const float3 grid_limit = float3(dimensions - 1u);
    const float3 original = (world - probe_origin_spacing.xyz) / spacing;
    if (any(original < 0.0) || any(original > grid_limit)) {
        return 0.0;
    }
    // Favor probes on the front side of the surface without sampling beyond the grid.
    const float3 coordinate = clamp(original + normal * 0.12, 0.0, grid_limit);
    const float3 coverage_position = world + normal * (0.12 * spacing);
    const uint3 base = uint3(floor(coordinate));
    const float3 fraction = frac(coordinate);
    float3 sum = 0.0;
    float weights = 0.0;
    [loop] for (uint corner = 0u; corner < 8u; ++corner) {
        const uint3 step = uint3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u);
        const float3 blend = lerp(1.0 - fraction, fraction, float3(step));
        const float trilinear = blend.x * blend.y * blend.z;
        if (trilinear <= 0.0) {
            continue;
        }
        const uint3 cell = min(base + step, dimensions - 1u);
        const float3 probe_position = probe_origin_spacing.xyz + float3(cell) * spacing;
        const float3 to_probe = probe_position - world;
        const float distance_squared = dot(to_probe, to_probe);
        const float facing = distance_squared > 1e-12 ? dot(normal, to_probe) * rsqrt(distance_squared) : 1.0;
        const float weight = trilinear * smoothstep(-0.2, 0.25, facing);
        if (weight <= 0.0) {
            continue;
        }
        const float3 offset = coverage_position - probe_position;
        const float distance = length(offset);
        const float3 probe_to_surface = distance > 1e-6 ? offset / distance : -normal;
        const float visibility_distance = probe_directional_lobes(cell, probe_to_surface).a * probe_controls.x;
        const float visibility = 1.0 - smoothstep(visibility_distance + 0.03 * spacing,
                                                  visibility_distance + 0.25 * spacing, distance);
        sum += probe_directional_lobes(cell, normal).rgb * (weight * visibility);
        // A set of occluded probes should go dark even if a little trilinear weight survives.
        weights += weight;
    }
    const float3 result = weights > 1e-8 ? (sum / weights) * probe_controls.y : float3(0.0);
    return all(isfinite(result)) ? result : float3(0.0);
}
