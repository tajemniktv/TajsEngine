import frame.frame_data;
import frame.surface_history;
import frame.primary_targets;
import materials.material_sampling;
import transport.ray_query;
import transport.ray_surface;

StructuredBuffer<SurfaceInstance> primary_instances : register(t138);

cbuffer PrimaryCamera : register(b1)
{
    row_major float4x4 centered_inverse_projection;
};

struct TracedPrimaryTargets
{
    PrimaryTargets surface;
    float depth : SV_Depth;
};

TracedPrimaryTargets TracePrimary(float4 position : SV_Position, float2 uv : TEXCOORD0)
{
    TracedPrimaryTargets output = {};
    output.depth = 1.0;
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float3 ray = mul(float4(ndc, 0.0, 1.0), centered_inverse_projection).xyz;
    const float ray_length = length(ray);
    const float3 direction = ray / ray_length;
    const uint2 pixel = uint2(position.xy);
    const uint seed = coverage_hash(pixel.x ^ coverage_hash(pixel.y) ^ coverage_hash(path_options.x + 1u));
    RayHit hit;
    if (path_options.z == 0u || !ray_nearest(camera_position.xyz, direction,
            camera_clip_distances.x * ray_length, camera_clip_distances.y * ray_length,
            hit, true, seed, surface_controls.w == 0.0))
    {
        return output;
    }
    const RaySurfaceMaterial material = ray_surface_material(hit, -direction);
    const SurfaceInstance instance = primary_instances[hit.instance];
    const RayGeometryTriangle triangle = ray_triangles[hit.triangle];
    const float3 local = triangle.a + hit.barycentrics.x * (triangle.b - triangle.a) +
            hit.barycentrics.y * (triangle.c - triangle.a);
    const float4 previous_world = mul(float4(local, 1.0), instance.previous_transform);
    const float4 clip = mul(float4(hit.position, 1.0), view_projection);
    output.depth = saturate(clip.z / clip.w);
    RasterSurface history = {};
    history.surface.position = position;
    history.previous_clip = mul(previous_world, previous_surface_view_projection);
    history.has_previous = instance.has_previous;
    output.surface.shading_normal_roughness = float4(material.pbr.normal, material.pbr.roughness);
    output.surface.geometric_normal = float4(material.geometric_normal, 1.0);
    output.surface.motion = project_motion(history);
    output.surface.entity_id = instance.entity_id;
    output.surface.material_reference = pack_primary_reference(hit.instance, hit.front_face, material.pbr.base_color);
    output.surface.coordinates = float4(hit.uv0, hit.uv1);
    output.surface.coat_normal = float4(material.pbr.coat_normal, 0.0);
    return output;
}
