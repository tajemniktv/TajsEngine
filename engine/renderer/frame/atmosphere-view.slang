module atmosphere_view;

import frame.frame_data;
import emitters.environment;

// Below the base the medium is homogeneous. Above it the density is
// exp(-height / scale). Integrate the two pieces over the finite ray segment.
public float exponential_profile_column(float start_height, float end_height, float distance, float scale)
{
    const float lower = min(start_height, end_height);
    const float upper = max(start_height, end_height);
    if (upper <= 0.0)
    {
        return distance;
    }
    const float lower_above = max(0.0, lower);
    const float below_fraction = lower < 0.0 ? -lower / (upper - lower) : 0.0;
    const float span = (upper - lower_above) / scale;
    // At small span the float subtraction in 1 - exp(-span) loses digits.
    const float mean = span < 0.005 ? 1.0 - span * (0.5 - span / 6.0) : (1.0 - exp(-span)) / span;
    return distance * (below_fraction + (1.0 - below_fraction) * exp(-lower_above / scale) * mean);
}

public float3 compose_atmospheric_columns(float3 color, float3 aerial_depth, float fog_depth,
        float3 aerial_source, float3 fog_source)
{
    const float3 total = aerial_depth + fog_depth;
    const float3 transmission = exp(-total);
    // Homogenize the two source functions over the segment. Both species use
    // the same combined extinction, including where the profiles overlap.
    const float3 source = (aerial_depth * aerial_source + fog_depth * fog_source) / max(total, 1e-20);
    return color * transmission + source * (1.0 - transmission);
}

struct ViewAtmosphereColumns
{
    float3 aerial;
    float fog;
};

ViewAtmosphereColumns view_atmosphere_columns(float3 origin, float3 direction, float distance)
{
    ViewAtmosphereColumns columns = {};
    if (distance > 0.0 && aerial_controls.x > 0.0)
    {
        // The procedural environment stores the distant atmosphere. Reuse its
        // Rayleigh and aerosol coefficients for the local finite segment.
        const float span = min(distance, 100000.0);
        const float from = origin.y + aerial_controls.w;
        const float to = from + direction.y * span;
        const float air = exponential_profile_column(from, to, span, 8000.0) * aerial_controls.y;
        const float aerosol = exponential_profile_column(from, to, span, 1200.0) * aerial_controls.z;
        columns.aerial = aerial_controls.x * (air * float3(5.802e-6, 13.558e-6, 33.1e-6) + aerosol * 4.44e-6);
    }
    if (height_fog_controls.x > 0.0 && height_fog_controls.w > 0.0)
    {
        // A negative distance denotes a sky miss. Aerial attenuation is
        // already represented by the sky radiance lookup. Low fog still ends at its own cap.
        const float span = distance < 0.0 ? height_fog_controls.w : min(distance, height_fog_controls.w);
        const float from = origin.y - height_fog_controls.y;
        const float to = from + direction.y * span;
        columns.fog = height_fog_controls.x * exponential_profile_column(from, to, span, height_fog_controls.z);
    }
    return columns;
}

public float3 view_atmosphere(float3 color, float3 origin, float3 direction, float distance)
{
    const ViewAtmosphereColumns columns = view_atmosphere_columns(origin, direction, distance);
    if (!(any(columns.aerial > 0.0) || columns.fog > 0.0))
    {
        return color;
    }
    const float3 atmospheric_direction = normalize(float3(direction.x, max(direction.y, 0.01), direction.z));
    const float3 aerial_source = any(columns.aerial > 0.0) ? environment_radiance(atmospheric_direction) : float3(0.0);
    const float3 fog_source = columns.fog > 0.0 ? environment_diffuse(float3(0.0, 1.0, 0.0)) : float3(0.0);
    return compose_atmospheric_columns(color, columns.aerial, columns.fog, aerial_source, fog_source);
}

public float3 view_world_position(float2 pixel, float depth)
{
    const float2 ndc = pixel * surface_controls.xy * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 world = mul(float4(ndc, depth, 1.0), surface_inverse_view_projection);
    return world.xyz / world.w;
}

float3 view_atmosphere_origin(float2 pixel)
{
    return camera_clip_distances.z != 0.0 ? view_world_position(pixel, 0.0) : camera_position.xyz;
}

public float3 apply_surface_atmosphere(float3 color, float2 pixel, float3 world)
{
    if (aerial_controls.x == 0.0 && height_fog_controls.x == 0.0)
    {
        return color;
    }
    const float3 origin = view_atmosphere_origin(pixel);
    const float3 segment = world - origin;
    const float distance = length(segment);
    return distance > 0.0 ? view_atmosphere(color, origin, segment / distance, distance) : color;
}

public float3 surface_atmosphere_transmittance(float2 pixel, float depth)
{
    if ((aerial_controls.x == 0.0 && height_fog_controls.x == 0.0) || depth >= 1.0)
    {
        return 1.0;
    }
    const float3 origin = view_atmosphere_origin(pixel);
    const float3 segment = view_world_position(pixel, depth) - origin;
    const float distance = length(segment);
    if (!(distance > 0.0))
    {
        return 1.0;
    }
    const ViewAtmosphereColumns columns = view_atmosphere_columns(origin, segment / distance, distance);
    return exp(-(columns.aerial + columns.fog));
}
