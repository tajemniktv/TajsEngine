module frame_data;

public cbuffer Frame : register(b0)
{
    public row_major float4x4 view_projection;
    public row_major float4x4 light_view_projection;
    public float4 direction_to_light;
    public float4 camera_position;
    public float reflection_distance;
    public float4 environment_controls;
    public uint4 path_options;
    public float4 ambient_controls;
    public row_major float4x4 previous_view_projection;
    public float4 temporal_controls;
    public float4 probe_origin_spacing;
    public uint4 probe_dimensions;
    public float4 probe_controls;
    public float4 camera_clip_distances;
    public row_major float4x4 previous_surface_view_projection;
    public float4 surface_controls; // inverse viewport dimensions, previous raster view valid, reserved
    public row_major float4x4 surface_inverse_view_projection;
};

public float world_ray_bias(float3 position)
{
    const float position_scale = max(max(abs(position.x), abs(position.y)), abs(position.z));
    const float scene_bias = clamp(camera_clip_distances.x * 0.005, 0.000001, 0.00025);
    return max(scene_bias, position_scale * 0.00000025);
}

public Texture2D<float4> pass_input : register(t0);
public SamplerState point_clamp : register(s0);
