module path_scattering;

#if defined(TAJS_INSPECT_PATH)
import diagnostics.path_inspection;
#endif
import materials.pbr;
import materials.fiber;
import transport.path_dielectric;

public struct PathBoundary
{
    public PathInterface interface_data;
    public float fraction;
    public bool exiting;
    public bool optical_only;
};

struct PathFrame
{
    float3 tangent;
    float3 bitangent;
    float3 normal;
};

PathFrame path_frame(float3 normal)
{
    const float3 axis = abs(normal.z) < 0.999 ? float3(0, 0, 1) : float3(0, 1, 0);
    const float3 tangent = normalize(cross(axis, normal));
    return
    {
        tangent, cross(normal, tangent), normal
    };
}

float3 path_local(PathFrame frame, float3 vector)
{
    return float3(dot(frame.tangent, vector), dot(frame.bitangent, vector), dot(frame.normal,
                    vector));
}

float3 path_world(PathFrame frame, float3 vector)
{
    return vector.x * frame.tangent + vector.y * frame.bitangent + vector.z * frame.normal;
}

float3 path_cosine_sample(float2 xi)
{
    const float azimuth = 2.0 * pbr_pi * xi.x;
    const float radius = sqrt(xi.y);
    return float3(radius * float2(cos(azimuth), sin(azimuth)), sqrt(1.0 - xi.y));
}

float3 path_visible_normal(float3 normal, float3 view, float alpha, float2 xi)
{
    const PathFrame frame = path_frame(normal);
    const float3 half_vector = pbr_sample_ggx_vndf(path_local(frame, view), alpha, xi);
    return path_world(frame, half_vector);
}

static const uint path_diffuse_reflection = 0u;
static const uint path_diffuse_transmission = 1u;
static const uint path_gloss_reflection = 2u;
static const uint path_coat_reflection = 3u;
static const uint path_sheen_reflection = 4u;
static const uint path_optical_interface = 5u;
static const uint path_lobe_count = 6u;

float path_luminance(float3 rgb)
{
    return dot(rgb, float3(0.2126, 0.7152, 0.0722));
}

float3 path_interface_tint(PbrSurface material, PathBoundary boundary)
{
    // Tint belongs at the first surface transmission. Only the medium
    // attenuates the radiance on the way to the exit.
    return boundary.exiting ? float3(1.0) : material.base_color;
}

float path_remaining_dielectric(PbrSurface material, PathBoundary boundary)
{
    // The conductor keeps its whole reflective share even at transmission=1.
    return boundary.fraction > 0.0 ? 1.0 - pbr_specular_transmission(material) : 1.0;
}

void path_lobe_probabilities(PbrSurface material, PathBoundary boundary, float3 view,
        out float probabilities[path_lobe_count])
{
    const float nv = saturate(dot(material.normal, view));
    const float4 dielectric = pbr_dielectric(material);
    const float dielectric_share =(1.0 - material.metallic) * path_remaining_dielectric(material,
            boundary);
    const float diffuse_share = dielectric_share * pbr_diffuse_transmittance(material, nv);
    probabilities[path_diffuse_reflection] = boundary.optical_only ? 0.0 :
    diffuse_share *(1.0 - material.diffuse_transmission) * path_luminance(material.base_color);
    probabilities[path_diffuse_transmission] = boundary.optical_only ? 0.0 :
    diffuse_share * material.diffuse_transmission * path_luminance(
            material.diffuse_transmission_color);
    if (!boundary.optical_only && pbr_thin_scatter(material) > 0.0)
    {
        const float crossing = pbr_diffuse_transmittance(material, nv);
        probabilities[path_diffuse_reflection] += crossing * path_luminance(pbr_scatter_albedo(material, false));
        probabilities[path_diffuse_transmission] += crossing * path_luminance(pbr_scatter_albedo(material, true));
    }
    const float3 reflective = dielectric_share * pbr_surface_fresnel(material, dielectric, nv) +
    material.metallic * pbr_surface_fresnel(material, float4(material.base_color, 1.0), nv);
    // All nonzero lobes must retain positive proposal density even when the
    // normal-incidence term happens to be zero at this view direction.
    const float dielectric_proposal =(dielectric_share > 0.0 && (dielectric.a > 0.0 || material.iridescence > 0.0)) ? 0.01 : 0.0;
    const float metallic_proposal = material.metallic > 0.0 ? 0.01 : 0.0;
    probabilities[path_gloss_reflection] = boundary.optical_only ? 0.0 :
    max(path_luminance(reflective), dielectric_proposal + metallic_proposal);
    const float coat_nv = dot(material.coat_normal, view);
    probabilities[path_coat_reflection] = coat_nv > 0.0 ?
    material.coat * lerp(0.04, 1.0, pbr_schlick_weight(coat_nv)) : 0.0;
    probabilities[path_sheen_reflection] = 0.2 * path_luminance(material.sheen_color);
    probabilities[path_optical_interface] = boundary.fraction;

    float total = 0.0;
    [unroll] for (uint lobe = 0u; lobe < path_lobe_count; ++lobe)
    {
        total += probabilities[lobe];
    }
    if (total > 0.0)
    {
        [unroll] for (uint lobe = 0u; lobe < path_lobe_count; ++lobe)
        {
            probabilities[lobe] /= total;
        }
    }
}

