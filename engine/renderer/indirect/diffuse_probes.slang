import frame.frame_data;
import indirect.probe_grid;
import transport.ray_query;
import transport.ray_surface;
import emitters.environment;
import materials.pbr;
import materials.environment_lighting;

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

float3 probe_first_hit_radiance(RayHit hit, float3 view)
{
    const RaySurfaceMaterial material = ray_surface_material(hit, view);
    if (material.pbr.unlit)
    {
        return material.emission;
    }
    const float3 environment = environment_controls.w != 0.0 ? filtered_environment(
            material.pbr.normal, 0.85)
    : environment_radiance(material.pbr.normal);
    const float3 diffuse_environment = material_diffuse_tint(material.pbr, view) * environment;
    return material.emission + ray_surface_direct(hit, material, view, probe_ray_bias(
                    hit.position)) + diffuse_environment;
}

float4 UpdateDiffuseProbes(float4 position : SV_Position) : SV_Target0
{
    if (!probe_grid_valid())
    {
        return 0.0;
    }
    const uint3 dimensions = probe_dimensions.xyz;
    const uint2 pixel = uint2(position.xy);
    const uint width = dimensions.x * dimensions.y;
    if (pixel.x >= width || pixel.y >= dimensions.z * probe_axis_count)
    {
        return 0.0;
    }
    const uint3 cell = uint3(pixel.x % dimensions.x, pixel.x / dimensions.x,
            pixel.y / probe_axis_count);
    const uint axis_index = pixel.y % probe_axis_count;
    const float3 axis = probe_axes[axis_index];
    const float3 auxiliary = abs(axis.z) < 0.5 ? float3(0, 0, 1) : float3(0, 1, 0);
    const float3 tangent = cross(auxiliary, axis);
    const float3 bitangent = cross(axis, tangent);
    const float3 origin = probe_origin_spacing.xyz + float3(cell) * probe_origin_spacing.w;
    const float radius = probe_controls.x;
    const float azimuth_offset = probe_azimuth_offset(pixel.x + pixel.y * width);
    float3 sum = 0.0;
    float free_distance = 0.0;
    [loop] for (uint sample = 0u; sample < probe_samples_per_axis; ++sample)
    {
        const float3 direction = probe_cosine_direction(sample, azimuth_offset, axis, tangent,
                bitangent);
        RayHit hit;
        float3 incident;
        if (path_options.z != 0u && ray_nearest(origin, direction, probe_ray_bias(origin), radius,
                        hit))
        {
            incident = probe_first_hit_radiance(hit, -direction);
            free_distance += saturate(hit.distance / radius);
        }
        else
        {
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
