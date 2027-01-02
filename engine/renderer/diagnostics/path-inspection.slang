module path_inspection;

// PathReadback in renderer.cpp. Only the selected lane of the first new
// sample touches the payload. Wavefront passes order this UAV with the
// path work. Offsets 0..87 hold the camera intersection.
public RWByteAddressBuffer inspection : register(u0, space3);
static bool selected_sample;
static float3 diffuse_share;
static float3 direct_throughput;

// TransportTerm order. Attenuation stays in the throughput that carries
// an event. Neither a null boundary nor pure extinction adds radiance.
static const uint unlit_term = 0u, emission_term = 1u;
static const uint direct_diffuse_term = 2u, direct_specular_term = 3u;
static const uint indirect_diffuse_term = 4u, indirect_specular_term = 5u;
static const uint transmission_term = 6u, media_term = 7u, background_term = 8u;

public void select_sample(uint2 pixel, bool first)
{
    selected_sample = first && all(pixel == inspection.Load2(0));
    direct_throughput = 1.0;
}

public void inspect_response(float3 diffuse, float3 total)
{
    // The chosen proposal is not the receiving lobe. Both components
    // use the same PDF, MIS, transmittance and roulette factors.
    diffuse_share = select(total > 0.0, diffuse / max(total, 1.e-38), float3(0.0));
}

void add_term(uint term, float3 value)
{
    const uint address = 88u + term * 12u;
    inspection.Store3(address, asuint(asfloat(inspection.Load3(address)) + value));
}

void add_reflection(uint diffuse, float3 value, float3 share)
{
    add_term(diffuse, value * share);
    add_term(diffuse + 1u, value * (1.0 - share));
}

public void inspect_continuation(bool transmitted)
{
    if (selected_sample)
    {
        inspection.Store(208, transmitted ? transmission_term : indirect_diffuse_term);
        inspection.Store3(212, asuint(diffuse_share));
    }
}

public void inspect_medium()
{
    if (selected_sample)
        inspection.Store(208, media_term);
}

void add_later(float3 value)
{
    const uint term = inspection.Load(208);
    if (term == indirect_diffuse_term)
        add_reflection(term, value, asfloat(inspection.Load3(212)));
    else if (term == media_term || term == transmission_term)
        add_term(term, value);
}

public void inspect_emission(bool primary, float3 value, float3 unlit)
{
    if (!selected_sample)
        return;
    if (primary)
    {
        add_term(unlit_term, unlit);
        add_term(emission_term, value - unlit);
    }
    else
        add_later(value);
}

public void inspect_miss(bool primary, float3 value)
{
    if (!selected_sample)
        return;
    if (primary)
        add_term(background_term, value);
    else
        add_later(value);
}

public void inspect_direct_throughput(float3 throughput) { direct_throughput = throughput; }

public void inspect_direct(bool primary, bool transmitted, float3 response)
{
    if (!selected_sample)
        return;
    const float3 value = response * direct_throughput;
    if (!primary)
        add_later(value);
    else if (transmitted)
        add_term(transmission_term, value);
    else
        add_reflection(direct_diffuse_term, value, diffuse_share);
}

public void inspect_mesh(bool primary, float3 value)
{
    if (!selected_sample || !any(value != 0.0))
        return;
    if (primary)
        add_reflection(indirect_diffuse_term, value, diffuse_share);
    else
        add_later(value);
}

public void inspect_volume_light(float3 value)
{
    if (selected_sample)
        add_later(value);
}

public void inspect_radiance(float3 radiance)
{
    if (selected_sample)
        inspection.Store3(196, asuint(radiance));
}
