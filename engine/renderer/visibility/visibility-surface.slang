module visibility_surface;

import frame.frame_data;
import frame.raster_surface;
import frame.surface_history;
import materials.surface_eval;
import materials.material_layers;

// The native 304-byte instance stream is also the source for indexed raster
// draws. Decode its unchanged source rows, never a compacted instance index.
struct VisibilityInstance
{
    float3 axis_x;
    float3 axis_y;
    float3 axis_z;
    float3 normal_x;
    float3 normal_y;
    float3 normal_z;
    float3 origin;
    uint source_row_orientation;
    float4 color_opacity;
    float4 material_factors;
    float4 emission_cutoff;
    uint4 textures;
    uint2 emissive_sided;
    GpuMaterialLayers layers;
};

ByteAddressBuffer visibility_geometry : register(t133);
StructuredBuffer<VisibilityInstance> visibility_instances : register(t134);
Texture2D<uint2> visibility_identity : register(t135);
StructuredBuffer<SurfaceInstance> visibility_history : register(t138);
Texture2D<float> visibility_depth : register(t142);

// Coverage records the published row and section-local triangle even after
// culling. Neither identity diagnostic needs vertex or material evaluation.
public uint2 visibility_triangle(float4 pixel)
{
    const uint2 identity = visibility_identity.Load(int3(uint2(pixel.xy), 0));
    if (identity.x == 0u)
        discard;
    return uint2(identity.x - 1u, identity.y & 0x7fffffffu);
}

public uint2 visibility_entity(float4 pixel)
{
    return visibility_history[visibility_triangle(pixel).x].entity_id;
}

Vertex visibility_vertex(ByteAddressBuffer stream, uint4 geometry, uint index, VisibilityInstance instance)
{
    const uint address = geometry.x + index * geometry.w;
    const uint tail = geometry.w == 48u ? geometry.y - 24u : address + 48u;
    Vertex result = {};
    result.position = asfloat(stream.Load3(address));
    result.normal = asfloat(stream.Load3(address + 12u));
    result.uv = asfloat(stream.Load2(address + 24u));
    result.tangent = asfloat(stream.Load4(address + 32u));
    result.uv1 = asfloat(stream.Load2(tail));
    result.color = asfloat(stream.Load4(tail + 8u));
    result.axis_x = instance.axis_x;
    result.axis_y = instance.axis_y;
    result.axis_z = instance.axis_z;
    result.normal_x = instance.normal_x;
    result.normal_y = instance.normal_y;
    result.normal_z = instance.normal_z;
    result.origin = instance.origin;
    result.source_row_orientation = instance.source_row_orientation;
    result.color_opacity = instance.color_opacity;
    result.material_factors = instance.material_factors;
    result.emission_cutoff = instance.emission_cutoff;
    result.textures = instance.textures;
    result.emissive_sided = instance.emissive_sided;
    result.dielectric = instance.layers.dielectric;
    result.coat = instance.layers.coat;
    result.sheen = instance.layers.sheen;
    result.transmission = instance.layers.transmission;
    result.attenuation = instance.layers.attenuation;
    result.diffuse_transmission = instance.layers.diffuse_transmission;
    result.maps0 = instance.layers.maps0;
    result.maps1 = instance.layers.maps1;
    result.maps2 = instance.layers.maps2;
    return result;
}

float3 visibility_quad_delta(float3 area, float3 step, uint lane)
{
    // Evaluate both lanes of this triangle, even when its neighbor in the
    // visibility image belongs to a different surface. Factoring the quotient
    // difference preserves gradients when the UVs have a large common offset.
    const float3 first = area - float(lane) * step;
    const float first_sum = first.x + first.y + first.z;
    const float step_sum = step.x + step.y + step.z;
    return (step - first * (step_sum / first_sum)) / (first_sum + step_sum);
}

bool needs_receiver_correction(uint flags, uint primitive)
{
    return (flags & 0x80000000u) != 0u && simplified_face(flags, primitive);
}

public bool proxy_receiver(float4 pixel)
{
    const uint2 hit = visibility_identity.Load(int3(uint2(pixel.xy), 0));
    if (hit.x == 0u)
        return false;
    return needs_receiver_correction(visibility_history[hit.x - 1u].has_previous, hit.y & 0x7fffffffu);
}

