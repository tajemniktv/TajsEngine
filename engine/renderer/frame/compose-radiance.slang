import frame.frame_data;
import frame.atmosphere_view;
import indirect.screen_diffuse;
import materials.environment_lighting;

Texture2D<float4> reflected_radiance : register(t1);
Texture2D<float4> base_lighting : register(t125);

cbuffer CompositionOptions : register(b1)
{
    uint include_reflections;
    float reflection_weight;
    float ssil_radius;
    float ssil_strength;
    uint coordinated_specular;
    uint indirect_debug;
    uint reflection_source;
};

// Mirrors IndirectDebug in frame_options.h.
static const uint diffuse_weights = 1u;
static const uint diffuse_radiance = 2u;
static const uint specular_weights = 3u;
static const uint specular_radiance = 4u;

float3 compose_specular(float3 color, float2 position, float4 reflected)
{
    const int3 pixel = int3(int2(position), 0);
    const float3 response = pass_input.Load(pixel).rgb;
    const float depth = camera_depth.Load(pixel);
    const float4 surface = shading_normal.Load(pixel);
    const float4 geometry = geometric_normal.Load(pixel);
    const bool diagnostic = indirect_debug == specular_weights || indirect_debug == specular_radiance;
    if (!(depth < 1.0 && any(response > 0.0) && dot(surface.xyz, surface.xyz) > 0.5 && dot(geometry.xyz, geometry.xyz) > 0.5))
    {
        return diagnostic ? float3(0.0) : color;
    }

    // Both tracers already fade confidence with roughness, range and
    // reliability. Whatever they do not resolve stays in the original IBL.
    const float strength = saturate(reflection_weight);
    const float weight = saturate(reflected.a) * strength;
    if (indirect_debug == specular_weights)
    {
        const float screen = reflection_source == 2u ? clamp(reflected.r * strength, 0.0, weight) :
                (reflection_source == 1u ? 0.0 : weight);
        return float3(screen, weight - screen, 1.0 - weight);
    }
    if (!diagnostic && weight <= 0.0)
    {
        return color;
    }
    const float3 world = surface_position(position, depth, geometry);
    const float3 direction = reflect(-surface_view_direction(world), normalize(surface.xyz));
    const float3 environment = reflection_environment(direction, saturate(surface.w)) *
            surface_atmosphere_transmittance(position, depth);
    // Screen and ray radiance include camera attenuation. Apply the receiver
    // response once, leaving direct, emission and every other lobe untouched.
    if (indirect_debug == specular_radiance)
    {
        return lerp(environment, reflected.rgb, weight) * response;
    }
    return max(0.0, color + (reflected.rgb - environment) * response * weight);
}

float4 compose_radiance(float2 position, bool screen_diffuse)
{
    const int3 pixel = int3(int2(position), 0);
    float3 color = base_lighting.Load(pixel).rgb;
    if (screen_diffuse)
    {
        color = compose_screen_diffuse(color, position, ssil_radius, ssil_strength,
                indirect_debug == diffuse_weights, indirect_debug == diffuse_radiance);
        if (indirect_debug == diffuse_weights || indirect_debug == diffuse_radiance)
        {
            return float4(color, 0.0);
        }
    }
    const float4 reflection = include_reflections != 0u ? reflected_radiance.Load(pixel) : float4(0.0);
    if (coordinated_specular != 0u)
    {
        color = compose_specular(color, position, reflection);
    }
    else if (include_reflections != 0u)
    {
        color += reflection.rgb * (reflection.a * reflection_weight);
    }
    // Alpha carries view-layer reactivity, not background opacity. Ordered blending
    // accumulates it independently of the scene-linear radiance in RGB.
    return float4(color, 0.0);
}

float4 ComposeRadiance(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    return compose_radiance(position.xy, false);
}

float4 ComposeScreenDiffuse(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    return compose_radiance(position.xy, true);
}
