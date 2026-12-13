import frame.frame_data;
#ifdef TAJS_SECONDARY_TRIAL
import indirect.secondary_hit;
#endif
import indirect.probe_grid;
import transport.ray_query;
import transport.ray_surface;
import emitters.environment;
import materials.pbr;
import materials.environment_lighting;

struct ProbeUpdate
{
    int3 coordinate;
    uint slot;
};

StructuredBuffer<ProbeUpdate> diffuse_probe_updates : register(t132);

struct ProbeRaster
{
    float4 position : SV_Position;
    nointerpolation uint request_index : TEXCOORD0;
};

ProbeRaster ProbeUpdateVertex(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    static const float2 corners[6] =
    {
        float2(0, 0), float2(1, 0), float2(0, 1),
        float2(0, 1), float2(1, 0), float2(1, 1)
    };
    const uint slot = diffuse_probe_updates[instance].slot;
    const float2 pixel = float2(slot % probe_atlas_width, (slot / probe_atlas_width) * probe_axis_count) +
    corners[vertex] * float2(1.0, float(probe_axis_count));
    ProbeRaster output;
    output.position = float4(pixel.x * (2.0 / float(probe_atlas_width)) - 1.0,
            1.0 - pixel.y * (2.0 / float(probe_atlas_height)), 0.0, 1.0);
    output.request_index = instance;
    return output;
}

static const uint probe_samples_per_axis = 8u;
static const float3 probe_axes[probe_axis_count] =
{
    float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0),
    float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1)
};

float probe_azimuth_offset(uint seed)
{
    const uint state = seed * 747796405u + 2891336453u;
    const uint word =((state >>((state >> 28u) + 4u)) ^ state) * 277803737u;
    return float(((word >> 22u) ^ word) >> 8u) *(1.0 / 16777216.0);
}

float3 probe_cosine_direction(uint sample, float azimuth_offset, float3 axis, float3 tangent,
        float3 bitangent)
{
    const float radius_squared =(float(sample) + 0.5) / float(probe_samples_per_axis);
    const float reverse = float(reversebits(sample)) *(1.0 / 4294967296.0);
    const float azimuth = 2.0 * pbr_pi * frac(reverse + azimuth_offset);
    float sine, cosine;
    sincos(azimuth, sine, cosine);
    return(tangent * cosine + bitangent * sine) * sqrt(radius_squared) + axis * sqrt(
            1.0 - radius_squared);
}

float probe_ray_bias(float3 position)
{
    const float coordinate_scale = max(max(abs(position.x), abs(position.y)), abs(position.z));
    return max(clamp(probe_origin_spacing.w * 0.00001, 0.000001, 0.00025),
            coordinate_scale * 0.00000025);
}

float3 probe_first_hit_radiance(RayHit hit, float3 view, uint record)
{
#ifdef TAJS_SECONDARY_TRIAL
    const bool reduced = reduced_probe_hit(hit);
    const RaySurfaceMaterial material = ray_surface_material(hit, view, reduced);
    const uint state = (hit.front_face ? 1u : 0u) | (reduced ? 2u : 0u) |
        (material.pbr.transmission > 0.0 ? 4u : 0u) | (material.pbr.coat > 0.0 ? 8u : 0u) |
        (any(material.emission > 0.0) ? 16u : 0u) | (ray_materials[hit.instance].emission_cutoff.w > 0.0 ? 32u : 0u);
    record_probe_sample(record, uint4(hit.instance + 1u, hit.source_triangle, asuint(hit.distance), state));
#else
    const RaySurfaceMaterial material = ray_surface_material(hit, view);
#endif
    if (material.pbr.unlit)
    {
        return material.emission;
    }
    const float3 diffuse_environment = material.pbr.hair ? material_environment(material.pbr, view) :
            material_diffuse_tint(material.pbr, view) * environment_diffuse(material.pbr.normal);
#ifdef TAJS_SECONDARY_TRIAL
    const float3 direct = secondary_direct(hit, material, view, probe_ray_bias(hit.position), true, false);
#else
    const float3 direct = ray_surface_direct(hit, material, view, probe_ray_bias(hit.position));
#endif
    return material.emission + direct + diffuse_environment;
}

float4 UpdateDiffuseProbes(ProbeRaster input) : SV_Target0
{
    if (!probe_grid_valid())
    {
        return 0.0;
    }
    const ProbeUpdate request = diffuse_probe_updates[input.request_index];
    const uint axis_index = uint(input.position.y) % probe_axis_count;
    const float3 axis = probe_axes[axis_index];
    const float3 auxiliary = abs(axis.z) < 0.5 ? float3(0, 0, 1) : float3(0, 1, 0);
    const float3 tangent = cross(auxiliary, axis);
    const float3 bitangent = cross(axis, tangent);
    const float3 origin = (float3(request.coordinate) + 0.5) * probe_origin_spacing.w;
    const float radius = probe_controls.x;
    // World-cell seeds make retained, incrementally updated and freshly rebuilt
    // neighborhoods evaluate the same rays, independent of their physical atlas slots.
    const uint seed = asuint(request.coordinate.x) * 73856093u ^
    asuint(request.coordinate.y) * 19349663u ^ asuint(request.coordinate.z) * 83492791u ^ axis_index * 2654435761u;
    const float azimuth_offset = probe_azimuth_offset(seed);
    float3 sum = 0.0;
    float free_distance = 0.0;
    [loop] for (uint sample = 0u; sample < probe_samples_per_axis; ++sample)
    {
        const float3 direction = probe_cosine_direction(sample, azimuth_offset, axis, tangent,
                bitangent);
        RayHit hit;
        float3 incident;
        const uint record = (input.request_index * probe_axis_count + axis_index) * probe_samples_per_axis + sample;
#ifdef TAJS_SECONDARY_TRIAL
        if (path_options.z != 0u)
        {
            secondary_query(false);
        }
#endif
        if (path_options.z != 0u && ray_nearest(origin, direction, probe_ray_bias(origin), radius,
                        hit))
        {
            incident = probe_first_hit_radiance(hit, -direction, record);
            free_distance += saturate(hit.distance / radius);
        }
        else
        {
#ifdef TAJS_SECONDARY_TRIAL
            secondary_miss(false);
            record_probe_sample(record, uint4(0u));
#endif
            incident = environment_radiance(direction);
            free_distance += 1.0;
        }
        if (all(isfinite(incident)))
        {
            sum += max(incident, 0.0);
        }
    }
    // Cosine importance sampling yields normalized irradiance E / pi directly.
    // Alpha is a coarse distance estimate for visibility weighting during interpolation.
    return float4(sum, free_distance) / float(probe_samples_per_axis);
}
