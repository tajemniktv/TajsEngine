import materials.pbr;
import transport.path_dielectric;
import transport.path_scattering;

RWStructuredBuffer<float4> results : register(u0);

[shader("compute")]
[numthreads(64, 1, 1)]
void L3Glass(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x;
    if (i >= 192u) return;

    const uint medium = i / 32u;
    PathInterface boundary = {};
    boundary.from_ior = medium == 1u || medium == 4u ? 1.5 : medium == 3u ? 1.25 : 1.0;
    boundary.to_ior = medium == 1u || medium == 2u ? 1.0 : medium == 4u ? 1.25 : 1.5;
    boundary.material_ior = medium == 2u ? 1.0 : 1.5;
    boundary.thin = medium == 5u;
    PbrSurface glass = {};
    glass.normal = float3(0, 0, 1);
    glass.ior = glass.interface_ior = boundary.material_ior;
    glass.interface_thin = boundary.thin;
    glass.specular_color = float3(1.0);
    glass.specular_factor = 1.0;

    // Hold the normal facet fixed and stratify only the Fresnel event.
    PbrSurface tinted = glass;
    tinted.ior = tinted.interface_ior = 1.5;
    tinted.interface_thin = i >= 96u;
    tinted.roughness = (i / 48u) % 2u == 0u ? 0.0 : 0.5;
    tinted.base_color = 1.0;
    tinted.tangent = float3(1, 0, 0);
    tinted.coat_normal = tinted.normal;
    tinted.transmission = 1.0;
    tinted.specular_color = float3(32, 0, 1);
    const PathInterface optical = {1.0, 1.5, 1.5, tinted.interface_thin};
    const PathBoundary surface = {optical, 1.0, false, true};
    float3 direction, weight;
    bool crosses;
    const bool valid = path_scatter_surface(tinted, surface, tinted.normal, tinted.normal,
            0.5, float2(0), (float(i % 48u) + 0.5) / 48.0, direction, weight, crosses);
    results[588u + i] = float4(weight, valid ? direction.z : 0.0);
    if (i == 48u || i == 144u)
    {
        const PathInterfaceEvaluation through = path_evaluate_interface(optical, tinted, tinted.normal, -tinted.normal);
        results[780u + i / 96u] = float4(through.scattering, through.density);
    }

    const float c = float(1u + (i & 15u)) / 16.0;
    const float3 view = float3(sqrt(1.0 - c * c), 0, c);
    const float event = (i & 16u) != 0u ? 0.999 : 0.0;
    float3 outgoing;
    const bool transmitted = path_transmit_interface(boundary, glass, view, glass.normal, event, outgoing);
    results[i] = float4(path_boundary_fresnel(boundary, glass, c), transmitted ? 1.0 : 0.0);
    results[192u + i] = float4(outgoing, path_interface_delta(boundary, glass) ? 1.0 : 0.0);

    // Evaluate the rough interface along the smooth Snell direction.
    // Reverse both directions in the frame of the opposite side.
    glass.roughness = 0.5;
    if (transmitted && !boundary.thin && boundary.from_ior != boundary.to_ior)
    {
        PathInterface reverse = boundary;
        reverse.from_ior = boundary.to_ior;
        reverse.to_ior = boundary.from_ior;
        const PathInterfaceEvaluation forward = path_evaluate_interface(boundary, glass, view, outgoing);
        const PathInterfaceEvaluation backward = path_evaluate_interface(reverse, glass, -outgoing, -view);
        results[396u + i] = float4(forward.scattering.x, forward.density, backward.scattering.x, backward.density);
    }
    else
    {
        results[396u + i] = float4(0);
    }

    // At normal incidence the GGX peak and both Jacobians have closed forms.
    if ((i & 15u) == 15u)
    {
        const PathInterfaceEvaluation lobe = path_evaluate_interface(boundary, glass, glass.normal,
            (i & 16u) != 0u ? -glass.normal : glass.normal);
        results[384u + i / 16u] = float4(lobe.scattering, lobe.density);
    }
}
