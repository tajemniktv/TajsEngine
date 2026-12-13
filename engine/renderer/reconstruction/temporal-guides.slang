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
