import frame.frame_data;
import visibility.visibility_surface;
import frame.surface_history;
import materials.surface_eval;
import frame.surface_visibility;
import emitters.lights;

Texture2D<float4> geometric_normals : register(t123);

float RayVisibility(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float depth = pass_input.Load(pixel).r;
    if (depth >= 1.0)
    {
        return 1.0;
    }
    if (!directional_shadows_enabled())
    {
        return 1.0;
    }
    const float4 geometry = geometric_normals.Load(pixel);
    const float3 normal = normalize(geometry.xyz);
    float3 world = surface_position(position.xy, depth, geometry);
    uint projection_source = 0xffffffffu;
    float3 projection_origin = world;
    if (proxy_receiver(position, projection_source))
    {
        RasterSurface input;
        SurfaceDerivatives derivatives;
        bool front;
        float3 receiver;
        if (reconstruct_visibility(position, input, derivatives, front, receiver, projection_source))
        {
            // The depth buffer reconstruction can drift laterally. Project
            // from the raster triangle on the pixel ray, preserving the
            // original shadow origin when projection is not applicable.
            projection_origin = receiver;
            world += receiver - input.surface.world;
        }
        else
            projection_source = 0xffffffffu;
    }
    return directional_surface_visibility(world, normal, 1u, 0u, 1.0, float3(0.0), position.xy, projection_source, projection_origin);
}

#ifdef TAJS_RAY_DIAGNOSTICS
float RayVisibilityCounters(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    return RayVisibility(position, uv);
}
#endif
