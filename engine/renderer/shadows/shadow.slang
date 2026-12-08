import frame.frame_data;
import frame.raster_surface;
import materials.surface_eval;
import shadows.directional_cascades;
import materials.material_sampling;
import materials.material_layers;
import emitters.lights;

cbuffer ShadowFilter : register(b1)
{
    float filter_scale;
};

Surface ShadowVertex(Vertex input)
{
    Surface surface = instance_surface(input, false);
    surface.position = mul(float4(surface.world, 1.0), light_view_projection);
    return surface;
}

void ShadowCoverage(Surface input, bool front_face : SV_IsFrontFace)
{
    require_coverage(input, front_face);
    if (material_is_blended(surface_layers(input)))
    {
        const float opacity = saturate(input.color_opacity.w * sample_alpha(input.textures.x,
                texture_uv(input.textures.x, input.uv)));
        const uint2 pixel = uint2(input.position.xy);
        // Stable stochastic coverage lets a filtered shadow preserve fractional opacity.
        if (opacity <= coverage_sample(pixel.x ^ coverage_hash(pixel.y)))
        {
            discard;
        }
    }
}

float HardVisibility(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    if (!directional_shadows_enabled())
    {
        return 1.0;
    }
    const float3 normal = material_geometric_normal(input, front_face);
    return dot(normal, direction_to_light.xyz) <= 0.0 ? 0.0 : directional_visibility(input.world, normal, 0u, filter_scale);
}

float FilteredVisibility(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    if (!directional_shadows_enabled())
    {
        return 1.0;
    }
    const float3 normal = material_geometric_normal(input, front_face);
    return dot(normal, direction_to_light.xyz) <= 0.0 ? 0.0 : directional_visibility(input.world, normal, 1u, filter_scale);
}