// Delta emitters arrive at a known direction, so use the sum of compatible
// scattering lobes and leave the discrete equal-IOR event to continuation.
public float3 path_evaluate_direct(PbrSurface material, PathBoundary boundary,
        float3 geometric_normal,
        float3 view, float3 outgoing, SurfaceLobes enabled)
{
#if defined(TAJS_INSPECT_PATH)
    inspect_response(0.0, 1.0);
#endif
    if (material.hair)
    {
        return enabled.specular ? pbr_fiber_response(material, view, outgoing) : float3(0.0);
    }
    const float gl = dot(geometric_normal, outgoing);
    if (gl < 0.0 ? !enabled.transmission : !(enabled.diffuse || enabled.specular))
    {
        return 0.0;
    }
    const PbrLobes lobes = pbr_evaluate_lobes(material, geometric_normal, view, outgoing,
            gl < 0.0 ? enabled.transmission : enabled.diffuse, enabled.specular);
    const float nl = dot(material.normal, outgoing);
    const bool same_side = gl * nl > 0.0;
    float3 value = lobes.layers;
    if (!boundary.optical_only)
    {
        value += lobes.diffuse + lobes.metallic_reflection +
        lobes.dielectric_reflection * path_remaining_dielectric(material, boundary);
    }
    if (boundary.fraction > 0.0 && same_side && (gl < 0.0 ? enabled.transmission : enabled.specular))
    {
        const PathInterfaceEvaluation optical = path_evaluate_interface(boundary.interface_data,
                material, view, outgoing);
        const float3 tint = dot(material.normal, outgoing) < 0.0 ?
        path_interface_tint(material, boundary) : float3(1.0);
        value += optical.scattering * tint * boundary.fraction * pbr_substrate_transmittance(
                material, view, outgoing);
    }
#if defined(TAJS_INSPECT_PATH)
    inspect_response(boundary.optical_only ? float3(0.0) : lobes.diffuse, value);
#endif
    return value;
}

public float3 path_evaluate_direct(PbrSurface material, PathBoundary boundary, float3 geometric_normal,
        float3 view, float3 outgoing)
{
    const SurfaceLobes all_lobes = {true, true, true};
    return path_evaluate_direct(material, boundary, geometric_normal, view, outgoing, all_lobes);
}

// Sum the same reflection proposals for both sides of the MIS estimator.
// Delta transmission and opposite-side paths have no mesh-light proposal.
float reflection_density(PbrSurface material, float3 view, float3 direction,
        float probabilities[path_lobe_count], float optical_density)
{
    const float nl = dot(material.normal, direction);
    float density = probabilities[path_optical_interface] * optical_density;
    if (dot(material.coat_normal, direction) > 0.0)
    {
        density += probabilities[path_coat_reflection] * pbr_ggx_reflection_pdf(
                material.coat_normal, view, direction, pbr_roughness_alpha(material.coat_roughness));
    }
    if (nl > 0.0)
    {
        density += probabilities[path_diffuse_reflection] * (nl / pbr_pi) +
                probabilities[path_gloss_reflection] * pbr_base_reflection_pdf(material, view, direction) +
                probabilities[path_sheen_reflection] * pbr_charlie_reflection_pdf(material.normal, view,
                        direction, material.sheen_roughness);
    }
    return density;
}

