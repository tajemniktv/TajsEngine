import materials.pbr;
import transport.path_dielectric;
import transport.path_scattering;
import transport.path_medium;

RWTexture2D<float4> result : register(u0);

[numthreads(16, 1, 1)]
void PbrtTransportMath(uint3 thread : SV_DispatchThreadID)
{
    const uint index = thread.x;
    if (index >= 16u) return;
    PbrSurface material = {};
    material.normal = material.coat_normal = float3(0.0, 0.0, 1.0);
    material.tangent = float3(1.0, 0.0, 0.0);
    material.base_color = material.specular_color = 1.0;
    material.specular_factor = material.transmission = 1.0;
    material.ior = material.interface_ior = 1.5;
    PathInterface boundary = {1.0, 1.5, 1.5, false};
    float4 value = 0.0;
    if (index < 4u)
    {
        float3 view = float3(0.5, 0.0, sqrt(0.75));
        if (index > 0u)
        {
            material.ior = material.interface_ior = 0.763;
            boundary = {1.0, 0.763, 0.763, false};
        }
        if (index == 2u) view = float3(sqrt(0.75), 0.0, 0.5);
        if (index == 3u) boundary = {0.763, 1.0, 0.763, false};
        float3 direction;
        const bool transmitted = path_transmit_interface(boundary, material, view, material.normal, 0.99, direction);
        value = float4(direction, transmitted ? 1.0 : 0.0);
    }
    else if (index < 6u)
    {
        material.interface_thin = index == 5u;
        boundary.thin = material.interface_thin;
        value = float4(path_boundary_fresnel(boundary, material, 1.0), 1.0);
    }
    else if (index < 10u || index == 14u)
    {
        if (index == 7u || index == 14u)
        {
            material.interface_thin = boundary.thin = true;
        }
        if (index == 9u)
        {
            material.ior = material.interface_ior = 1.0;
            material.roughness = 0.8;
            boundary = {1.0, 1.0, 1.0, false};
        }
        if (index == 14u) material.base_color = float3(0.4, 0.6, 0.8);
        PathBoundary surface = {boundary, 1.0, false, false};
        float3 direction, weight;
        bool transmitted;
        const bool valid = path_scatter_surface(material, surface, material.normal, material.normal,
                0.5, float2(0.25, 0.75), index == 8u ? 0.0 : 0.99, direction, weight, transmitted);
        value = float4(valid ? weight : float3(-1.0), transmitted ? 1.0 : 0.0);
    }
    else if (index < 12u)
    {
        const PathMedium medium = path_homogeneous_medium(float3(0.2, 0.0, 0.4), 0.0, 0.0);
        value = float4(path_medium_transmittance(medium, index == 10u ? 2.0 : 3.402823466e38), 1.0);
    }
    else if (index < 14u)
    {
        const PathMedium medium = path_homogeneous_medium(float3(0.2, 0.3, 0.4), float3(0.1, 0.2, 0.3), 0.4);
        value = float4(index == 12u ? medium.extinction : medium.scattering_albedo, medium.phase_g);
    }
    else
    {
        material.interface_ior = 0.0;
        value = float4(path_beer_filter(float3(0.0, 0.5, 1.0), 1.0, 2.0),
                path_interface_delta(boundary, material) ? 1.0 : 0.0);
    }
    result[uint2(index, 0u)] = value;
}
