module fsr_inputs;

import frame.frame_data;
import reconstruction.temporal_guides;

Texture2D<float> input_depth : register(t1);
Texture2D<float4> input_motion : register(t2);
RWTexture2D<float2> output_motion : register(u0);
RWTexture2D<float> output_depth : register(u1);
RWTexture2D<float> output_reactive : register(u2);

[shader("compute")]
[numthreads(8, 8, 1)]
void PrepareFsrInputs(uint3 dispatch_id : SV_DispatchThreadID)
{
    uint width, height;
    input_depth.GetDimensions(width, height);
    if (dispatch_id.x >= width || dispatch_id.y >= height) return;
    const uint2 pixel = dispatch_id.xy;
    const float depth = input_depth.Load(int3(pixel, 0));
    const float4 previous = input_motion.Load(int3(pixel, 0));
    const bool valid = guide_valid_motion(previous);
    float2 motion = valid ? previous.xy : 0.0;
    // Sky has no finite surface. Reproject its direction, retaining rotation
    // while deliberately excluding camera translation.
    if (depth >= 1.0 && surface_controls.z != 0.0)
    {
        const float2 uv = (float2(pixel) + 0.5) / float2(width, height);
        const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
        const float4 point = mul(float4(ndc, 0.5, 1.0), surface_inverse_view_projection);
        const float3 direction = normalize(point.xyz / point.w - camera_position.xyz);
        const float4 previous_clip = mul(float4(direction, 0.0), previous_surface_view_projection);
        if (previous_clip.w > 0.0 && all(isfinite(previous_clip)))
            motion = previous_clip.xy / previous_clip.w * float2(0.5, -0.5) + 0.5 - uv;
    }
    output_motion[pixel] = all(isfinite(motion)) ? motion : 0.0;
    output_depth[pixel] = depth;
    const float transparency = saturate(pass_input.Load(int3(pixel, 0)).a);
    const float missing_history = guide_geometry_depth(depth) && !valid ? 1.0 : 0.0;
    output_reactive[pixel] = max(transparency, missing_history);
}
