import frame.surface_history;
import frame.primary_targets;
import materials.surface_eval;
import visibility.visibility_surface;
#ifdef TAJS_NORMAL_COMPARISON
import materials.relief;
#endif

#if defined(TAJS_GUIDE_NORMAL) || defined(TAJS_GUIDE_GEOMETRY) || defined(TAJS_GUIDE_MOTION) || defined(TAJS_GUIDE_ID)
struct GuideTargets
{
#ifdef TAJS_GUIDE_NORMAL
    float4 normal : TAJS_GUIDE_NORMAL;
#endif
#ifdef TAJS_GUIDE_GEOMETRY
    float4 geometry : TAJS_GUIDE_GEOMETRY;
#endif
#ifdef TAJS_GUIDE_MOTION
    float4 motion : TAJS_GUIDE_MOTION;
#endif
#ifdef TAJS_GUIDE_ID
    uint2 entity : TAJS_GUIDE_ID;
#endif
};

GuideTargets ResolveVisibility(float4 pixel : SV_Position)
{
#if defined(TAJS_GUIDE_ID) && !defined(TAJS_GUIDE_NORMAL) && !defined(TAJS_GUIDE_GEOMETRY) && !defined(TAJS_GUIDE_MOTION)
    GuideTargets output;
    output.entity = visibility_entity(pixel);
    return output;
#else
    RasterSurface input;
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
    {
        discard;
    }
    // Explicitly exclude material sampling for geometry, motion and ID only.
    // Unused result channels alone leave some texture operations in DXIL.
#ifdef TAJS_GUIDE_NORMAL
    const bool need_normal = true;
#ifdef TAJS_NORMAL_COMPARISON
    ReliefConnection unused;
    apply_relief(input.surface, derivatives, material_geometric_normal(input.surface, front_face, derivatives), false, unused);
#endif
#else
    const bool need_normal = false;
#endif
    const SurfaceTargets guides = raster_guides(input, front_face, derivatives, need_normal);
    GuideTargets output;
#ifdef TAJS_GUIDE_NORMAL
    output.normal = guides.shading_normal_roughness;
#endif
#ifdef TAJS_GUIDE_GEOMETRY
    output.geometry = guides.geometric_normal;
#endif
#ifdef TAJS_GUIDE_MOTION
    output.motion = guides.motion;
#endif
#ifdef TAJS_GUIDE_ID
    output.entity = guides.entity_id;
#endif
    return output;
#endif
}
#endif

PrimaryTargets ResolveVisibilityShared(float4 pixel : SV_Position)
{
    RasterSurface input;
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
    {
        discard;
    }
    return raster_primary(input, front_face, derivatives);
}
