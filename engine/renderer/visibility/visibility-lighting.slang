import frame.frame_data;
import frame.raster_surface;
import frame.surface_history;
import frame.surface_lighting;
import materials.surface_eval;
import materials.pbr;
import visibility.visibility_surface;
#ifdef TAJS_NORMAL_COMPARISON
import materials.relief;
import emitters.lights;
#endif

Texture2D<float> ambient_occlusion : register(t1);

cbuffer VisibilityLightingOptions : register(b1)
{
    uint use_ambient_occlusion;
    uint trace_local_shadows;
    uint filter_local_shadows;
    uint raster_local_shadows;
    uint show_probe_diffuse;
};

#if defined(TAJS_SPLIT_MATERIAL) || defined(TAJS_COMPACT_MATERIAL)
// The planner admits only the common opaque lobes. Keep shader precision
// and evaluate textures with the original visibility quad derivatives.
struct ResolvedSurface
{
    float3 world;
    uint flags;
    float3 geometric_normal;
    float metallic;
    float3 emission;
    float ao;
    float3 normal;
    float roughness;
    float3 base_color;
    float ior;
    float3 specular_color;
    float specular_factor;
};
ResolvedSurface evaluate_compact(RasterSurface input, bool front_face, SurfaceDerivatives derivatives)
{
    const EvaluatedMaterial m = evaluate_material(input.surface, front_face, derivatives, lighting_needs_emission());
    const uint flags = 1u | (m.pbr.unlit ? 2u : 0u) | (m.pbr.unlit_add_emission ? 4u : 0u) |
                       (m.pbr.specular_glossiness ? 8u : 0u);
    const ResolvedSurface surface = {input.surface.world, flags,
        material_geometric_normal(input.surface, front_face, derivatives), m.pbr.metallic,
        m.emission, m.ao, m.normal, m.pbr.roughness, m.pbr.base_color, m.pbr.ior,
        m.pbr.specular_color, m.pbr.specular_factor};
    return surface;
}
#endif

#ifdef TAJS_SPLIT_MATERIAL
RWByteAddressBuffer resolved_materials : register(u0, space3);
struct MaterialPlanes
{
    uint4 blocks[6];
};
#ifdef TAJS_CHECK_MATERIAL_STRIDE
// Build-only probe. Plane layout must be checked after DXIL lowering.
StructuredBuffer<ResolvedSurface> source_layout : register(t0, space4);
RWStructuredBuffer<MaterialPlanes> plane_layout : register(u0, space4);
void CheckMaterialLayout(float4 pixel : SV_Position)
{
    plane_layout[uint(pixel.x)] = reinterpret<MaterialPlanes>(source_layout[uint(pixel.x)]);
}
#endif
uint2 material_address(float4 pixel)
{
    const uint2 size = uint2(round(1.0 / surface_controls.xy));
    // Keep pixels from the same raster quad together, including both rows.
    // Unaligned dimensions retain linear indexing without padded allocations.
    const uint2 xy = uint2(pixel.xy);
    uint index = xy.y * size.x + xy.x;
    if (((size.x | size.y) & 7u) == 0u)
    {
        const uint base = (xy.y & ~7u) * size.x + (xy.x & ~7u) * 8u;
        const uint lane = (xy.x & 1u) | ((xy.y & 1u) << 1u) | ((xy.x & 6u) << 1u) | ((xy.y & 6u) << 3u);
        index = base + lane;
    }
    return uint2(index, size.x * size.y);
}
void store_material(float4 pixel, ResolvedSurface material)
{
    const uint2 p = material_address(pixel);
    const MaterialPlanes planes = reinterpret<MaterialPlanes>(material);
    [unroll] for (uint i = 0; i < 6; ++i)
        resolved_materials.Store4((p.x + i * p.y) * 16, planes.blocks[i]);
}
ResolvedSurface load_material(float4 pixel)
{
    const uint2 p = material_address(pixel);
    MaterialPlanes planes;
    [unroll] for (uint i = 0; i < 6; ++i)
        planes.blocks[i] = resolved_materials.Load4((p.x + i * p.y) * 16);
    return reinterpret<ResolvedSurface>(planes);
}

void ResolveOpaqueMaterial(float4 pixel : SV_Position)
{
    RasterSurface input;
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
    {
        resolved_materials.Store(material_address(pixel).x * 16 + 12, 0);
        return;
    }
    store_material(pixel, evaluate_compact(input, front_face, derivatives));
}
#endif

