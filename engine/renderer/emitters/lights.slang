module lights;

public struct AnalyticLight
{
    public float3 position;
    public float range;
    public float3 direction;
    public float outer_cosine;
    public float3 radiance;
    public float inner_cosine;
    public uint kind;
    public uint shadows;
    public uint shadow_slice;
    public uint area_samples;
};

public StructuredBuffer<AnalyticLight> scene_lights : register(t116);

public bool directional_shadows_enabled()
{
    uint count, stride;
    scene_lights.GetDimensions(count, stride);
    if (count == 0u)
    {
        return false;
    }
    // Row zero represents the first directional light, or an inert placeholder.
    return scene_lights[0].shadows != 0u;
}

// Keep this 32-byte node layout aligned with emitters/light_tree.h.
public struct LightTreeNode
{
    public float3 minimum;
    public uint light_index;
    public float3 maximum;
    public uint next;
};

public static const uint invalid_light_index = 0xffffffffu;
public StructuredBuffer<LightTreeNode> scene_light_tree : register(t128);

public struct LightIterator
{
    public float3 position;
    public uint cursor;
    public uint light_count;
    public uint node_count;
    public bool linear;
};

public LightIterator light_iterator(float3 position)
{
    uint count, stride, node_count;
    scene_lights.GetDimensions(count, stride);
    scene_light_tree.GetDimensions(node_count, stride);
    // Small lists avoid bounds loads. A missing spatial publication also falls back
    // to the complete table instead of losing lighting.
    return {position, 0u, count, node_count,
        count <= 8u || node_count < count || !all(isfinite(position))};
}

public bool next_light(inout LightIterator iterator, out uint index)
{
    if (iterator.linear)
    {
        index = iterator.cursor++;
        return index < iterator.light_count;
    }
    [loop] while (iterator.cursor < iterator.node_count)
    {
        const LightTreeNode node = scene_light_tree[iterator.cursor];
        if (any(iterator.position < node.minimum) || any(iterator.position > node.maximum))
        {
            iterator.cursor = node.next;
        }
        else if (node.light_index != invalid_light_index)
        {
            iterator.cursor = node.next;
            if (node.light_index < iterator.light_count)
            {
                index = node.light_index;
                return true;
            }
        }
        else
        {
            ++iterator.cursor;
        }
    }
    index = invalid_light_index;
    return false;
}

// Direction points from receiver to emitter. Incident is linear RGB
// illuminance on a perpendicular plane, before visibility or BSDF weighting.
public static const float unbounded_light_distance = 3.402823466e38;

public bool analytic_light_incident(AnalyticLight light, float3 world, out float3 direction_to_emitter,
        out float3 incident, out float distance)
{
    if (light.kind == 0u)
    {
        direction_to_emitter = light.direction;
        incident = light.radiance;
        distance = unbounded_light_distance;
        return true;
    }
    const float3 separation = light.position - world;
    const float distance_squared = dot(separation, separation);
    const float range_squared = light.range * light.range;
    direction_to_emitter = 0;
    incident = 0;
    distance = 0;
    if (distance_squared <= 1e-12 || (light.range > 0.0 && distance_squared >= range_squared))
    {
        return false;
    }

    distance = sqrt(distance_squared);
    direction_to_emitter = separation / distance;
    float profile = 1.0;
    if (light.kind == 3u)
    {
        // One-sided Lambertian surface element, weighted by aperture area.
        const float cosine = saturate(dot(-direction_to_emitter, light.direction));
        // Cycles attenuates linearly in tan(theta). Fold in the Lambertian
        // cosine before dividing to keep grazing directions well-defined.
        // A rounded cosine just below one creates spurious attenuation on
        // the emitter axis, amplified by cot(half spread) for narrow lights.
        const float sine = length(cross(direction_to_emitter, light.direction));
        profile = max(0.0, cosine - light.inner_cosine * sine);
    }
    else if (light.kind == 2u)
    {
        const float cosine = dot(-direction_to_emitter, light.direction);
        const float cone = saturate((cosine - light.outer_cosine) / max(1e-6,
                        light.inner_cosine - light.outer_cosine));
        profile *= cone * cone *(3.0 - 2.0 * cone);
    }
    // A candela at one meter delivers one lux to a perpendicular receiver.
    incident = light.radiance *(profile / distance_squared);
    return profile > 0;
}
