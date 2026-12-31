module secondary_hit;

import frame.frame_data;
import transport.ray_query;
import transport.ray_surface;
import materials.material_layers;
import geometry.scene_instance;
import materials.material_sampling;

// Only alternative probe/reflection PSOs import this file. The same optional
// UAV root as diagnostics is bound to the calling view's two-bank table.
RWByteAddressBuffer secondary : register(u0, space3);
uint entries() { return uint(probe_controls.z); }
uint flags() { return uint(probe_controls.w); }
uint bank_size() { return 64u + 68u * entries(); }
uint current_bank() { return (flags() & 1u) * bank_size(); }
bool measure() { return (flags() & 4u) != 0u; }

void count_event(uint offset, bool glossy)
{
    if (measure())
    {
        uint previous;
        secondary.InterlockedAdd(current_bank() + (glossy ? 32u : 0u) + offset * 4u, 1u, previous);
    }
}

public void secondary_query(bool glossy)
{
    count_event(7u, glossy);
}

public void secondary_miss(bool glossy)
{
    count_event(6u, glossy);
}

public bool reduced_probe_hit(RayHit hit)
{
    if ((flags() & 8u) == 0u)
    {
        return false;
    }
    const GpuSurfaceMaterial base = scene_instances[hit.surface_row].material;
    const GpuMaterialLayers layers = base.layers;
    const GpuAdvancedMaterial advanced = advanced_materials[hit.surface_row];
    // Only the base detail normal is omitted. Smooth interpolated normals,
    // tint, emission, factors, coverage, sidedness and visibility are shared.
    // Height scale defaults to one. The bound height map enables bump shading.
    return base.textures.z != 0u && base.material_factors.y == 0.0 && base.emission_cutoff.w == 0.0 &&
        (uint(layers.diffuse_transmission.w) & ~512u) == 0u && layers.coat.y == 0.0 && !any(layers.sheen.rgb != 0.0) &&
        layers.transmission.x == 0.0 && layers.transmission.y == 0.0 && layers.attenuation.w == 0.0 &&
        !material_uses_specular_glossiness(advanced) && !any(advanced.scatter_retroreflection.xz != 0.0) &&
        advanced.scatter_maps.w == 0u && !any(base.emission_cutoff.rgb != 0.0) &&
        advanced.iridescence.x == 0.0 && advanced.anisotropy_glossiness.x == 0.0 &&
        advanced.masked_maps.x == 0u && advanced.masked2_maps.x == 0u &&
        !any(advanced.modifier_metallic_maps != 0u) && advanced.medium_inside_scattering.w == 0.0;
}

public void record_probe_sample(uint sample, uint4 record)
{
    if (measure())
    {
        secondary.Store4(2u * bank_size() + 16u * sample, record);
    }
}

public void record_probe_hit(uint sample, RayHit hit, RaySurfaceMaterial material, bool reduced)
{
    const uint state = (hit.front_face ? 1u : 0u) | (reduced ? 2u : 0u) |
        (material.pbr.transmission > 0.0 ? 4u : 0u) | (material.pbr.coat > 0.0 ? 8u : 0u) |
        (any(material.emission > 0.0) ? 16u : 0u) | (scene_instances[hit.surface_row].material.emission_cutoff.w > 0.0 ? 32u : 0u);
    record_probe_sample(sample, uint4(hit.surface_row + 1u, hit.source_triangle, asuint(hit.distance), state));
}

public float3 secondary_direct(RayHit hit, RaySurfaceMaterial material, float3 view,
        float bias, bool shadows, bool glossy)
{
    count_event(0u, glossy);
    if (entries() == 0u)
    {
        return ray_surface_direct(hit, material, view, bias, 0u, shadows);
    }
    count_event(1u, glossy);
    // Hash only locates a candidate. The full key includes outgoing direction,
    // position, primitive and side, barycentrics, shadow policy and bias.
    // The host rejects a different publication or a skipped producer.
    const uint4 a = uint4(asuint(hit.position), hit.surface_row);
    const uint4 b = uint4(asuint(view), asuint(bias) | (shadows ? 0u : 0x80000000u));
    const uint4 c = uint4(asuint(hit.barycentrics), hit.source_triangle, hit.front_face ? 1u : 0u);
    const uint hash = coverage_hash(a.x ^ coverage_hash(a.y) ^ coverage_hash(a.z + a.w) ^ c.z);
    const uint slot = hash & (entries() - 1u);
    const uint claim = 64u + slot * 4u;
    const uint entry = 64u + entries() * 4u + slot * 64u;
    const uint previous = bank_size() - current_bank();
    if ((flags() & 2u) != 0u && secondary.Load(previous + claim) != 0u)
    {
        const uint source = previous + entry;
        if (all(a == secondary.Load4(source)) && all(b == secondary.Load4(source + 16u)) &&
                all(c == secondary.Load4(source + 32u)))
        {
            // No write on a hit. It cannot survive for a second reuse.
            count_event(2u, glossy);
            return asfloat(secondary.Load3(source + 48u));
        }
        count_event(5u, glossy);
    }

    const float3 fresh = ray_surface_direct(hit, material, view, bias, 0u, shadows);
    if (all(isfinite(fresh)))
    {
        uint taken;
        secondary.InterlockedCompareExchange(current_bank() + claim, 0u, 1u, taken);
        if (taken == 0u)
        {
            const uint destination = current_bank() + entry;
            secondary.Store4(destination, a);
            secondary.Store4(destination + 16u, b);
            secondary.Store4(destination + 32u, c);
            secondary.Store3(destination + 48u, asuint(fresh));
            count_event(3u, glossy);
        }
        else
        {
            count_event(4u, glossy);
        }
    }
    return fresh;
}
