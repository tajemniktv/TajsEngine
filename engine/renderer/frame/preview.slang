import frame.frame_data;
import frame.surface_history;
import postprocess.display;

cbuffer Preview : register(b1)
{
    uint preview_mode;
    float exposure_ev;
    uint eye_adaptation;
    float camera_near;
    float camera_far;
    float low_light_desaturation;
};

StructuredBuffer<uint2> preview_data : register(t1);
StructuredBuffer<SurfaceInstance> preview_instances : register(t138);
Texture2D<uint2> triangle_ids : register(t135);
Texture2D<uint2> surface_ids : register(t124);

struct PreviewVertexOutput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

PreviewVertexOutput PreviewVertex(uint index : SV_VertexID)
{
    PreviewVertexOutput output;
    output.uv = float2((index << 1) & 2, index & 2);
    output.position = float4(output.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
}

uint hash_id(uint value)
{
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    return value ^(value >> 16u);
}

float4 identity_color(uint key)
{
    const uint color = hash_id(key);
    return float4(0.18 + 0.82 * float3(color & 255u, (color >> 8u) & 255u, (color >> 16u) & 255u) / 255.0, 1);
}

float4 PreviewPixel(PreviewVertexOutput input) : SV_Target
{
    if ((preview_mode >= 9u && preview_mode <= 14u) || preview_mode == 27u)
    {
        const uint2 hit = triangle_ids.Load(int3(int2(input.position.xy), 0));
        if (hit.x == 0u)
            return float4(0, 0, 0, 1);
        if (preview_mode == 13u || preview_mode == 14u)
        {
            // Diagnostics bind the cluster ranges in place of exposure.
            const uint2 range = preview_data[hit.x - 1u];
            if (range.y == 0u)
                return float4(0.5, 0.5, 0.5, 1);
            const uint primitive = hit.y & 0x7fffffffu;
            uint lo = 0u, hi = range.y;
            while (lo < hi)
            {
                const uint mid = lo + ((hi - lo) >> 1u);
                if (primitive < preview_data[range.x + mid].x)
                    hi = mid;
                else
                    lo = mid + 1u;
            }
            if (lo == range.y)
                return float4(1, 0, 1, 1);
            if (preview_mode == 13u)
                return identity_color(hit.x ^ hash_id(lo + 1u));
            const uint height = preview_data[range.x + lo].y;
            if (height == 0u)
                return float4(0, 1, 0, 1);
            return height == 1u ? float4(1, 0.75, 0, 1) : float4(1, 0, 0, 1);
        }
        if (preview_mode == 27u)
        {
            const uint flags = preview_instances[hit.x - 1u].has_previous;
            return simplified_face(flags, hit.y & 0x7fffffffu) ? float4(1, 0.5, 0, 1) : float4(0, 0.75, 1, 1);
        }
        if (preview_mode == 12u)
        {
            const uint backing = (preview_instances[hit.x - 1u].has_previous >> 2u) & 3u;
            if (backing == 2u)
                return float4(0, 0.75, 1, 1);
            if (backing == 1u)
                return float4(1, 0.5, 0, 1);
            return float4(0.5, 0.5, 0.5, 1);
        }
        if (preview_mode == 11u)
            return (hit.y & 0x80000000u) != 0u ? float4(0, 1, 0, 1) : float4(1, 0.5, 0, 1);
        return identity_color(hit.x ^ (preview_mode == 10u ? hash_id(1u + (hit.y & 0x7fffffffu)) : 0u));
    }
    if (preview_mode == 7u)
    {
        const uint2 id = surface_ids.Load(int3(int2(input.position.xy), 0));
        if (all(id == 0u))
        {
            return float4(0, 0, 0, 1);
        }
        return identity_color(id.x ^ hash_id(id.y));
    }
    const float4 value = pass_input.SampleLevel(point_clamp, input.uv, 0);
    if (preview_mode == 26u)
        return value.r > 0.0 ? identity_color(uint(value.r) ^ hash_id(uint(value.g) | (uint(value.b) << 16u))) : float4(0, 0, 0, 1);
    if (preview_mode == 15u)
    {
        const float span = camera_far > 0.0 ? camera_far : 1000.0;
        return float4((value.r > 0.0 ? saturate(1.0 - value.r / span) : 0.0).xxx, 1);
    }
    if (preview_mode == 16u)
        return float4(value.w > 0.0 ? 0.5 + 0.5 * value.xyz / (1.0 + abs(value.xyz)) : float3(0), 1);
    if (preview_mode == 17u)
        return value.r > 0.0 ? identity_color(uint(value.r)) : float4(0, 0, 0, 1);
    if (preview_mode == 20u)
        return float4(any(isnan(value.rgb)) ? 1.0 : 0.0, any(isinf(value.rgb)) ? 1.0 : 0.0, 0, 1);
    if (preview_mode == 21u)
    {
        const float luminance = dot(value.rgb, float3(0.2126, 0.7152, 0.0722));
        return float4(display_rgb(luminance.xxx), 1);
    }
    if (preview_mode == 22u)
        return float4(1,1,1,1);
    if (preview_mode == 23u)
        return float4(display_rgb(value.rgb), 1);
    if (preview_mode == 24u || preview_mode == 25u)
    {
        if (!(value.r >= 0.0 && value.r < 1.0))
            return float4(0,0,0,1);
        if (preview_mode == 25u)
            return float4(exposure_ev == 3.0 ? float3(1,.4,.1) : float3(.1,.8,1),1);
        uint width, height;
        pass_input.GetDimensions(width,height);
        const float2 uv = (floor(input.uv * float2(width,height)) + .5) / float2(width,height);
        const float2 ndc = uv * float2(2,-2) + float2(-1,1);
        const float4 world = mul(float4(ndc,value.r,1), surface_inverse_view_projection);
        const float4 near_point = mul(float4(ndc,0,1), surface_inverse_view_projection);
        const float3 origin = camera_clip_distances.z != 0.0 ? near_point.xyz / near_point.w : camera_position.xyz;
        const float distance = length(world.xyz / world.w - origin);
        const float shade = saturate(1.0 - log2(1.0 + distance) / log2(1.0 + (camera_far > 0.0 ? camera_far : 1000.0)));
        return float4(shade.xxx,1);
    }
    if (preview_mode == 8u)
        return float4(frac(value.xy), 0, 1);
    if (preview_mode == 6u)
    {
        const float2 signed_motion = clamp(value.xy * 10.0, -0.5, 0.5);
        return value.w > 0.5 ? float4(0.5 + signed_motion, 0.5, 1) : float4(0, 0, 0, 1);
    }
    if (preview_mode == 1)
    {
        return float4(value.rrr, 1);
    }
    if (preview_mode == 2)
    {
        if (value.r >= 1.0)
        {
            return float4(0.0, 0.0, 0.0, 1.0);
        }
        const float distance = camera_linear_depth(value.r);
        const float shade = saturate(1.0 - log2(1.0 + distance) / log2(1.0 + (camera_far > 0.0 ? camera_far : 1000.0)));
        return float4(shade.xxx, 1.0);
    }
    if (preview_mode == 3)
    {
        const float3 normal_color = dot(value.xyz,
                value.xyz) > 0.25 ? 0.5 + 0.5 * value.xyz : float3(0.0);
        return float4(normal_color, 1);
    }
    if (preview_mode == 5)
    {
        return float4(linear_to_srgb(saturate(value.rgb)), 1);
    }
    float3 light = value.rgb;
    if (preview_mode == 4)
    {
        light *= value.a;
    }
    else if (eye_adaptation != 0)
    {
        const float2 state = asfloat(preview_data[0]);
        const float luminance = dot(max(light, 0.0), float3(0.2126, 0.7152, 0.0722));
        // Bright local sources can still stimulate color vision at night.
        const float perceived = max(state.y, log2(max(luminance, 1e-6)) - 1.0);
        const float night = 1.0 - smoothstep(log2(0.003), log2(3.0), perceived);
        light = lerp(light, luminance.xxx, night * low_light_desaturation) * state.x;
    }
    return float4(display_rgb(light * exp2(exposure_ev)), 1);
}
