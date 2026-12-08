module path_medium;

import materials.pbr;
import materials.material_sampling;
import transport.path_dielectric;
import transport.path_volume;
import transport.ray_query;
import transport.ray_surface;
import emitters.lights;

public static const uint path_medium_capacity = 4u;
static const float medium_infinity = 3.402823e38;

public struct PathMedium
{
    public float3 attenuation_color;
    public float attenuation_distance;
    public float ior;
    public uint instance;
    public bool entered_optically;
    public float3 scattering_albedo;
    public float phase_g;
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
    if (material.scatter > 0.0 && material.scatter_volume)
    {
        result.scattering_albedo = path_scattering_albedo(material.multiscatter_color, material.scatter, result.phase_g);
    }
    return result;
}

float medium_shadow_bias(RayHit hit, float3 direction)
{
    const float scale = dot(abs(hit.position), abs(hit.geometric_normal)) + hit.distance * abs(dot(direction, hit.geometric_normal));
    return max(1.0e-7, scale * 4.76837158e-7);
}

// A straight next-event connection is exact through index-matched boundaries.
// A refractive index jump needs a different light-connection direction; those
// paths are reached by sampled surface transport instead of a false straight
// transparent shadow. This deliberately does not approximate specular caustics.
float3 medium_light_connection(float3 origin, float3 direction, float maximum,
        PathMedium media[path_medium_capacity], uint medium_count, bool shadows, uint coverage_seed)
{
    PathMedium stack[path_medium_capacity];
    [unroll] for (uint index = 0u; index < path_medium_capacity; ++index)
    {
        stack[index] = media[index];
    }
    uint count = medium_count;
    float remaining = maximum;
    float3 weight = 1.0;
    [loop] for (uint crossing = 0u; crossing < 32u; ++crossing)
    {
        RayHit hit;
        const bool found = ray_nearest(origin, direction, 0.0, remaining, hit, true, coverage_seed);
        const PathMedium current = count > 0u ? stack[count - 1u] : path_air();
        const float distance = found ? hit.distance : remaining;
        weight *= path_beer_filter(current.attenuation_color, current.attenuation_distance, distance);
        if (!any(weight > 0.0))
        {
            return 0.0;
        }
        if (!found)
        {
            return count > 0u && maximum == medium_infinity ? float3(0.0) : weight;
        }
        const RaySurfaceMaterial source = ray_surface_material(hit, -direction);
        const PbrSurface material = source.pbr;
        const bool closed = !material.unlit && material.thickness_m > 0.0;
        const bool exiting = closed && !hit.front_face;
        if (exiting && (count == 0u || stack[count - 1u].instance != hit.instance))
        {
            return 0.0;
        }
        const float destination_ior = exiting ? (count > 1u ? stack[count - 2u].ior : 1.0) : material.ior;
        const float transmission = (1.0 - material.metallic) * pbr_specular_transmission(material);
        if (!material.unlit && transmission > 0.0 && current.ior == destination_ior && material.iridescence == 0.0)
        {
            weight *= pbr_substrate_transmittance(material, -direction, direction);
            if (!exiting)
            {
                weight *= transmission * material.base_color;
            }
            if (closed)
            {
                if (exiting)
                {
                    --count;
                }
                else if (count < path_medium_capacity)
                {
                    stack[count] = path_material_medium(material, hit.instance, destination_ior);
                    stack[count++].entered_optically = true;
                }
                else
                {
                    return 0.0;
                }
            }
        }
        else if (closed || (shadows && ray_instances[hit.instance].casts_shadows != 0u))
        {
            return 0.0;
        }
        const float bias = medium_shadow_bias(hit, direction);
        origin = hit.position + direction * bias;
        if (remaining != medium_infinity)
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
        PathMedium media[path_medium_capacity], uint medium_count, uint coverage_seed)
{
    float3 radiance = 0.0;
    const PathMedium current = media[medium_count - 1u];
    LightIterator iterator = light_iterator(position);
    uint index;
    [loop] while (next_light(iterator, index))
    {
        const AnalyticLight light = scene_lights[index];
        float3 outgoing = light.direction;
        float3 incident = light.radiance;
        float distance = medium_infinity;
        if (light.kind != 0u && !local_light_incident(light, position, outgoing, incident, distance))
        {
            continue;
        }
        const float phase = path_hg_phase(incident_direction, outgoing, current.phase_g);
        if (phase > 0.0)
        {
            radiance += incident * phase * medium_light_connection(position, outgoing, distance,
                    media, medium_count, light.shadows != 0u, coverage_seed ^ coverage_hash(index));
        }
    }
    return radiance;
}
