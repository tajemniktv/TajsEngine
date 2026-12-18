import materials.pbr;
import materials.fiber;
import transport.path_dielectric;
import transport.path_scattering;
import transport.path_medium;

RWTexture2D<float4> result : register(u0);

float4 fiber_contract(uint index, PbrSurface material)
{
    material.hair = true;
    material.ior = 1.55;
    material.fiber.absorption = float3(0.1, 0.5, 1.3);
    material.fiber.beta_m = material.fiber.beta_n = index >= 20u && index <= 22u ? 0.5 : 0.3;
    material.fiber.alpha_degrees = index >= 20u && index <= 22u ? 2.0 : 0.0;
    const float3 view = index == 19u ? float3(0.0, 0.6, 0.8) : material.normal;
    if (index == 20u || index == 22u)
    {
        material.fiber.absorption = 0.0;
    }
    if (index == 19u)
    {
        material.fiber.absorption = 100.0;
    }
    if (index == 23u)
    {
        material.fiber.beta_m = material.fiber.beta_n = 0.0;
        material.ior = 1.0;
        material.fiber.absorption = 0.0;
    }
    const FiberContext fiber = pbr_fiber_context(material, view);
    const PathBoundary boundary = {};
    if (index == 16u)
    {
        return float4(fiber.attenuation[0] + fiber.attenuation[1] + fiber.attenuation[2] + fiber.attenuation[3], 1.0);
    }
    if (index <= 19u)
    {
        const float3 direction = index == 18u ? -material.normal : reflect(-view, material.normal);
        const float3 response = path_evaluate_direct(material, boundary, material.normal, view, direction);
        return float4(response, 1.0);
    }
    if (index == 20u)
    {
        float3 integral = 0.0;
        [loop] for (uint row = 0u; row < 48u; ++row)
        {
            const float sine = 2.0 * ((float(row) + 0.5) / 48.0) - 1.0;
            const float cosine = sqrt(1.0 - sine * sine);
            [loop] for (uint col = 0u; col < 64u; ++col)
            {
                const float phi = 2.0 * pbr_pi * ((float(col) + 0.5) / 64.0);
                const float3 local = float3(sine, cosine * float2(cos(phi), sin(phi)));
                const FiberEvaluation evaluation = fiber_evaluate(fiber, local);
                integral += float3(evaluation.response.x, evaluation.pdf, local.z < 0.0 ? evaluation.pdf : 0.0);
            }
        }
        // Uniform (sin(theta), phi) cells each subtend the same solid angle.
        return float4(integral * (4.0 * pbr_pi / (48.0 * 64.0)), 1.0);
    }
    if (index == 23u)
    {
        float3 direction, weight;
        bool refracts;
        const bool valid = path_scatter_surface(material, boundary, material.normal, view,
                0.0, float2(0.0, 1.0), 0.0, direction, weight, refracts);
        return float4(weight, valid && !refracts && direction.z < 0.0 ? 1.0 : 0.0);
    }
    float3 accumulated = 0.0;
    float backward_count = 0.0;
    float valid_count = 0.0;
    const uint samples = 2048u;
    [loop] for (uint sample = 0u; sample < samples; ++sample)
    {
        const float choice = (float(sample) + 0.5) / float(samples);
        const float2 xi = frac(float(sample) * float2(0.754877666, 0.569840291) + 0.5);
        float3 direction, weight;
        bool refracts;
        if (path_scatter_surface(material, boundary, material.normal, view,
                choice, xi, 0.0, direction, weight, refracts) && !refracts)
        {
            accumulated += weight;
            backward_count += direction.z < 0.0 ? 1.0 : 0.0;
            valid_count += 1.0;
        }
    }
    return float4(accumulated / float(samples), (index == 21u ? valid_count : backward_count) / float(samples));
}

[numthreads(16, 1, 1)]
void PbrtTransportMath(uint3 thread : SV_DispatchThreadID)
{
    const uint index = thread.x;
    if (index >= 32u) return;
    PbrSurface material = {};
    material.normal = material.coat_normal = float3(0.0, 0.0, 1.0);
    material.tangent = float3(1.0, 0.0, 0.0);
    material.base_color = material.specular_color = 1.0;
    material.specular_factor = material.transmission = 1.0;
    material.ior = material.interface_ior = 1.5;
    if (index >= 24u)
    {
        material.specular_factor = material.transmission = 0.0;
        material.roughness = 1.0;
        const PathBoundary diffuse = {};
        const SurfaceLobes enabled = {true, false, false};
        const float2 xi = float2(float(index % 4u) * 0.25, index < 28u ? 0.36 : 0.64);
        float3 direction, weight;
        float pdf;
        bool refracts;
        const bool valid = path_scatter_surface(material, diffuse, material.normal, material.normal,
                0.5, xi, 0.0, direction, weight, refracts, pdf, enabled);
        result[uint2(index, 0u)] = float4(direction, valid && !refracts ? pdf : -1.0);
        return;
    }
    if (index >= 16u)
    {
        result[uint2(index, 0u)] = fiber_contract(index, material);
        return;
    }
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
        value = float4(path_medium_transmittance(medium, float3(0.0), float3(0.0, 0.0, 1.0),
                index == 10u ? 2.0 : 3.402823466e38), 1.0);
    }
    else if (index < 14u)
    {
        const PathMedium medium = path_homogeneous_medium(float3(0.2, 0.3, 0.4), float3(0.1, 0.2, 0.3), 0.4);
        value = float4(index == 12u ? medium.extinction : medium.scattering_albedo, medium.phase_g);
    }
    else
    {
        material.interface_ior = 0.0;
        value = float4(material_beer_filter(float3(0.0, 0.5, 1.0), 1.0, 2.0),
                path_interface_delta(boundary, material) ? 1.0 : 0.0);
    }
    result[uint2(index, 0u)] = value;
}
