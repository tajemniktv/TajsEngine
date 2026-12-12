module surface_visibility;

import frame.frame_data;
import transport.ray_query;
import shadows.directional_cascades;
import emitters.lights;

public float directional_surface_visibility(float3 world, float3 normal, uint trace_shadows,
        uint filter_mode, float filter_scale, float3 smooth_normal = float3(0.0))
{
    if (!composable_shadows_enabled() || !directional_shadows_enabled())
    {
        return 1.0;
    }
    const float side = dot(normal, direction_to_light.xyz) < 0.0 ? -1.0 : 1.0;
    const float ray_weight = shadow_ray_weight(world, trace_shadows);
    bool covered = false;
    float map_visibility = 1.0;
    if (ray_weight < 1.0)
    {
        // A smooth surface can bend across the shadow kernel. At a shared edge
        // the interpolated normal roughly bisects the neighboring face normals.
        const float bend = saturate(2.0 * length(cross(normal, smooth_normal)));
        map_visibility = directional_visibility(world, side * normal, filter_mode, filter_scale, bend, covered);
    }
    if (trace_shadows == 0u || (covered && ray_weight == 0.0))
    {
        return map_visibility;
    }
    const float bias = world_ray_bias(world);
    const bool occluded = ray_shadowed(world + (side * normal + direction_to_light.xyz) * bias,
            direction_to_light.xyz, 0.0, 3.402823e38);
    return lerp(map_visibility, occluded ? 0.0 : 1.0, covered ? ray_weight : 1.0);
}
