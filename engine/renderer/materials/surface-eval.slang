module surface_eval;

import frame.frame_data;
import frame.raster_surface;
import materials.material_sampling;
import materials.material_layers;
import materials.bump_map;
import materials.pbr;

// Camera emission and light arriving at another receiver have independent
// owners. Preserve the source when screen tracing needs a hidden emitter.
public bool lighting_needs_emission()
{
    return surface_emission_enabled() || screen_diffuse_source_enabled() || separate_reflection_source();
}

public void require_coverage(Coverage input, bool front_face)
{
    if ((input.flags & 4u) != 0u)
    {
        discard;
    }
    const bool front = (input.flags & 1u) == 0u ? front_face : !front_face;
    if (!front && (input.flags & 2u) == 0u)
    {
        discard;
    }
    const float cutoff = input.cutoff;
    if (cutoff > 0.0 &&
            sample_alpha(input.texture_index, texture_uv(input.texture_index,
                            input.uv)) * input.opacity < cutoff)
    {
        discard;
    }
}

// Separate overlapping placements and faces within one placement. Nest
// the dimensions so matching placement and triangle numbers cannot cancel.
public void require_sampled_coverage(Coverage input, uint primitive, uint sample_index)
{
    if (coverage_blended(input))
    {
        const float opacity = saturate(input.opacity * sample_alpha(input.texture_index,
                texture_uv(input.texture_index, input.uv)));
        const uint2 pixel = uint2(input.position.xy);
        const uint placement = advanced_materials[input.source_row].coverage_seed;
        const uint face = coverage_hash(primitive ^ coverage_hash(placement));
        const uint seed = pixel.x ^ coverage_hash(pixel.y ^ coverage_hash(sample_index ^ face));
        if (opacity <= coverage_sample(seed))
        {
            discard;
        }
    }
}

public void require_primary_coverage(Coverage input, bool front_face, uint primitive)
{
    require_coverage(input, front_face);
    if (surface_controls.w != 0.0)
        require_sampled_coverage(input, primitive, path_options.x + 1u);
}

public void require_coverage(Surface input, bool front_face)
{
    require_coverage(surface_coverage(input), front_face);
}

public struct EvaluatedMaterial
{
    public float3 base_color;
    public float roughness;
    public float metallic;
    public float ao;
    public float3 emission;
    public float3 normal;
    public PbrSurface pbr;
};

public struct SurfaceDerivatives
{
    public float3 world_x;
    public float3 world_y;
    public float3 normal_x;
    public float3 normal_y;
    public float4 uv_x;
    public float4 uv_y;
    public bool explicit_gradients;
};

public SurfaceDerivatives raster_derivatives(Surface input)
{
    SurfaceDerivatives result;
    result.world_x = ddx(input.world);
    result.world_y = ddy(input.world);
    result.normal_x = ddx(input.normal);
    result.normal_y = ddy(input.normal);
    result.uv_x = ddx(input.uv);
    result.uv_y = ddy(input.uv);
    result.explicit_gradients = false;
    return result;
}

LayerCoordinates surface_coordinates(Surface input, SurfaceDerivatives derivatives)
{
    return material_coordinates(input.uv, false, derivatives.uv_x, derivatives.uv_y, derivatives.explicit_gradients);
}

public float3 material_vertex_normal(Surface input, bool front_face, SurfaceDerivatives derivatives)
{
    const bool front = input.orientation >= 0.0 ? front_face : !front_face;
    const float squared_length = dot(input.normal, input.normal);
    if (squared_length > 1e-20 && isfinite(squared_length))
    {
        // Procedural caps and sides share authored outward normals despite mixed winding.
        return input.normal * ((front || input.emissive_sided.y == 2u ? 1.0 : -1.0) * rsqrt(squared_length));
    }
    // Screen derivatives carry projection handedness, not triangle winding.
    // Face the viewer directly, even on a two-sided back face or reflected film.
    const float3 face = cross(derivatives.world_x, derivatives.world_y);
    const float area = dot(face, face);
    if (!(area > 1e-20) || !isfinite(area))
    {
        return float3(0.0, 1.0, 0.0);
    }
    return face * ((dot(face, surface_view_direction(input.world)) >= 0.0 ? 1.0 : -1.0) * rsqrt(area));
}

