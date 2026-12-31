module path_medium;

import frame.frame_data;
import materials.pbr;
import materials.material_layers;
import geometry.scene_instance;
import materials.material_sampling;
import transport.path_dielectric;
import transport.path_volume;
import transport.path_data;
import transport.ray_query;
import transport.ray_surface;
import emitters.lights;
import emitters.direct_sampling;

public static const uint path_medium_capacity = 4u;
// Packed by Renderer in camera_medium_scattering.w without changing the frame ABI.
public static const uint path_scene_medium_interfaces = 1u;
public static const uint path_scene_complex_transport = 2u;

public bool path_complex_transport()
{
    return (uint(camera_medium_scattering.w) & path_scene_complex_transport) != 0u ||
            (participating_media_enabled() &&
             (any(camera_medium_absorption.rgb > 0.0) || any(camera_medium_scattering.rgb > 0.0)));
}

public struct PathMedium
{
    public float3 attenuation_color;
    public float attenuation_distance;
    public float ior;
    public uint instance;
    public bool entered_optically;
    public float3 scattering_albedo;
    public float phase_g;
    public float3 extinction;
    public bool explicit_extinction;
    public uint density_field;
    public uint absorption_curve;
};

public PathMedium path_air()
{
    PathMedium result = {};
    result.attenuation_color = 1.0;
    result.ior = 1.0;
    return result;
}

public PathMedium path_material_medium(PbrSurface material, uint instance, float ior)
{
    PathMedium result = {};
    result.attenuation_color = material.attenuation_color;
    result.attenuation_distance = material.attenuation_distance_m;
    result.ior = ior;
    result.instance = instance;
    result.phase_g = material.scatter_anisotropy;
    if (participating_media_enabled() && material.scatter > 0.0 && material.implicit_volume)
    {
        result.scattering_albedo = path_scattering_albedo(material.multiscatter_color, material.scatter, result.phase_g);
    }
    return result;
}

public PathMedium path_homogeneous_medium(float3 absorption, float3 scattering, float g)
{
    PathMedium result = path_air();
    result.explicit_extinction = true;
    result.extinction = absorption + scattering;
    result.scattering_albedo = select(result.extinction > 0.0, scattering / max(result.extinction, 1.0e-38), 0.0);
    result.phase_g = g;
    return result;
}

public float3 path_medium_extinction(PathMedium medium)
{
    return medium.explicit_extinction ? medium.extinction :
            path_volume_extinction(medium.attenuation_color, medium.attenuation_distance);
}

public float3 path_medium_transmittance(PathMedium medium, float3 origin, float3 direction, float maximum)
{
    // Vacuum has no density or spectral work, including on infinite segments.
    if (medium.explicit_extinction && medium.absorption_curve == 0u && !any(medium.extinction > 0.0))
        return 1.0;
    const float distance = density_segment(medium.density_field, origin, direction, maximum, unbounded_light_distance).x;
    if (medium.absorption_curve != 0u)
    {
        return spectral_transmittance(medium.absorption_curve, distance);
    }
    if (medium.explicit_extinction)
    {
        // Zero extinction remains one even for a ray extending to infinity.
        if (distance == unbounded_light_distance)
        {
            return select(medium.extinction > 0.0, 0.0, 1.0);
        }
        return exp(-medium.extinction * max(distance, 0.0));
    }
    return material_beer_filter(medium.attenuation_color, medium.attenuation_distance, distance);
}

public PathMedium path_current_medium(PathMedium media[path_medium_capacity], uint count, PathMedium background)
{
    return count > 0u ? media[count - 1u] : background;
}

public void path_set_current_medium(inout PathMedium media[path_medium_capacity], uint count,
        inout PathMedium background, PathMedium medium)
{
    if (count > 0u)
    {
        media[count - 1u] = medium;
    }
    else
    {
        background = medium;
    }
}

// Coverage was resolved during traversal. A null interface changes only
// the medium, so do not sample its paint, normal maps or surface lobes.
public RaySurfaceMaterial path_hit_material(RayHit hit, float3 view, bool emission = true)
{
    const GpuMaterialLayers layers = scene_instances[hit.surface_row].material.layers;
    [branch] if (material_is_null_interface(layers))
    {
        RaySurfaceMaterial result = {};
        result.geometric_normal = hit.geometric_normal;
        evaluate_medium_interface(result.pbr, layers, advanced_materials[hit.surface_row]);
        return result;
    }
    return ray_surface_material(hit, view, false, emission);
}

// Named participating media do not prescribe refractive indices. Keep any
// surrounding glTF optical stack identity while replacing the density field.
public PathMedium path_boundary_medium(PbrSurface material, uint instance, bool inside, PathMedium current)
{
    if (!participating_media_enabled() || !material.medium_interface)
    {
        return current;
    }
    PathMedium result = inside ? path_homogeneous_medium(material.medium_inside_absorption,
            material.medium_inside_scattering, material.medium_inside_anisotropy) :
            path_homogeneous_medium(material.medium_outside_absorption,
            material.medium_outside_scattering, material.medium_outside_anisotropy);
    result.ior = current.ior;
    const uint2 fields = boundary_fields(instance, inside);
    result.density_field = fields.x;
    result.absorption_curve = fields.y;
    result.instance = current.instance;
    result.entered_optically = current.entered_optically;
    return result;
}

