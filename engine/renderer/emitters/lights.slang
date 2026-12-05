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
    public uint padding;
};

public StructuredBuffer<AnalyticLight> scene_lights : register(t116);

public bool local_light_incident(AnalyticLight light, float3 world, out float3 direction_to_emitter,
        out float3 incident, out float distance)
{
    const float3 separation = light.position - world;
    const float distance_squared = dot(separation, separation);
    const float range_squared = light.range * light.range;
    direction_to_emitter = 0;
    incident = 0;
    distance = 0;
    if (distance_squared <= 1e-12 || distance_squared >= range_squared)
    {
        return false;
    }

    distance = sqrt(distance_squared);
    direction_to_emitter = separation / distance;
    float profile = 1.0;
    if (light.kind == 2u)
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
