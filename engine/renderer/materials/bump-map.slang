module bump_map;

import materials.material_sampling;

// Differentiate the normalized, face-oriented shading normal. Vertex normals
// need not have unit length after interpolation or nonuniform world transforms.
public float3 bump_normal_derivative(float3 source, float3 derivative, float3 facing_normal)
{
    const float squared_length = dot(source, source);
    if (squared_length <= 1e-20 || !isfinite(squared_length)) { return 0.0; }
    const float inverse_length = rsqrt(squared_length);
    const float3 normal = source * inverse_length;
    const float orientation = dot(normal, facing_normal) >= 0.0 ? 1.0 : -1.0;
    return (derivative - normal * dot(normal, derivative)) * (inverse_length * orientation);
}

// x/y may be screen coordinates (raster/VisBuffer) or barycentrics (rays).
// Inverting their image-coordinate Jacobian recovers metres per texture UV;
// normalized mesh tangents cannot supply this metric on scaled or stretched UVs.
public float3 material_bump_normal(uint binding, float scale, float2 uv, float3 normal,
        float3 world_x, float3 world_y, float3 normal_x, float3 normal_y, float2 uv_x, float2 uv_y)
{
    if (binding == 0u || scale == 0.0) { return normal; }
    const float determinant = uv_x.x * uv_y.y - uv_x.y * uv_y.x;
    if (!isfinite(determinant) || abs(determinant) < 1e-20) { return normal; }
    float3 dpdu = (world_x * uv_y.y - world_y * uv_x.y) / determinant;
    float3 dpdv = (world_y * uv_x.x - world_x * uv_y.x) / determinant;
    const float3 dndu = (normal_x * uv_y.y - normal_y * uv_x.y) / determinant;
    const float3 dndv = (normal_y * uv_x.x - normal_x * uv_y.x) / determinant;
    // Preserve smooth shading for a flat height map: the shading surface's
    // differential frame lies in the plane of its interpolated normal.
    dpdu -= normal * dot(normal, dpdu);
    dpdv -= normal * dot(normal, dpdv);
    const float2 step = material_texture_texel_size(binding);
    const float height = scale * sample_material_height(binding, uv);
    const float dhdu = scale * (sample_material_height(binding, uv + float2(step.x, 0.0)) -
            sample_material_height(binding, uv - float2(step.x, 0.0))) / (2.0 * step.x);
    const float dhdv = scale * (sample_material_height(binding, uv + float2(0.0, step.y)) -
            sample_material_height(binding, uv - float2(0.0, step.y))) / (2.0 * step.y);
    // Differentiate p'(u,v) = p(u,v) + h(u,v)n(u,v), including the curvature terms.
    const float3 displaced_u = dpdu + dhdu * normal + height * dndu;
    const float3 displaced_v = dpdv + dhdv * normal + height * dndv;
    const float3 bumped = cross(displaced_u, displaced_v);
    const float squared_length = dot(bumped, bumped);
    if (!isfinite(squared_length) || squared_length <= 1e-20) { return normal; }
    return bumped * ((dot(bumped, normal) >= 0.0 ? 1.0 : -1.0) * rsqrt(squared_length));
}
