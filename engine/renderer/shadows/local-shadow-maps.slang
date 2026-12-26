module local_shadow_maps;

import emitters.lights;
import frame.frame_data;
import diagnostics.shadow_receiver;
import shadows.receiver_projection;

struct LocalShadowMatrix
{
    row_major float4x4 view_projection;
};

Texture2DArray<float> local_shadow_depth : register(t121);
StructuredBuffer<LocalShadowMatrix> local_shadow_matrices : register(t122);

uint local_shadow_point_face(float3 separation)
{
    const float3 magnitude = abs(separation);
    if (magnitude.x >= magnitude.y && magnitude.x >= magnitude.z)
    {
        return separation.x >= 0 ? 0u : 1u;
    }
    if (magnitude.y >= magnitude.z)
    {
        return separation.y >= 0 ? 2u : 3u;
    }
    return separation.z >= 0 ? 4u : 5u;
}

float2 local_receiver_gradient(float4x4 view_projection, float3 ndc, float3 normal)
{
    const float3 clip_x = float3(view_projection[0][0], view_projection[1][0], view_projection[2][0]);
    const float3 clip_y = float3(view_projection[0][1], view_projection[1][1], view_projection[2][1]);
    const float3 clip_z = float3(view_projection[0][2], view_projection[1][2], view_projection[2][2]);
    const float3 clip_w = float3(view_projection[0][3], view_projection[1][3], view_projection[2][3]);
    // Projection Jacobian at the biased receiver; the common 1/w cancels.
    // An analytic plane avoids screen derivatives inside divergent light loops.
    const float3 dx = clip_x - ndc.x * clip_w;
    const float3 dy = clip_y - ndc.y * clip_w;
    const float3 dz = clip_z - ndc.z * clip_w;
    const float3 tangent_x = cross(dy, normal);
    const float3 tangent_y = cross(normal, dx);
    const float determinant = dot(dx, tangent_x);
    const float scale = sqrt(dot(dx, dx) * dot(tangent_x, tangent_x));
    if (!isfinite(scale) || scale <= 1e-20 || abs(determinant) <= scale * 1e-5)
    {
        return float2(0.0);
    }
    const float2 gradient = float2(2.0, -2.0) *
            float2(dot(dz, tangent_x), dot(dz, tangent_y)) / determinant;
    return all(isfinite(gradient)) ? gradient : float2(0.0);
}

float local_receiver_visibility(uint slice, int2 tap, float2 size, float2 uv,
        float depth, float2 gradient)
{
    const float2 center = (float2(tap) + 0.5) / size;
    const float receiver = depth + dot(gradient, center - uv);
    return receiver <= local_shadow_depth.Load(int4(tap, int(slice), 0)) ? 1.0 : 0.0;
}

float sample_local_visibility(AnalyticLight light, float3 world, float3 normal, float3 toward_light,
        uint filtered, out bool covered, out uint region, out bool deferred)
{
    region = 0xffffffffu;
    deferred = false;
    covered = false;
    if (light.shadow_slice == 0xffffffffu || light.kind > 3u)
    {
        return 1.0;
    }
    const bool cube = light.kind == 1u || (light.kind == 2u && light.outer_cosine <= 0.05);
    const uint slice = light.shadow_slice +(cube ? local_shadow_point_face(world - light.position) : 0u);
    uint width, height, layers;
    local_shadow_depth.GetDimensions(width, height, layers);
    if (slice >= layers || width == 0u || height == 0u)
    {
        return 1.0;
    }
    region = slice;
    // Test validity before touching any depth texel. Treat a whole dirty
    // projection as unavailable, including filter taps across a page seam.
    if ((composable_controls & 4u) != 0u)
    {
        const uint group = slice >> 7u;
        const uint word = (slice >> 5u) & 3u;
        const uint bit = 1u << (slice & 31u);
        if ((local_shadow_deferred[group][word] & bit) != 0u)
        {
            deferred = true;
            return 0.0;
        }
    }

    const float4x4 view_projection = local_shadow_matrices[slice].view_projection;
    const float4 clip = mul(float4(world, 1.0), view_projection);
    if (clip.w <= 0.0 || clip.z < 0.0 || clip.z > clip.w || any(abs(clip.xy) > clip.w))
    {
        return 1.0;
    }
    const float3 clip_x = float3(view_projection[0] [0], view_projection[1] [0],
            view_projection[2] [0]);
    const float world_texel =(2.0 * clip.w) /(length(clip_x) * float(width));
    const float facing = saturate(dot(normal, toward_light));
    // Offset the receiver in world units so the bias grows with the perspective texel footprint.
    const float3 receiver =
    world + world_texel *(0.2 * toward_light +(0.2 + 0.55 *(1.0 - facing)) * normal);
    const float4 biased_clip = mul(float4(receiver, 1.0), view_projection);
    if (biased_clip.w <= 0.0 || biased_clip.z < 0.0 || biased_clip.z > biased_clip.w || any(abs(
                            biased_clip.xy) > biased_clip.w))
    {
        return 1.0;
    }
    covered = true;
    const float3 ndc = biased_clip.xyz / biased_clip.w;
    const float2 uv = ndc.xy * float2(0.5, -0.5) + 0.5;
    const int2 size = int2(width, height);
    const int2 center = clamp(int2(uv * size), int2(0), size - 1);
    const float receiver_depth = ndc.z - 2e-7;
    const float2 gradient = local_receiver_gradient(view_projection, ndc, normal);
    if (filtered == 0u)
    {
        return local_receiver_visibility(slice, center, float2(size), uv, receiver_depth, gradient);
    }
    float visible = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            const int2 tap = clamp(center + int2(x, y), int2(0), size - 1);
            visible += local_receiver_visibility(slice, tap, float2(size), uv, receiver_depth, gradient);
        }
    }
    return visible / 9.0;
}

public float raster_local_visibility(AnalyticLight light, float3 world, float3 normal, float3 toward_light,
        float side, uint filtered, ReceiverProjection projection, inout ShadowEvidence evidence, out bool deferred)
{
    float3 receiver = world;
    float3 direction = toward_light;
    float visibility = 1.0;
    deferred = false;
    [loop] for (uint attempt = 0u; attempt < 2u; ++attempt)
    {
        bool covered, dirty;
        uint region;
        const float sample = sample_local_visibility(light, receiver, side * normal, direction,
                filtered, covered, region, dirty);
        // The corrected point can cross a cube face. A missing or dirty
        // face cannot replace a covered result from the original point.
        if (attempt != 0u && (!covered || dirty))
            break;
        visibility = sample;
        deferred = dirty;
        evidence.origin = receiver;
        evidence.region = region;
        evidence.flags |= 1u | (covered ? 2u : 0u) | (dirty ? 16u : 0u) | (attempt != 0u ? 64u : 0u);
        if (attempt != 0u || !covered || dirty || visibility >= 1.0)
            break;
        float distance;
        if (!project_local_receiver(normal, light, toward_light, projection, evidence.flags, direction, distance))
            break;
        receiver = projection.anchor;
    }
    return visibility;
}
