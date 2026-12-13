module probe_grid;

import frame.frame_data;

Texture2D<float4> diffuse_probe_atlas : register(t126);

struct ProbeStamp
{
    int3 coordinate;
    uint valid;
};

StructuredBuffer<ProbeStamp> diffuse_probe_cells : register(t131);

public static const uint probe_axis_count = 6u;
public static const uint probe_grid_side = 8u;
public static const uint probe_cells_per_volume = 512u;
public static const uint probe_volume_count = 2u;
public static const uint probe_cell_count = probe_cells_per_volume * probe_volume_count;
public static const uint probe_atlas_width = 64u;
public static const uint probe_atlas_height = 96u;

public bool probe_grid_valid()
{
    if (probe_dimensions.w == 0u || any(probe_dimensions.xyz != probe_grid_side) ||
            !all(isfinite(probe_origin_spacing)) || !isfinite(probe_controls.x) ||
            probe_origin_spacing.w <= 0.0 || probe_controls.x <= 0.0)
    {
        return false;
    }
    uint count, stride;
    diffuse_probe_cells.GetDimensions(count, stride);
    if (count != probe_cell_count + 1u || stride != 16u)
    {
        return false;
    }
    const uint volume = diffuse_probe_cells[0].valid;
    return volume > 0u && volume <= probe_volume_count;
}

uint probe_cell_slot(int3 coordinate, uint volume)
{
    const uint3 cell = asuint(coordinate) & (probe_grid_side - 1u);
    return volume * probe_cells_per_volume + (cell.z * probe_grid_side + cell.y) * probe_grid_side + cell.x;
}

uint2 probe_texel(uint slot, uint axis)
{
    return uint2(slot % probe_atlas_width, (slot / probe_atlas_width) * probe_axis_count + axis);
}

float4 probe_lobe(uint slot, uint axis)
{
    const float4 value = diffuse_probe_atlas.Load(int3(probe_texel(slot, axis), 0));
    return all(isfinite(value)) ? float4(max(value.rgb, 0.0), saturate(value.a)) : 0.0;
}

float4 probe_directional_lobes(uint slot, float3 direction)
{
    const uint3 axis = uint3(direction.x < 0.0 ? 1u : 0u,
            direction.y < 0.0 ? 3u : 2u,
            direction.z < 0.0 ? 5u : 4u);
    const float3 weights = direction * direction;
    return probe_lobe(slot, axis.x) * weights.x +
    probe_lobe(slot, axis.y) * weights.y +
    probe_lobe(slot, axis.z) * weights.z;
}

public struct ProbeIrradiance
{
    // Irradiance E / pi already weighted by coverage and the authored strength.
    public float3 value;
    // Valid, occluded cells still contribute coverage: occlusion must stay dark.
    public float coverage;
    // Optional six signed-axis estimates for directional screen replacement.
    // All lobes use the same validated corners and visibility as the receiver.
    public float3 lobes[probe_axis_count];
};

public ProbeIrradiance probe_irradiance(float3 world, float3 geometric_normal, bool directional = false)
{
    ProbeIrradiance result = {};
    const float normal_squared = dot(geometric_normal, geometric_normal);
    if (!probe_grid_valid() || !all(isfinite(world)) ||
            !isfinite(probe_controls.y) || probe_controls.y < 0.0 ||
            !isfinite(normal_squared) || normal_squared < 1e-12)
    {
        return result;
    }
    uint width, height;
    diffuse_probe_atlas.GetDimensions(width, height);
    if (width != probe_atlas_width || height != probe_atlas_height)
    {
        return result;
    }

    const ProbeStamp header = diffuse_probe_cells[0];
    const uint volume = header.valid - 1u;
    const float3 normal = geometric_normal * rsqrt(normal_squared);
    const float spacing = probe_origin_spacing.w;
    const float3 grid_limit = float3(probe_grid_side - 1u);
    const float3 original = (world - probe_origin_spacing.xyz) / spacing;
    const float3 edge = min(original + 0.5, grid_limit + 0.5 - original);
    const float window = smoothstep(0.0, 1.0, min(edge.x, min(edge.y, edge.z)));
    if (!(window > 0.0))
    {
        return result;
    }
    // Favor probes on the front side of the surface without sampling beyond the grid.
    const float3 coordinate = clamp(original + normal * 0.12, 0.0, grid_limit);
    const float3 coverage_position = world + normal * (0.12 * spacing);
    const uint3 base = uint3(floor(coordinate));
    const float3 fraction = frac(coordinate);
    float3 sum = 0.0;
    float weights = 0.0;
    float valid_weights = 0.0;
    [loop] for (uint corner = 0u; corner < 8u; ++corner)
    {
        const uint3 step = uint3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u);
        const float3 blend = lerp(1.0 - fraction, fraction, float3(step));
        const float trilinear = blend.x * blend.y * blend.z;
        if (trilinear <= 0.0)
        {
            continue;
        }
        const uint3 cell = min(base + step, probe_grid_side - 1u);
        const int3 world_cell = header.coordinate + int3(cell);
        const float3 probe_position = (float3(world_cell) + 0.5) * spacing;
        const float3 to_probe = probe_position - world;
        const float distance_squared = dot(to_probe, to_probe);
        const float facing = distance_squared > 1e-12 ? dot(normal, to_probe) * rsqrt(distance_squared) : 1.0;
        const float weight = trilinear * smoothstep(-0.2, 0.25, facing);
        if (weight <= 0.0)
        {
            continue;
        }
        weights += weight;
        const uint slot = probe_cell_slot(world_cell, volume);
        const ProbeStamp stamp = diffuse_probe_cells[slot + 1u];
        if (stamp.valid == 0u || any(stamp.coordinate != world_cell))
        {
            // Unwritten and overwritten toroidal cells retain their environment fallback.
            continue;
        }
        valid_weights += weight;
        const float3 offset = coverage_position - probe_position;
        const float distance = length(offset);
        const float3 probe_to_surface = distance > 1e-6 ? offset / distance : -normal;
        const float visibility_distance = probe_directional_lobes(slot, probe_to_surface).a * probe_controls.x;
        const float visibility = 1.0 - smoothstep(visibility_distance + 0.03 * spacing,
                visibility_distance + 0.25 * spacing, distance);
        if (directional)
        {
            [unroll] for (uint axis = 0u; axis < probe_axis_count; ++axis)
            {
                result.lobes[axis] += probe_lobe(slot, axis).rgb * (weight * visibility);
            }
        }
        else
        {
            sum += probe_directional_lobes(slot, normal).rgb * (weight * visibility);
        }
    }
    if (weights > 1e-8)
    {
        if (directional)
        {
            sum = result.lobes[normal.x < 0.0 ? 1 : 0] * (normal.x * normal.x) +
                  result.lobes[normal.y < 0.0 ? 3 : 2] * (normal.y * normal.y) +
                  result.lobes[normal.z < 0.0 ? 5 : 4] * (normal.z * normal.z);
            [unroll] for (uint axis = 0u; axis < probe_axis_count; ++axis)
            {
                result.lobes[axis] = result.lobes[axis] * (probe_controls.y * window / weights);
            }
        }
        const float3 irradiance = (sum / weights) * probe_controls.y;
        if (all(isfinite(irradiance)))
        {
            // Fade both terms together so leaving the resident neighborhood restores
            // environment diffuse continuously instead of exposing a hard cache edge.
            result.value = irradiance * window;
            result.coverage = saturate(valid_weights / weights) * window;
        }
    }
    return result;
}