LightingTargets ShadeVisibilityScreenDiffuse(float4 pixel : SV_Position)
{
    RasterSurface input = {};
#ifdef TAJS_SPLIT_MATERIAL
    if (resolved_materials.Load(material_address(pixel).x * 16 + 12) == 0u)
        discard;
    const ResolvedSurface resolved = load_material(pixel);
    input.surface.position = pixel;
    input.surface.world = resolved.world;
    // Shadow receiver diagnostics require the source row and always run fused.
#else
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
        discard;
#ifdef TAJS_COMPACT_MATERIAL
    const ResolvedSurface resolved = evaluate_compact(input, front_face, derivatives);
#else
#ifndef TAJS_NORMAL_COMPARISON
    const EvaluatedMaterial material = evaluate_material(input.surface, front_face, derivatives, lighting_needs_emission());
#endif
    const float3 geometric_normal = material_geometric_normal(input.surface, front_face, derivatives);
#endif
#endif
#if defined(TAJS_SPLIT_MATERIAL) || defined(TAJS_COMPACT_MATERIAL)
    const float3 geometric_normal = resolved.geometric_normal;
    EvaluatedMaterial material = {};
    material.normal = resolved.normal;
    material.pbr.normal = resolved.normal;
    material.pbr.coat_normal = resolved.normal;
    material.pbr.base_color = resolved.base_color;
    material.pbr.roughness = resolved.roughness;
    material.pbr.metallic = resolved.metallic;
    material.pbr.ior = resolved.ior;
    material.pbr.specular_factor = resolved.specular_factor;
    material.pbr.specular_color = resolved.specular_color;
    material.pbr.unlit = (resolved.flags & 2u) != 0u;
    material.pbr.unlit_add_emission = (resolved.flags & 4u) != 0u;
    material.pbr.specular_glossiness = (resolved.flags & 8u) != 0u;
    material.ao = resolved.ao;
    material.emission = resolved.emission;
#endif
    const int3 texel = int3(int2(pixel.xy), 0);
    const float visibility = primary_visibility(texel, show_probe_diffuse);
    const float openness = use_ambient_occlusion != 0u ? ambient_occlusion.Load(texel) : 1.0;
#if defined(TAJS_SPLIT_MATERIAL) || defined(TAJS_COMPACT_MATERIAL) || !defined(TAJS_NORMAL_COMPARISON)
    return shade_surface(input.surface, material, geometric_normal, visibility, openness,
            trace_local_shadows, filter_local_shadows, raster_local_shadows, show_probe_diffuse, false,
            local_receiver_source(pixel));
#else
    // The sun-only control multiplies the old visibility. Connected relief
    // instead tests each analytic light from its own recessed receiver.
    ReliefConnection relief;
    const float relief_visibility = apply_relief(input.surface, derivatives, geometric_normal,
            visibility > 0.0 && analytic_lighting_enabled() && composable_shadows_enabled() && directional_shadows_enabled(), relief);
    const uint count = normal_filter_mode(derivatives) == 3u ? 4u : 1u;
    LightingTargets result = {};
    [loop] for (uint i = 0; i < count; ++i)
    {
        const EvaluatedMaterial material = evaluate_material(input.surface, front_face, derivatives,
                lighting_needs_emission(), count == 4u ? i : 4u);
        const LightingTargets sample = shade_surface(relief, input.surface, material, geometric_normal, visibility * relief_visibility, openness,
                trace_local_shadows, filter_local_shadows, raster_local_shadows, show_probe_diffuse, false,
                local_receiver_source(pixel));
        result.lighting += sample.lighting / count;
#ifndef TAJS_SPECULAR_ONLY
        result.diffuse_source += sample.diffuse_source / count;
        result.diffuse_response += sample.diffuse_response / count;
#endif
#ifndef TAJS_DIFFUSE_ONLY
        result.specular_response += sample.specular_response / count;
#endif
#ifdef TAJS_REFLECTION_SOURCE
        result.reflection_source += sample.reflection_source / count;
#endif
    }
    return result;
#endif
}

float4 ShadeVisibility(float4 pixel : SV_Position) : SV_Target
{
    return ShadeVisibilityScreenDiffuse(pixel).lighting;
}

#ifdef TAJS_SPLIT_MATERIAL
float4 ShadeResolvedMaterial(float4 pixel : SV_Position) : SV_Target
{
    return ShadeVisibilityScreenDiffuse(pixel).lighting;
}
#endif

#ifdef TAJS_COMPACT_MATERIAL
float4 ShadeVisibilityCompact(float4 pixel : SV_Position) : SV_Target
{
    return ShadeVisibility(pixel);
}
#endif