public bool path_implicit_boundary(PbrSurface material)
{
    return !material.unlit && !material.null_interface && material.interface_ior == 0.0 && material.implicit_volume;
}

// A straight next-event connection is exact through index-matched boundaries.
// A refractive index jump needs a different light-connection direction; those
// paths are reached by sampled surface transport instead of a false straight
// transparent shadow. This deliberately does not approximate specular caustics.
public float3 medium_light_connection(float3 origin, float3 direction, float maximum,
        inout PathMedium stack[path_medium_capacity], uint count, PathMedium background, bool shadows, uint coverage_seed)
{
    float remaining = maximum;
    float3 weight = 1.0;
    [loop] for (uint crossing = 0u; crossing < 32u; ++crossing)
    {
        RayHit hit = {};
        const bool found = path_options.z != 0u && ray_nearest(origin, direction, 0.0, remaining,
                hit, true, coverage_seed, false, !participating_media_enabled(), true, float2(0.0, unbounded_light_distance), !shadows);
        // Traversal discards these non-boundaries if they do not cast shadows.
        // A covered opaque caster makes the connection zero even in a medium.
        if (found && !ray_material_has_connection_boundary(scene_instances[hit.surface_row].material.layers))
        {
            return 0.0;
        }
        const PathMedium current = path_current_medium(stack, count, background);
        const float distance = found ? hit.distance : remaining;
        if (participating_media_enabled() || count > 0u)
            weight *= path_medium_transmittance(current, origin, direction, distance);
        if (!any(weight > 0.0))
        {
            return 0.0;
        }
        if (!found)
        {
            return count > 0u && !current.explicit_extinction && maximum == unbounded_light_distance ? float3(0.0) : weight;
        }
        const RaySurfaceMaterial source = path_hit_material(hit, -direction, false);
        const PbrSurface material = source.pbr;
        const bool closed = path_implicit_boundary(material);
        const bool exiting = closed && !hit.front_face;
        if (exiting && (count == 0u || stack[count - 1u].instance != hit.surface_row))
        {
            return 0.0;
        }
        const float destination_ior = exiting ? (count > 1u ? stack[count - 2u].ior : background.ior) : material.ior;
        const float transmission = (1.0 - material.metallic) * pbr_specular_transmission(material);
        const bool explicit_optics = material.interface_ior > 0.0;
        const bool straight_interface = explicit_optics ?
                (material.interface_ior == 1.0 || (material.interface_thin && material.roughness == 0.0)) :
                current.ior == destination_ior;
        if (material.null_interface)
        {
            path_set_current_medium(stack, count, background, path_boundary_medium(material, hit.surface_row, hit.front_face, current));
        }
        else if (!material.unlit && transmission > 0.0 && straight_interface && material.iridescence == 0.0)
        {
            weight *= pbr_substrate_transmittance(material, -direction, direction);
            if (!exiting)
            {
                weight *= transmission * material.base_color;
            }
            if (explicit_optics && material.interface_thin && material.interface_ior != 1.0)
            {
                const PathInterface sheet = {1.0, material.interface_ior, material.interface_ior, true};
                weight *= 1.0 - path_boundary_fresnel(sheet, material, abs(dot(source.geometric_normal, direction)));
            }
            if (closed)
            {
                if (exiting)
                {
                    --count;
                }
                else if (count < path_medium_capacity)
                {
                    stack[count] = path_material_medium(material, hit.surface_row, destination_ior);
                    stack[count++].entered_optically = true;
                }
                else
                {
                    return 0.0;
                }
            }
            path_set_current_medium(stack, count, background,
                    path_boundary_medium(material, hit.surface_row, hit.front_face, path_current_medium(stack, count, background)));
        }
        else if (closed || (shadows && ray_instances[hit.ray_slot].casts_shadows != 0u))
        {
            return 0.0;
        }
        const float bias = ray_hit_bias(hit, hit.geometric_normal, direction);
        origin = hit.position + direction * bias;
        if (remaining != unbounded_light_distance)
        {
            remaining = max(0.0, remaining - hit.distance - bias);
            if (remaining == 0.0)
            {
                return weight;
            }
        }
    }
    return 0.0;
}

public float3 path_volume_direct(float3 position, float3 incident_direction,
        PathMedium media[path_medium_capacity], uint medium_count, PathMedium background, uint coverage_seed)
{
    float3 radiance = 0.0;
    const PathMedium current = path_current_medium(media, medium_count, background);
    DirectLightSampler samples = direct_light_sampler(position);
    AnalyticLightSample candidate;
    [loop] while (next_direct_light(samples, candidate))
    {
        const float3 outgoing = candidate.direction;
        const float phase = path_hg_phase(incident_direction, outgoing, current.phase_g);
        if (phase > 0.0)
        {
            PathMedium connection_media[path_medium_capacity];
            [unroll] for (uint i = 0u; i < path_medium_capacity; ++i)
            {
                connection_media[i] = media[i];
            }
            radiance += candidate.incident * phase * medium_light_connection(position, outgoing, candidate.distance,
                    connection_media, medium_count, background, composable_shadows_enabled() && candidate.light.shadows != 0u,
                    coverage_seed ^ coverage_hash(candidate.row));
        }
    }
    return radiance;
}
