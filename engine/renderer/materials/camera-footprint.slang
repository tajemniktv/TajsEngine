module camera_footprint;

// A primary pixel on a known evaluated triangle. Clip positions include
// the active camera jitter. Pixel centers are in internal render pixels.
// The unnormalized barycentric numerators are affine in screen space.
public struct CameraFootprint
{
    public float3 area;
    public float3 step_x;
    public float3 step_y;
    public float3 weight;
};

public bool camera_footprint(float4 a, float4 b, float4 c, float2 pixel,
        float2 inverse_size, out CameraFootprint footprint)
{
    footprint = {};
    const float2 ndc = pixel * inverse_size * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float3 clip_w = float3(a.w, b.w, c.w);
    const float3 plane_x = float3(a.x, b.x, c.x) - ndc.x * clip_w;
    const float3 plane_y = float3(a.y, b.y, c.y) - ndc.y * clip_w;
    // No divide by individual W. A triangle can cross the eye plane.
    const float3 area = cross(plane_x, plane_y);
    const float total = area.x + area.y + area.z;
    if (abs(total) <= 1e-30 || !isfinite(total))
        return false;
    footprint.area = area;
    footprint.weight = area / total;
    footprint.step_x = cross(-2.0 * inverse_size.x * clip_w, plane_y);
    footprint.step_y = cross(plane_x, 2.0 * inverse_size.y * clip_w);
    return true;
}

public float3 camera_quad_delta(float3 area, float3 step, uint lane)
{
    // Evaluate both lanes of this triangle, even when its neighbor in the
    // visibility image belongs to a different surface. Factoring the quotient
    // difference preserves gradients when the UVs have a large common offset.
    const float3 first = area - float(lane) * step;
    const float first_sum = first.x + first.y + first.z;
    const float step_sum = step.x + step.y + step.z;
    const float second_sum = first_sum + step_sum;
    if (abs(first_sum) > 1e-30 && abs(second_sum) > 1e-30 && isfinite(first_sum) && isfinite(second_sum))
    {
        const float3 delta = (step - first * (step_sum / first_sum)) / second_sum;
        if (all(isfinite(delta)))
            return delta;
    }
    // A helper ray can be parallel to this plane while the visible
    // center is well defined. Use the local quotient-rule derivative.
    const float center_sum = area.x + area.y + area.z;
    return (step - area * (step_sum / center_sum)) / center_sum;
}

// A known triangle plane is not proof of coverage. Clients integrating
// a pixel must also check clip depth, boundaries and other occluders.
public bool camera_sample(CameraFootprint footprint, float2 offset, out float3 weight)
{
    const float3 area = footprint.area + offset.x * footprint.step_x + offset.y * footprint.step_y;
    const float total = area.x + area.y + area.z;
    weight = 0.0;
    if (abs(total) <= 1e-30 || !isfinite(total))
        return false;
    weight = area / total;
    return all(isfinite(weight));
}