public float path_reflection_pdf(PbrSurface material, PathBoundary boundary, float3 view, float3 outgoing)
{
    float probabilities[path_lobe_count];
    path_lobe_probabilities(material, boundary, view, probabilities);
    return reflection_density(material, view, outgoing, probabilities, 0.0);
}

public bool path_scatter_surface(PbrSurface material, PathBoundary boundary,
        float3 geometric_normal,
        float3 view, float choice, float2 xi, float interface_event,
        out float3 direction, out float3 weight, out bool refracts, out float reflection_pdf,
        SurfaceLobes enabled)
{
#if defined(TAJS_INSPECT_PATH)
    inspect_response(0.0, 1.0);
#endif
    reflection_pdf = 0.0;
    direction = 0.0;
    weight = 0.0;
    refracts = false;
    if (material.hair)
    {
        if (!enabled.specular)
            return false;
        const FiberContext fiber = pbr_fiber_context(material, view);
        const float3 local = fiber_sample(fiber, choice, xi);
        const FiberEvaluation evaluation = fiber_evaluate(fiber, local);
        direction = pbr_surface_world(material, local);
        if (!(evaluation.pdf > 0.0) || !isfinite(evaluation.pdf) || !all(isfinite(direction)))
        {
            return false;
        }
        weight = evaluation.response / evaluation.pdf;
        return all(isfinite(weight));
    }
    float probabilities[path_lobe_count];
    path_lobe_probabilities(material, boundary, view, probabilities);

    uint selected = path_lobe_count;
    float cdf = 0.0;
    [unroll] for (uint lobe = 0u; lobe < path_lobe_count; ++lobe)
    {
        if (selected == path_lobe_count && probabilities[lobe] > 0.0)
        {
            cdf += probabilities[lobe];
            if (choice < cdf)
            {
                selected = lobe;
            }
        }
    }
    if (selected == path_lobe_count)
    {
        return false;
    }
    const float alpha = pbr_roughness_alpha(material.roughness);
    const float coat_alpha = pbr_roughness_alpha(material.coat_roughness);
    bool back = false;
    bool optical_delta = false;
    switch (selected)
    {
        case path_diffuse_reflection:
        case path_diffuse_transmission:
            back = selected == path_diffuse_transmission;
            direction = path_world(path_frame(back ? -material.normal : material.normal),
                    path_cosine_sample(xi));
            break;
        case path_gloss_reflection:
            direction = reflect(-view, pbr_sample_surface_normal(material, view, xi));
            if (material.retroreflection > 0.0 &&
                    choice - (cdf - probabilities[selected]) < probabilities[selected] * material.retroreflection)
            {
                // Reflection-symmetric GGX maps the ordinary VNDF sample to
                // the MRM lobe by reversing its tangent-plane coordinates.
                direction = pbr_retro_view(material.normal, direction);
            }
            break;
        case path_coat_reflection:
            direction = reflect(-view, path_visible_normal(material.coat_normal, view, coat_alpha,
                            xi));
            break;
        case path_sheen_reflection:
            direction = reflect(-view, path_world(path_frame(material.normal), pbr_sample_charlie(
                                    material.sheen_roughness, xi)));
            break;
        case path_optical_interface:
            {
            optical_delta = path_interface_delta(boundary.interface_data, material);
            if (boundary.interface_data.from_ior == boundary.interface_data.to_ior)
            {
                direction = -view;
                back = true;
            }
            else
            {
                const float3 half_vector = optical_delta ? material.normal : pbr_sample_surface_normal(material, view, xi);
                back = path_transmit_interface(boundary.interface_data, material,
                        view, half_vector, interface_event, direction);
            }
            refracts = back;
            break;
        }
    }

    const float nl = dot(material.normal, direction);
    const float gl = dot(geometric_normal, direction);
    const float coat_nl = dot(material.coat_normal, direction);
    // Rejected microfacet samples contribute zero. Keep the original proposal
    // probability rather than resampling until an outgoing direction succeeds.
    if (!all(isfinite(
                            direction)) ||(back ?(nl >= 0.0 || gl >= 0.0) : gl <= 0.0) ||(selected == path_coat_reflection ? coat_nl <= 0.0 :(!back && nl <= 0.0)))
    {
        return false;
    }
    // Keep the full proposal mixture, including its density in mesh MIS.
    // Mask evaluated energy, not the sampled lobe. A diffuse proposal can
    // also return glossy energy and vice versa. A delta has one outcome.
    if (back ? !enabled.transmission : !(enabled.specular || (enabled.diffuse && !optical_delta)))
    {
        return false;
    }
    if (optical_delta)
    {
        const float3 fresnel = path_boundary_fresnel(boundary.interface_data, material, saturate(dot(material.normal, view)));
        const float probability = path_reflection_probability(fresnel);
        const float event_probability = back ? 1.0 - probability : probability;
        if (!(event_probability > 0.0))
        {
            return false;
        }
        const float3 event_weight = (back ? 1.0 - fresnel : fresnel) / event_probability;
        const float eta = boundary.interface_data.from_ior / boundary.interface_data.to_ior;
        const float radiance_scale = back && !boundary.interface_data.thin ? eta * eta : 1.0;
        const float3 tint = back ? path_interface_tint(material, boundary) : float3(1.0);
        weight = event_weight * tint * pbr_substrate_transmittance(material,
                view, direction) *(radiance_scale * boundary.fraction / probabilities[selected]);
        return all(isfinite(weight));
    }

    const PbrLobes lobes = pbr_evaluate_lobes(material, geometric_normal, view, direction,
            back ? enabled.transmission : enabled.diffuse, enabled.specular);
    PathInterfaceEvaluation optical =
    {};
    if (boundary.fraction > 0.0 &&(nl > 0.0 || refracts))
    {
        optical = path_evaluate_interface(boundary.interface_data, material, view, direction);
    }
    float density;
    float3 contribution;
    if (back)
    {
        // Condition on the transmitted lobe so the continuation keeps its
        // sampled boundary event, even where both BTDFs have density.
        density = refracts ? probabilities[path_optical_interface] * optical.density :
        probabilities[path_diffuse_transmission] *(-nl / pbr_pi);
        contribution = refracts ? optical.scattering * path_interface_tint(material,
                boundary) *(boundary.fraction * pbr_substrate_transmittance(material, view,
                        direction)) : lobes.diffuse;
    }
    else
    {
        density = reflection_density(material, view, direction, probabilities, optical.density);
        reflection_pdf = density;
        // The interface PDF still participates in reflection_density when
        // its energy is disabled. Other proposals can generate this direction.
        contribution = lobes.layers;
        if (enabled.specular)
            contribution += optical.scattering * (boundary.fraction * pbr_substrate_transmittance(
                    material, view, direction));
        if (!boundary.optical_only && nl > 0.0)
        {
            contribution += lobes.diffuse + lobes.metallic_reflection +
            lobes.dielectric_reflection * path_remaining_dielectric(material, boundary);
        }
    }
    if (!(density > 0.0) || !isfinite(density))
    {
        return false;
    }
#if defined(TAJS_INSPECT_PATH)
    inspect_response(!back && !boundary.optical_only && nl > 0.0 ? lobes.diffuse : float3(0.0), contribution);
#endif
    weight = contribution / density;
    return all(isfinite(weight));
}

public bool path_scatter_surface(PbrSurface material, PathBoundary boundary, float3 geometric_normal,
        float3 view, float choice, float2 xi, float interface_event,
        out float3 direction, out float3 weight, out bool refracts)
{
    float pdf;
    const SurfaceLobes all_lobes = {true, true, true};
    return path_scatter_surface(material, boundary, geometric_normal, view, choice, xi, interface_event,
            direction, weight, refracts, pdf, all_lobes);
}