// Estimate the local radius from the change in vertex normals. The edges
// must agree on positive curvature. Keep planar, folded and concave faces.
float3 curved_receiver(Surface a, Surface b, Surface c, Surface p, float3 weights)
{
    const float3 u = b.world - a.world;
    const float3 v = c.world - a.world;
    const float3 du = b.normal - a.normal;
    const float3 dv = c.normal - a.normal;
    const float3 w = v - u;
    const float3 dw = dv - du;
    const float curvature = dot(du, du) + dot(dv, dv) + dot(dw, dw);
    if (curvature < 1e-6 || min(dot(a.normal, b.normal), min(dot(a.normal, c.normal), dot(b.normal, c.normal))) < 0.5)
        return p.world;
    const float radius = (dot(u, du) + dot(v, dv) + dot(w, dw)) / curvature;
    const float3 ru = u - radius * du;
    const float3 rv = v - radius * dv;
    const float3 rw = w - radius * dw;
    // Use the relative least-squares residual over all edges so a short
    // edge with quantized normals cannot dominate a long thin triangle.
    if (radius <= 0 || dot(ru, ru) + dot(rv, rv) + dot(rw, rw) > 0.01 * (dot(u, u) + dot(v, v) + dot(w, w)))
        return p.world;
    // Barycentric position variance is R^2 - |p-center|^2 on a sphere.
    // Rationalize the difference of radii for shallow chords.
    const float variance = max(0.0, dot(weights.xy * weights.yz, float2(dot(u, u), dot(w, w))) +
            weights.x * weights.z * dot(v, v));
    const float lift = variance / (radius + sqrt(max(0.0, radius * radius - variance)));
    const float3 offset = lift * normalize(p.normal);
    return all(isfinite(offset)) ? p.world + offset : p.world;
}

