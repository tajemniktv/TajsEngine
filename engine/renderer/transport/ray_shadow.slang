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
    if (proxy_receiver(position))
    {
        RasterSurface input;
        SurfaceDerivatives derivatives;
        bool front;
        float3 receiver;
        if (reconstruct_visibility(position, input, derivatives, front, receiver))
            world += receiver - input.surface.world;
    }
    return directional_surface_visibility(world, normal, 1u, 0u, 1.0, float3(0.0), position.xy);
}
