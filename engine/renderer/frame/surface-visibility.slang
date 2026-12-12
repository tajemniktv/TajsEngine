module surface_visibility;

import frame.frame_data;
import transport.ray_query;
import shadows.directional_cascades;
import emitters.lights;

public float directional_surface_visibility(float3 world, float3 normal, uint trace_shadows,
        uint filter_mode, float filter_scale)
{
    if (!composable_shadows_enabled() || !directional_shadows_enabled())
    {
        return 1.0;
    }
    const float side = dot(normal, direction_to_light.xyz) < 0.0 ? -1.0 : 1.0;
    if (trace_shadows != 0u)
    {
        const float bias = world_ray_bias(world);
        return ray_shadowed(world + (side * normal + direction_to_light.xyz) * bias,
                direction_to_light.xyz, 0.0, 3.402823e38) ? 0.0 : 1.0;
    }
    return directional_visibility(world, side * normal, filter_mode, filter_scale);
}
