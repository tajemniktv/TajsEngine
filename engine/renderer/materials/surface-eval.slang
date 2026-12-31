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

// Only visibility triangles provide the screen footprint. Traced hits,
// curves and ordinary fragment derivatives retain their own sampling rule.
public uint normal_filter_mode(SurfaceDerivatives derivatives)
{
#ifdef TAJS_NORMAL_COMPARISON
    return derivatives.explicit_gradients ? ((indirect_work.w >> 1u) & 3u) : 0u;
#else
    return 0u;
#endif
}

float3 mapped_normal(Surface input, float3 normal, uint binding, float scale,
        bool use_supplied_tangent, SurfaceDerivatives derivatives, uint quadrant = 4u)
{
    if (binding == 0u)
    {
        return normal;
    }
    const float4 frame = material_tangent_frame(input, normal, binding, use_supplied_tangent, derivatives);
    LayerCoordinates coordinates = surface_coordinates(input, derivatives);
    if (quadrant < 4u)
    {
        // Keep magnification unchanged. Test each transformed footprint
        // against its actual bound suffix, including a different paint UV.
        const float2 texel = material_texture_texel_size(binding);
        const float2 x = texture_uv_gradient(binding, texture_uv(binding, coordinates.dx)) / texel;
        const float2 y = texture_uv_gradient(binding, texture_uv(binding, coordinates.dy)) / texel;
        if (max(dot(x, x), dot(y, y)) > 1.0)
        {
            coordinates.uv += ((quadrant & 1u) != 0u ? 0.25 : -0.25) * coordinates.dx
                    + ((quadrant & 2u) != 0u ? 0.25 : -0.25) * coordinates.dy;
            coordinates.dx *= 0.5;
            coordinates.dy *= 0.5;
        }
    }
    return material_normal_map(normal, frame, binding, scale, coordinates, hemisphere_correction());
}

float3 mapped_normal(Surface input, float3 normal, uint binding, float scale, bool use_supplied_tangent)
{
    return mapped_normal(input, normal, binding, scale, use_supplied_tangent, raster_derivatives(input));
}

float3 oriented_material_normal(Surface input, bool front_face, SurfaceDerivatives derivatives, float3 normal)
{
    if (material_uses_hair(surface_layers(input)))
        return normal;
    const float3 geometric = material_geometric_normal(input, front_face, derivatives);
    const float3 view = surface_view_direction(input.world);
    // Closed primitives preserve the outward frame on the interior.
    // On the exterior, apply the same hemisphere test as ray surfaces.
    if (input.emissive_sided.y == 2u && dot(geometric, view) <= 0.0)
        return normal;
    return pbr_shading_normal(normal, geometric, view, hemisphere_correction());
}

float3 layered_normal(Surface input, float3 vertex_normal, GpuAdvancedMaterial advanced, SurfacePaint paint, SurfaceDerivatives derivatives, uint quadrant)
{
    const float3 base = mapped_normal(input, vertex_normal, input.textures.z, input.material_factors.z, true, derivatives, quadrant);
    float3 lower = vertex_normal;
    float3 upper = vertex_normal;
    if (advanced.masked_maps.x != 0u)
        lower = mapped_normal(input, vertex_normal, advanced.masked_maps.w, advanced.masked_factors.y, true, derivatives, quadrant);
    if (advanced.masked2_maps.x != 0u)
        upper = mapped_normal(input, vertex_normal, advanced.masked2_maps.w, advanced.masked2_factors.y, true, derivatives, quadrant);
    return painted_normal(paint, base, lower, upper);
}

// Share the reduction between shading and guide-only passes. A guide
// stores the mean direction even when lighting integrates four responses.
// The original vector length is not evidence of subpixel variance. Only
// measure spread between the decoded, normalized subpixel directions.
float4 normal_footprint(Surface input, bool front_face, float3 vertex, GpuAdvancedMaterial advanced,
        SurfacePaint paint, SurfaceDerivatives derivatives, bool coat, uint quadrant)
{
    const uint mode = normal_filter_mode(derivatives);
    const bool mapped = coat ? input.maps1.x != 0u : (input.textures.z | advanced.masked_maps.w | advanced.masked2_maps.w) != 0u;
    const bool compare = mode != 0u && mapped && !material_uses_hair(surface_layers(input));
    const uint count = compare && quadrant == 4u ? 4u : 1u;
    float3 sum = 0.0;
#ifdef TAJS_NORMAL_COMPARISON
    [loop]
#else
    [unroll]
#endif
    for (uint i = 0; i < count; ++i)
    {
        const uint tap = count == 4u ? i : compare ? quadrant : 4u;
        sum += coat ? mapped_normal(input, vertex, input.maps1.x, input.coat.w, false, derivatives, tap) :
                layered_normal(input, vertex, advanced, paint, derivatives, tap);
    }
    float variance = 0.0;
    if (count == 4u)
    {
        const float len = length(sum) * 0.25;
        sum = len > 1e-6 ? sum / (4.0 * len) : vertex;
        if (mode == 2u && len < 1.0 - 1e-6)
            variance = (1.0 - len) / max(len, 1e-6);
    }
    return float4(oriented_material_normal(input, front_face, derivatives, sum), variance);
}

float filtered_roughness(float roughness, float variance)
{
    const float alpha = roughness * roughness;
    return variance > 0.0 ? sqrt(sqrt(saturate(alpha * alpha + variance))) : roughness;
}

public float4 material_normal_roughness_guide(Surface input, bool front_face, SurfaceDerivatives derivatives)
{
    const GpuAdvancedMaterial advanced = advanced_materials[input.source_row];
    const LayerCoordinates coordinates = surface_coordinates(input, derivatives);
    const SurfacePaint paint = sample_surface_paint(advanced, coordinates);
    const float4 normal = normal_footprint(input, front_face, material_bumped_normal(input, front_face, derivatives),
            advanced, paint, derivatives, false, 4u);
    float roughness = 1.0;
    if (!material_uses_hair(surface_layers(input)))
    {
        roughness = material_roughness_metallic(paint, advanced, input.material_factors.xy, input.textures.y, coordinates).x;
    }
    return float4(normal.xyz, filtered_roughness(roughness, normal.w));
}

public EvaluatedMaterial evaluate_material(Surface input, bool front_face, SurfaceDerivatives derivatives,
        bool include_emission = true, uint quadrant = 4u)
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
    const float4 normal = normal_footprint(input, front_face, vertex_normal, advanced, paint, derivatives, false, quadrant);
    const float4 coat = normal_footprint(input, front_face, vertex_normal, advanced, paint, derivatives, true, quadrant);
    material.normal = normal.xyz;
    material.roughness = filtered_roughness(material.roughness, normal.w);
    const GpuMaterialLayers layers = surface_layers(input);
    const uint tangent_binding = material_uses_hair(layers) ? 0u : input.textures.z;
    const float4 tangent = material_tangent_frame(input, material.normal, tangent_binding, true, derivatives);
    material.pbr = evaluate_layers(layers, material.base_color, material.roughness, material.metallic,
            material.normal, coat.xyz, coordinates, input.source_row, tangent);
    material.pbr.coat_roughness = filtered_roughness(material.pbr.coat_roughness, coat.w);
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
