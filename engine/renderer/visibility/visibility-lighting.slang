import frame.frame_data;
import frame.raster_surface;
import frame.surface_history;
import frame.surface_lighting;
import materials.surface_eval;
import materials.pbr;
import visibility.visibility_surface;

Texture2D<float> ambient_occlusion : register(t1);

cbuffer VisibilityLightingOptions : register(b1)
{
    uint use_ambient_occlusion;
    uint trace_local_shadows;
    uint filter_local_shadows;
    uint raster_local_shadows;
    uint show_probe_diffuse;
};

#ifdef TAJS_SPLIT_MATERIAL
// Native qualification only. Preserve the evaluated BSDF at shader precision,
// including texture gradients evaluated on the original visibility quad.
// SoA in 16-byte planes keeps adjacent pixels together in both passes.
// The final three words complete the 348-byte shader ABI without padding.
RWByteAddressBuffer resolved_materials : register(u0, space3);
struct ResolvedSurface
{
    float3 world;
    uint valid;
    float3 geometric_normal;
    uint source_row;
    float3 emission;
    float ao;
    PbrSurface pbr;
};
struct MaterialPlanes
{
    uint4 blocks[21];
    uint3 tail;
};
#ifdef TAJS_CHECK_MATERIAL_STRIDE
// Build-only probe. Native bool layout must be checked after DXIL lowering.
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
    [unroll] for (uint i = 0; i < 21; ++i)
        resolved_materials.Store4((p.x + i * p.y) * 16, planes.blocks[i]);
    resolved_materials.Store3(p.y * 336 + p.x * 12, planes.tail);
}
ResolvedSurface load_material(float4 pixel)
{
    const uint2 p = material_address(pixel);
    MaterialPlanes planes;
    [unroll] for (uint i = 0; i < 21; ++i)
        planes.blocks[i] = resolved_materials.Load4((p.x + i * p.y) * 16);
    planes.tail = resolved_materials.Load3(p.y * 336 + p.x * 12);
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
    const EvaluatedMaterial m = evaluate_material(input.surface, front_face, derivatives, lighting_needs_emission());
    const ResolvedSurface surface = {input.surface.world, 1u,
        material_geometric_normal(input.surface, front_face, derivatives), input.surface.source_row, m.emission, m.ao, m.pbr};
    store_material(pixel, surface);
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
    input.surface.source_row = resolved.source_row;
    const float3 geometric_normal = resolved.geometric_normal;
    EvaluatedMaterial material = {};
    material.pbr = resolved.pbr;
    material.normal = resolved.pbr.normal;
    material.ao = resolved.ao;
    material.emission = resolved.emission;
#else
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
        discard;
    const EvaluatedMaterial material = evaluate_material(input.surface, front_face, derivatives, lighting_needs_emission());
    const float3 geometric_normal = material_geometric_normal(input.surface, front_face, derivatives);
#endif
    const int3 texel = int3(int2(pixel.xy), 0);
    const float visibility = primary_visibility(texel, show_probe_diffuse);
    const float openness = use_ambient_occlusion != 0u ? ambient_occlusion.Load(texel) : 1.0;
    return shade_surface(input.surface, material, geometric_normal, visibility, openness,
            trace_local_shadows, filter_local_shadows, raster_local_shadows, show_probe_diffuse, false);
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
