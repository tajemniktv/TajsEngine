module mesh_lights;

import materials.pbr;
import transport.path_data;
import transport.ray_query;
import transport.ray_surface;
import transport.path_scattering;

struct MeshLight
{
    float3 origin;
    uint instance;
    float3 edge_ab;
    uint source_triangle;
    float3 edge_ac;
    float cdf;
};

MeshLight load_mesh_light(uint index)
{
    const uint start = transport_words[0].x + index * 3u;
    const uint4 a = transport_words[start];
    const uint4 b = transport_words[start + 1u];
    const uint4 c = transport_words[start + 2u];
    MeshLight light;
    light.origin = asfloat(a.xyz);
    light.instance = a.w;
    light.edge_ab = asfloat(b.xyz);
    light.source_triangle = b.w;
    light.edge_ac = asfloat(c.xyz);
    light.cdf = asfloat(c.w);
    return light;
}

float mesh_light_pdf(uint index, MeshLight light, float distance, float3 direction)
{
    const float mass = light.cdf - (index == 0 ? 0.0 : load_mesh_light(max(index, 1u) - 1u).cdf);
    // dOmega = abs(n.w) dA / distance². The cross product already includes
    // twice the triangle's transformed area, even under nonuniform scaling.
    const float projected = abs(dot(cross(light.edge_ab, light.edge_ac), direction));
    const float density = 2.0 * mass * distance * distance / projected;
    return projected > 0.0 && isfinite(density) ? density : 0.0;
}

float power_weight(float selected, float other)
{
    const float ratio = other / selected;
    return rcp(1.0 + ratio * ratio);
}

public float continuation_emission_weight(uint count, RayHit hit, float3 direction, float bsdf_pdf)
{
    // Source triangle IDs survive BLAS packing and are scoped by placement.
    uint first = 0;
    uint end = count;
    while (first < end)
    {
        const uint mid = (first + end) / 2;
        const MeshLight light = load_mesh_light(mid);
        if (light.instance < hit.surface_row || (light.instance == hit.surface_row && light.source_triangle < hit.source_triangle))
        {
            first = mid + 1;
        }
        else
        {
            end = mid;
        }
    }
    if (first < count)
    {
        const MeshLight light = load_mesh_light(first);
        if (light.instance == hit.surface_row && light.source_triangle == hit.source_triangle)
        {
            return power_weight(bsdf_pdf, mesh_light_pdf(first, light, hit.distance, direction));
        }
    }
    return 1.0;
}

public float3 mesh_direct_lighting(uint count, float3 origin, RaySurfaceMaterial receiver, PathBoundary boundary,
        float3 view, float3 sample_value, uint coverage_seed, SurfaceLobes enabled, bool skip_null)
{
    uint first = 0;
    uint end = count;
    while (first < end)
    {
        const uint mid = (first + end) / 2;
        if (load_mesh_light(mid).cdf <= sample_value.x)
        {
            first = mid + 1;
        }
        else
        {
            end = mid;
        }
    }
    const MeshLight light = load_mesh_light(first);
    const float root = sqrt(sample_value.y);
    const float3 offset = (light.origin - origin) + root * lerp(light.edge_ab, light.edge_ac, sample_value.z);
    const float distance = length(offset);
    if (!(distance > 0.0 && dot(receiver.geometric_normal, offset) > 0.0))
    {
        return 0.0;
    }
    const float3 direction = offset / distance;
    const float light_pdf = mesh_light_pdf(first, light, distance, direction);
    if (!(light_pdf > 0.0))
    {
        return 0.0;
    }
    // Both proposals use the same nearest-surface test, including winding,
    // coverage and null interfaces. A reversed shadow query would change the
    // integral for one-sided emitters and non-shadow-casting geometry.
    RayHit hit;
    if (!ray_nearest(origin, direction, 0.0, distance * 1.001, hit, true, coverage_seed, false, skip_null) ||
            hit.surface_row != light.instance || hit.source_triangle != light.source_triangle)
    {
        return 0.0;
    }
    // This estimates the same first reflection as a BSDF ray reaching
    // emission. Both estimators use the same masked numerator and full PDF.
    const float3 response = path_evaluate_direct(receiver.pbr, boundary, receiver.geometric_normal,
            view, direction, enabled);
    const float bsdf_pdf = path_reflection_pdf(receiver.pbr, boundary, view, direction);
    return response * ray_base_emission(hit) * (power_weight(light_pdf, bsdf_pdf) / light_pdf);
}
