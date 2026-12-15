module frame_data;

public cbuffer Frame : register(b0)
{
    public row_major float4x4 view_projection;
    public row_major float4x4 light_view_projection;
    public float4 direction_to_light;
    public float4 camera_position;
    public float reflection_distance;
    public uint material_descriptor_base;
    public uint material_sampler_base;
    // Bits 0..4 control shadows off, diffuse off, deferred local shadows,
    // fine directional pages and specular weights. Bits 5 and 6 select the
    // receiver light lists and world-space proposals. Bit 7 records raw probe diffuse.
    public uint composable_controls;
    public float4 environment_controls;
    public uint4 path_options;
    public float4 ambient_controls;
    public row_major float4x4 previous_view_projection;
    public float4 temporal_controls;
    public float4 probe_origin_spacing;
    public uint4 probe_dimensions;
    public float4 probe_controls;
    public float4 camera_clip_distances; // near, far, orthographic, reflected camera Y
    public row_major float4x4 previous_surface_view_projection;
    public float4 surface_controls; // inverse viewport dimensions, previous raster view valid, reserved
    public row_major float4x4 surface_inverse_view_projection;
    public float4 environment_rotation;
    public float4 environment_irradiance[9];
    public float4 camera_medium_absorption; // sigma_a (m^-1), HG anisotropy
    public float4 camera_medium_scattering; // sigma_s (m^-1), explicit scene boundaries
    public float4 sky_sun_direction; // World direction
    public float4 sky_sun_radiance;
    public float4 sky_moon_direction_phase; // World direction, illuminated fraction
    public float4 sky_moon_radiance;
    public float4 sky_cloud_controls; // Coverage, altitude, observer altitude, drift in noise cells
    public float4 sky_night_controls; // Twilight weight, star intensity, procedural sky, night exposure scale
    public float4 aerial_controls; // strength, Rayleigh density, Mie density, reference altitude in meters
    public float4 height_fog_controls; // extinction per meter, base height, scale height, distance cap
    public float4 shadow_blend_controls; // world camera forward, full map depth in meters (zero outside the depth blend)
    public uint4 local_shadow_deferred[16]; // 2048 local atlas slices, one bit each
    public uint4 local_shadow_missing[16]; // no admitted map or ray replacement
    public float4 sky_medium; // Mie g, ozone, multiple scattering, solar altitude sine
    public float4 sky_ground;
    public float4 sky_solar_flux;
    public float4 sky_lunar_flux;
    public uint4 indirect_work; // x reflection slots, y first slot, z viewport pixels, w flags (retain, redistribute, mask, protected parity)
};

public float shadow_ray_weight(float3 world, uint trace_shadows)
{
    if (trace_shadows == 0u)
    {
        return 0.0;
    }
    const float end = shadow_blend_controls.w;
    if (end <= 0.0)
    {
        return 1.0;
    }
    // View depth keeps the transition planar, including for orthographic cameras.
    const float depth = dot(world - camera_position.xyz, shadow_blend_controls.xyz);
    return 1.0 - smoothstep(0.8 * end, end, depth);
}

public bool composable_shadows_enabled()
{
    return (composable_controls & 1u) == 0u;
}

public bool composable_diffuse_indirect_enabled()
{
    return (composable_controls & 2u) == 0u;
}

// All primary providers use the same projected near plane. Far zero denotes
// an infinite perspective projection; orthographic depth is affine.
public float camera_linear_depth(float depth)
{
    if (camera_clip_distances.z != 0.0)
        return lerp(camera_clip_distances.x, camera_clip_distances.y, depth);
    if (camera_clip_distances.y == 0.0)
        return camera_clip_distances.x / max(1.0 - depth, 1e-8);
    return camera_clip_distances.x * camera_clip_distances.y /
        max(camera_clip_distances.y - depth * (camera_clip_distances.y - camera_clip_distances.x), 1e-8);
}

