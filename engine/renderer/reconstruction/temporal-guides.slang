module temporal_guides;

// All guides share render resolution, before any display scaling. Depth is
// forward device Z (0 near, 1 clear), normals are signed world-space XYZ.
// Scene-linear RGB has unit pre-exposure. Alpha belongs to its producer:
// composited reactive coverage and path proposal IDs are not interchangeable.
//
// Motion is previous minus current in top-left UV, including both projection
// jitters. Z is the expected previous device depth. W means a correspondence
// exists, never that a history tap is visible or safe to reuse.
public bool guide_geometry_depth(float depth)
{
    return depth >= 0.0 && depth < 1.0;
}

public bool guide_valid_motion(float4 motion)
{
    return motion.w > 0.0 && all(isfinite(motion)) && guide_geometry_depth(motion.z);
}

public float device_depth_tolerance(float4x4 camera, float depth)
{
    // For d = A + B / view_z, (A - d) converts a relative view-depth tolerance to device depth.
    // Jitter changes x/y projection without changing the z/w relationship.
    const float3 clip_z = float3(camera[0] [2], camera[1] [2], camera[2] [2]);
    const float3 clip_w = float3(camera[0] [3], camera[1] [3], camera[2] [3]);
    const float scale = dot(clip_w, clip_w);
    if (scale <= 1e-6)
    {
        return 0.002; // Orthographic depth is linear.
    }
    const float projection_a = dot(clip_z, clip_w) / scale;
    return max(5e-7, 0.02 *(projection_a - depth));
}

public bool guide_accept_surface(uint4 surface, uint2 entity, float previous_depth, float tolerance)
{
    const float depth = asfloat(surface.x);
    return all(surface.yz == entity) && asfloat(surface.w) == 0.0 &&
           guide_geometry_depth(depth) && abs(depth - previous_depth) <= tolerance;
}

public float4 guide_surface_motion(float2 current_uv, float4 previous_clip)
{
    if (!(previous_clip.w > 0.0) || !all(isfinite(previous_clip)))
        return 0.0;
    const float3 previous_ndc = previous_clip.xyz / previous_clip.w;
    const float2 previous_uv = previous_ndc.xy * float2(0.5, -0.5) + 0.5;
    if (any(previous_uv < 0.0) || any(previous_uv >= 1.0) || !guide_geometry_depth(previous_ndc.z))
        return 0.0;
    return float4(previous_uv - current_uv, previous_ndc.z, 1.0);
}
