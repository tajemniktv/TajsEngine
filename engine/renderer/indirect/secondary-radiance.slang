module secondary_radiance;

import frame.frame_data;
import transport.ray_query;
import transport.ray_surface;
import materials.environment_lighting;
import materials.pbr;
#ifdef TAJS_SECONDARY_HITS
import indirect.secondary_hit;
#endif

public static const uint secondary_diffuse_probe = 0u;
public static const uint secondary_reflection = 1u;

// Outgoing scene-linear radiance at a confirmed hit. The caller owns ray
// selection, misses, receiver response, camera attenuation and coverage.
public float3 secondary_hit_radiance(RayHit hit, float3 view, float bias, uint policy, uint probe_sample = 0u)
{
    const bool glossy = policy == secondary_reflection;
#ifdef TAJS_SECONDARY_HITS
    const bool reduced = !glossy && reduced_probe_hit(hit);
#else
    const bool reduced = false;
#endif
    const RaySurfaceMaterial material = ray_surface_material(hit, view, reduced);
#ifdef TAJS_SECONDARY_HITS
    if (!glossy)
    {
        record_probe_hit(probe_sample, hit, material, reduced);
    }
#endif
    if (material.pbr.unlit)
    {
        return material.emission;
    }

    // Cached probes always test light visibility so their contents survive
    // changes to the view's shadow method. Live reflections follow that method.
    // Even when camera lights need no map, this connection may need a shadow ray.
    const bool shadows = !glossy || (composable_controls & 16u) == 0u;

#ifdef TAJS_SECONDARY_HITS
    const float3 direct = secondary_direct(hit, material, view, bias, shadows, glossy);
#else
    const float3 direct = ray_surface_direct(hit, material, view, bias, 0u, shadows);
#endif
    // A probe approximates the next bounce with diffuse lighting. Fibers
    // have no diffuse substrate, so keep their directional environment.
    float3 front_diffuse = 0.0;
    if (environment_lighting_enabled())
    {
        front_diffuse = material_diffuse_tint(material.pbr, view) *
                diffuse_baseline(material.pbr.normal, float3(0.0), 0.0, environment_diffuse_weight(material.pbr));
    }
    const SurfaceLobes all_lobes = {true, true, true};
    const float3 ambient = glossy || material.pbr.hair
            ? material_environment(material.pbr, view, front_diffuse, all_lobes).total() : front_diffuse;
    return material.emission + direct + ambient * material.ao;
}