public float3 surface_view_direction(float3 world)
{
    if (camera_clip_distances.z != 0.0)
    {
        return -normalize(float3(view_projection[0][2], view_projection[1][2], view_projection[2][2]));
    }
    return normalize(camera_position.xyz - world);
}

public void camera_primary_ray(float2 uv, row_major float4x4 centered_inverse_projection,
        out float3 origin, out float3 direction, out float near_distance, out float far_distance)
{
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 a = mul(float4(ndc, 0.0, 1.0), centered_inverse_projection);
    const float4 b = mul(float4(ndc, 0.5, 1.0), centered_inverse_projection);
    const float3 near_point = a.xyz / a.w;
    direction = normalize(b.xyz / b.w - near_point);
    if (camera_clip_distances.z != 0.0)
    {
        origin = camera_position.xyz + near_point;
        near_distance = 0.0;
        far_distance = camera_clip_distances.y - camera_clip_distances.x;
    }
    else
    {
        origin = camera_position.xyz;
        near_distance = length(near_point);
        far_distance = camera_clip_distances.y > 0.0 ?
            near_distance * (camera_clip_distances.y / camera_clip_distances.x) : 3.402823466e+38;
    }
}

// A perspective depth sample loses precision quadratically with distance.
// Save the signed distance from that reconstruction to the actual triangle
// in the spare half-float normal channel. Both passes use the same pixel center
// and arithmetic so their residual stays small even on distant slopes.
float3 depth_position(float2 pixel, float depth)
{
    precise float2 ndc = pixel * surface_controls.xy * float2(2.0, -2.0) + float2(-1.0, 1.0);
    precise float4 world = mul(float4(ndc, depth, 1.0), surface_inverse_view_projection);
    precise float3 position = world.xyz / world.w;
    return position;
}

public float4 surface_geometry(float3 normal, float3 world, float2 pixel, float depth)
{
    const float correction = dot(world - depth_position(pixel, depth), normal);
    return float4(normal, isfinite(correction) ? clamp(correction, -65504.0, 65504.0) : 0.0);
}

public float3 surface_position(float2 pixel, float depth, float4 geometry)
{
    return depth_position(pixel, depth) + normalize(geometry.xyz) * geometry.w;
}

// All interactive offsets must clear position quantization. The minimum
// offset comes from the footprint of the receiver or the sampling grid.
public float world_ray_bias(float3 position, float minimum)
{
    const float position_scale = max(max(abs(position.x), abs(position.y)), abs(position.z));
    return max(minimum, position_scale * 0.00000025);
}

public float world_ray_bias(float3 position)
{
    return world_ray_bias(position, clamp(camera_clip_distances.x * 0.005, 0.000001, 0.00025));
}

public Texture2D<float4> pass_input : register(t0);
public SamplerState point_clamp : register(s0);

// Match FrameOptions::contribution_mask and the execution flags packed by Renderer.
public bool direct_diffuse_enabled() { return (composable_controls & (1u << 8u)) == 0u; }
public bool direct_specular_enabled() { return (composable_controls & (1u << 9u)) == 0u; }
public bool surface_emission_enabled() { return (composable_controls & (1u << 10u)) == 0u; }
public bool specular_indirect_enabled() { return (composable_controls & (1u << 11u)) == 0u; }
public bool environment_lighting_enabled() { return (composable_controls & (1u << 12u)) == 0u; }
public bool visible_background_enabled() { return (composable_controls & (1u << 13u)) == 0u; }
public bool transmission_enabled() { return (composable_controls & (1u << 14u)) == 0u; }
public bool participating_media_enabled() { return (composable_controls & (1u << 15u)) == 0u; }
public bool analytic_lighting_enabled() { return (composable_controls & (1u << 16u)) == 0u; }
public bool screen_diffuse_source_enabled() { return (composable_controls & (1u << 17u)) != 0u; }
public bool separate_reflection_source() { return (composable_controls & (1u << 18u)) != 0u; }