public float3 material_vertex_normal(Surface input, bool front_face)
{
    return material_vertex_normal(input, front_face, raster_derivatives(input));
}

float3 material_bumped_normal(Surface input, bool front_face, SurfaceDerivatives derivatives)
{
    const float3 normal = material_vertex_normal(input, front_face, derivatives);
    const GpuAdvancedMaterial advanced = advanced_materials[input.source_row];
    const uint binding = advanced.scatter_maps.w;
    // Height follows the authored surface, even when a two-sided material is
    // viewed from behind. Only the final shading normal changes its facing.
    const float orientation = dot(input.normal, normal) >= 0.0 ? 1.0 : -1.0;
    return material_bump_normal(binding, advanced.scatter_retroreflection.w * orientation,
            transform_texture_uv(binding, texture_uv(binding, input.uv)), normal,
            derivatives.world_x, derivatives.world_y,
            bump_normal_derivative(input.normal, derivatives.normal_x, normal),
            bump_normal_derivative(input.normal, derivatives.normal_y, normal),
            texture_uv_gradient(binding, texture_uv(binding, derivatives.uv_x)),
            texture_uv_gradient(binding, texture_uv(binding, derivatives.uv_y)));
}

public float3 material_geometric_normal(Surface input, bool front_face, SurfaceDerivatives derivatives)
{
    const float3 vertex = material_vertex_normal(input, front_face, derivatives);
    const float3 face = cross(derivatives.world_x, derivatives.world_y);
    const float squared_length = dot(face, face);
    if (squared_length <= 1e-20 || !isfinite(squared_length))
    {
        return vertex;
    }
    // Screen derivatives recover the triangle plane, including for smooth meshes.
    // Its orientation still follows the material's authored/two-sided convention.
    return face * ((dot(face, vertex) >= 0.0 ? 1.0 : -1.0) * rsqrt(squared_length));
}

public float3 material_geometric_normal(Surface input, bool front_face)
{
    return material_geometric_normal(input, front_face, raster_derivatives(input));
}

public float4 material_tangent_frame(Surface input, float3 normal, uint binding,
        bool use_supplied_tangent, SurfaceDerivatives derivatives)
{
    if (use_supplied_tangent && input.tangent.w != 0.0 && material_accepts_tangent(binding, surface_layers(input)))
    {
        return material_supplied_frame(normal, input.tangent);
    }
    return material_uv_frame(normal, binding, derivatives.world_x, derivatives.world_y,
            derivatives.uv_x, derivatives.uv_y);
}

float3 mapped_normal(Surface input, float3 normal, uint binding, float scale,
        bool use_supplied_tangent, SurfaceDerivatives derivatives)
{
    if (binding == 0u)
    {
        return normal;
    }
    const float4 frame = material_tangent_frame(input, normal, binding, use_supplied_tangent, derivatives);
    return material_normal_map(normal, frame, binding, scale, surface_coordinates(input, derivatives));
}

float3 mapped_normal(Surface input, float3 normal, uint binding, float scale, bool use_supplied_tangent)
{
    return mapped_normal(input, normal, binding, scale, use_supplied_tangent, raster_derivatives(input));
}

float3 visible_material_normal(Surface input, bool front_face, SurfaceDerivatives derivatives, float3 normal)
{
    if (material_uses_hair(surface_layers(input)))
        return normal;
    const float3 geometric = material_geometric_normal(input, front_face, derivatives);
    const float3 view = surface_view_direction(input.world);
    // Closed primitives preserve the outward frame on the interior.
    // On the exterior, apply the same hemisphere test as ray surfaces.
    if (input.emissive_sided.y == 2u && dot(geometric, view) <= 0.0)
        return normal;
    return pbr_visible_normal(normal, geometric, view);
}