public bool reconstruct_visibility(float4 pixel, out RasterSurface input,
        out SurfaceDerivatives derivatives, out bool front_face, out float3 shadow_position)
{
    shadow_position = 0;
    input = {};
    derivatives = {};
    front_face = true;
    const uint2 identity = visibility_identity.Load(int3(uint2(pixel.xy), 0));
    if (identity.x == 0u)
    {
        return false;
    }
    const uint row = identity.x - 1u;
    const uint primitive = identity.y & 0x7fffffffu;
    const SurfaceInstance history = visibility_history[row];
    const VisibilityInstance instance = visibility_instances[row];
    const uint4 geometry = visibility_geometry.Load4(history.geometry_offset);
    if (primitive >= geometry.z)
    {
        return false;
    }
    uint3 indices;
    Vertex va, vb, vc;
    if ((geometry.w & 0x80000000u) != 0u)
    {
        const uint3 streams = visibility_geometry.Load3(history.geometry_offset + 16u);
        ByteAddressBuffer vertices = ResourceDescriptorHeap[NonUniformResourceIndex(streams.x)];
        ByteAddressBuffer triangles = ResourceDescriptorHeap[NonUniformResourceIndex(streams.y)];
        indices = triangles.Load3(geometry.y + primitive * 12u);
        const uint4 layout = uint4(geometry.x, streams.z + 24u, geometry.z, geometry.w & 0x7fffffffu);
        va = visibility_vertex(vertices, layout, indices.x, instance);
        vb = visibility_vertex(vertices, layout, indices.y, instance);
        vc = visibility_vertex(vertices, layout, indices.z, instance);
    }
    else
    {
        indices = visibility_geometry.Load3(geometry.y + primitive * 12u);
        va = visibility_vertex(visibility_geometry, geometry, indices.x, instance);
        vb = visibility_vertex(visibility_geometry, geometry, indices.y, instance);
        vc = visibility_vertex(visibility_geometry, geometry, indices.z, instance);
    }
    const Surface a = instance_surface(va);
    const Surface b = instance_surface(vb);
    const Surface c = instance_surface(vc);
    const float2 ndc = pixel.xy * surface_controls.xy * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float3 clip_w = float3(a.position.w, b.position.w, c.position.w);
    const float3 plane_x = float3(a.position.x, b.position.x, c.position.x) - ndc.x * clip_w;
    const float3 plane_y = float3(a.position.y, b.position.y, c.position.y) - ndc.y * clip_w;
    // Homogeneous equations work for perspective, orthographic, and near-plane
    // crossing triangles without dividing individual vertices by clip W.
    const float3 area = cross(plane_x, plane_y);
    const float total = area.x + area.y + area.z;
    if (abs(total) <= 1e-30 || !isfinite(total))
    {
        return false;
    }
    const float3 weight = area / total;
    const uint2 lane = uint2(pixel.xy) & 1u;
    const float3 dx = visibility_quad_delta(area, cross(-2.0 * surface_controls.x * clip_w, plane_y), lane.x);
    const float3 dy = visibility_quad_delta(area, cross(plane_x, 2.0 * surface_controls.y * clip_w), lane.y);
    const float3 world_b = b.world - a.world;
    const float3 world_c = c.world - a.world;
    const float4 uv_b = b.uv - a.uv;
    const float4 uv_c = c.uv - a.uv;
    derivatives.world_x = world_b * dx.y + world_c * dx.z;
    derivatives.world_y = world_b * dy.y + world_c * dy.z;
    derivatives.normal_x = (b.normal - a.normal) * dx.y + (c.normal - a.normal) * dx.z;
    derivatives.normal_y = (b.normal - a.normal) * dy.y + (c.normal - a.normal) * dy.z;
    derivatives.uv_x = uv_b * dx.y + uv_c * dx.z;
    derivatives.uv_y = uv_b * dy.y + uv_c * dy.z;
    derivatives.explicit_gradients = true;
    input.surface = a;
    input.surface.position = float4(pixel.xy, visibility_depth.Load(int3(uint2(pixel.xy), 0)), 1.0);
    input.surface.world = a.world + world_b * weight.y + world_c * weight.z;
    input.surface.uv = a.uv + uv_b * weight.y + uv_c * weight.z;
    input.surface.normal = a.normal * weight.x + b.normal * weight.y + c.normal * weight.z;
    shadow_position = needs_receiver_correction(history.has_previous, primitive) ? curved_receiver(a, b, c, input.surface, weight) : input.surface.world;
    input.surface.tangent = a.tangent * weight.x + b.tangent * weight.y + c.tangent * weight.z;
    input.surface.color_opacity = a.color_opacity * weight.x + b.color_opacity * weight.y + c.color_opacity * weight.z;
    input.surface.vertex_color = a.vertex_color * weight.x + b.vertex_color * weight.y + c.vertex_color * weight.z;
    float3 previous_a = va.position, previous_b = vb.position, previous_c = vc.position;
    if ((history.has_previous & 2u) != 0u)
    {
        if ((geometry.w & 0x80000000u) != 0u)
        {
            const uint2 prior = visibility_geometry.Load2(history.geometry_offset + 24u);
            ByteAddressBuffer positions = ResourceDescriptorHeap[NonUniformResourceIndex(prior.y)];
            previous_a = asfloat(positions.Load3(prior.x + indices.x * 12u));
            previous_b = asfloat(positions.Load3(prior.x + indices.y * 12u));
            previous_c = asfloat(positions.Load3(prior.x + indices.z * 12u));
        }
        else
        {
            const uint2 previous_stream = visibility_geometry.Load2(history.geometry_offset + 16u);
            previous_a = asfloat(visibility_geometry.Load3(previous_stream.x + indices.x * previous_stream.y));
            previous_b = asfloat(visibility_geometry.Load3(previous_stream.x + indices.y * previous_stream.y));
            previous_c = asfloat(visibility_geometry.Load3(previous_stream.x + indices.z * previous_stream.y));
        }
    }
    const float3 local = previous_a + (previous_b - previous_a) * weight.y + (previous_c - previous_a) * weight.z;
    const float4 previous_world = mul(float4(local, 1.0), history.previous_transform);
    input.previous_clip = mul(previous_world, previous_surface_view_projection);
    input.entity_id = history.entity_id;
    input.has_previous = history.has_previous;
    front_face = (identity.y & 0x80000000u) != 0u;
    return all(isfinite(weight)) && all(isfinite(dx)) && all(isfinite(dy));
}

public bool reconstruct_visibility(float4 pixel, out RasterSurface input,
        out SurfaceDerivatives derivatives, out bool front_face)
{
    float3 unused;
    return reconstruct_visibility(pixel, input, derivatives, front_face, unused);
}