float3 layered_normal(Surface input, float3 vertex_normal, GpuAdvancedMaterial advanced, SurfacePaint paint, SurfaceDerivatives derivatives)
{
    const float3 base = mapped_normal(input, vertex_normal, input.textures.z, input.material_factors.z, true, derivatives);
    float3 lower = vertex_normal;
    float3 upper = vertex_normal;
    if (advanced.masked_maps.x != 0u)
        lower = mapped_normal(input, vertex_normal, advanced.masked_maps.w, advanced.masked_factors.y, true, derivatives);
    if (advanced.masked2_maps.x != 0u)
        upper = mapped_normal(input, vertex_normal, advanced.masked2_maps.w, advanced.masked2_factors.y, true, derivatives);
    return painted_normal(paint, base, lower, upper);
}

public float4 material_normal_roughness_guide(Surface input, bool front_face, SurfaceDerivatives derivatives)
{
    const GpuAdvancedMaterial advanced = advanced_materials[input.source_row];
    const LayerCoordinates coordinates = surface_coordinates(input, derivatives);
    const SurfacePaint paint = sample_surface_paint(advanced, coordinates);
    const float3 normal = layered_normal(input, material_bumped_normal(input, front_face, derivatives), advanced, paint, derivatives);
    float roughness = 1.0;
    if (!material_uses_hair(surface_layers(input)))
    {
        roughness = material_roughness_metallic(paint, advanced, input.material_factors.xy, input.textures.y, coordinates).x;
    }
    return float4(visible_material_normal(input, front_face, derivatives, normal), roughness);
}

public EvaluatedMaterial evaluate_material(Surface input, bool front_face, SurfaceDerivatives derivatives,
        bool include_emission = true)
{
    EvaluatedMaterial material;
    const GpuAdvancedMaterial advanced = advanced_materials[input.source_row];
    const LayerCoordinates coordinates = surface_coordinates(input, derivatives);
    const SurfacePaint paint = sample_surface_paint(advanced, coordinates);
    material.base_color = material_color(paint, input.color_opacity.rgb, input.vertex_color.rgb, input.textures.x, coordinates);
    const float2 parameters = material_roughness_metallic(paint, advanced, input.material_factors.xy, input.textures.y, coordinates);
    material.roughness = parameters.x;
    material.metallic = parameters.y;
    material.ao = material_occlusion(input.material_factors.w, input.textures.w, coordinates);
    material.emission = include_emission ?
            material_base_emission(input.emission_cutoff.xyz, input.emissive_sided.x, coordinates) : float3(0.0);
    const float3 vertex_normal = material_bumped_normal(input, front_face, derivatives);
    material.normal = visible_material_normal(input, front_face, derivatives,
            layered_normal(input, vertex_normal, advanced, paint, derivatives));
    const float3 coat_normal = visible_material_normal(input, front_face, derivatives,
            mapped_normal(input, vertex_normal, input.maps1.x, input.coat.w, false, derivatives));
    const GpuMaterialLayers layers = surface_layers(input);
    const uint tangent_binding = material_uses_hair(layers) ? 0u : input.textures.z;
    const float4 tangent = material_tangent_frame(input, material.normal, tangent_binding, true, derivatives);
    material.pbr = evaluate_layers(layers, material.base_color, material.roughness, material.metallic,
            material.normal, coat_normal, coordinates, input.source_row, tangent);
    if (material.pbr.hair)
    {
        material.roughness = material.pbr.roughness;
        material.metallic = material.pbr.metallic;
    }
    return material;
}

public EvaluatedMaterial evaluate_material(Surface input, bool front_face, bool include_emission = true)
{
    return evaluate_material(input, front_face, raster_derivatives(input), include_emission);
}
