#include "../materials/surface_eval.slangh"

struct RayBvhNode {
    float3 minimum;
    uint left_or_first;
    float3 maximum;
    uint right_or_count;
};

struct RayTriangle {
    float3 a;
    float alpha_threshold;
    float3 b;
    uint alpha_texture;
    float3 c;
    int front_sign;
    float2 uv_a, uv_b, uv_c;
    float2 padding;
};

StructuredBuffer<RayBvhNode> ray_bvh_nodes : register(t2);
StructuredBuffer<RayTriangle> ray_triangles : register(t3);

static const uint leaf_flag = 0x80000000u;
static const uint stack_size = 32; // The CPU builder splits through at most depth 31.
static const uint end_of_stack = 0xffffffffu;

struct ShadowRay {
    float3 origin;
    float3 direction;
    float3 inverse_direction;
};

bool intersects_bounds(ShadowRay ray, RayBvhNode node, out float entry) {
    entry = 0.0;
    float exit = 3.402823e38;
    [unroll] for (uint axis = 0; axis < 3; ++axis) {
        const float origin = ray.origin[axis];
        if (ray.direction[axis] == 0.0) {
            if (origin < node.minimum[axis] || origin > node.maximum[axis]) {
                return false;
            }
        } else {
            const float start = (node.minimum[axis] - origin) * ray.inverse_direction[axis];
            const float end = (node.maximum[axis] - origin) * ray.inverse_direction[axis];
            entry = max(entry, min(start, end));
            exit = min(exit, max(start, end));
        }
    }
    return exit >= entry;
}

bool intersects_triangle(ShadowRay ray, RayTriangle triangle) {
    const float3 a = triangle.a.xyz;
    const float3 edge_u = triangle.b.xyz - a;
    const float3 edge_v = triangle.c.xyz - a;
    const float3 direction_cross_v = cross(ray.direction, edge_v);
    const float determinant = dot(edge_u, direction_cross_v);
    // A shadow ray travels toward the emitter, opposite the raster light view.
    if (abs(determinant) < 1.0e-12 || (triangle.front_sign != 0 && determinant * triangle.front_sign > 0.0)) {
        return false;
    }
    const float3 relative_origin = ray.origin - a;
    const float3 origin_cross_u = cross(relative_origin, edge_u);
    const float inverse_determinant = rcp(determinant);
    const float u = dot(relative_origin, direction_cross_v) * inverse_determinant;
    const float v = dot(ray.direction, origin_cross_u) * inverse_determinant;
    const float distance = dot(edge_v, origin_cross_u) * inverse_determinant;
    const float edge_tolerance = 1.0e-6;
    if (u < -edge_tolerance || v < -edge_tolerance || u + v > 1.0 + edge_tolerance || distance <= 0.0) {
        return false;
    }
    if (triangle.alpha_threshold > 0.0) {
        const float2 uv = (1.0 - u - v) * triangle.uv_a + u * triangle.uv_b + v * triangle.uv_c;
        return sample_alpha(triangle.alpha_texture, uv) >= triangle.alpha_threshold;
    }
    return true;
}

bool has_blocker(ShadowRay ray) {
    uint node_count;
    uint stride;
    ray_bvh_nodes.GetDimensions(node_count, stride);
    if (node_count == 0u) {
        return false;
    }
    RayBvhNode current = ray_bvh_nodes[0];
    float root_entry;
    if (!intersects_bounds(ray, current, root_entry)) {
        return false;
    }

    uint stack[stack_size];
    stack[0] = end_of_stack;
    uint pending = 1;
    [loop] while (true) {
        const uint first = current.left_or_first;
        const uint second = current.right_or_count;
        if ((second & leaf_flag) != 0u) {
            const uint count = second & ~leaf_flag;
            [loop] for (uint i = 0; i < count; ++i) {
                if (intersects_triangle(ray, ray_triangles[first + i])) {
                    return true;
                }
            }
        } else {
            const RayBvhNode left = ray_bvh_nodes[first];
            const RayBvhNode right = ray_bvh_nodes[second];
            float left_entry, right_entry;
            const bool hits_left = intersects_bounds(ray, left, left_entry);
            const bool hits_right = intersects_bounds(ray, right, right_entry);
            if (hits_left && hits_right) {
                const bool left_first = left_entry <= right_entry;
                stack[pending++] = left_first ? second : first;
                current = left_first ? left : right;
                continue;
            }
            if (hits_left || hits_right) {
                current = hits_left ? left : right;
                continue;
            }
        }
        const uint next = stack[--pending];
        if (next == end_of_stack) {
            return false;
        }
        current = ray_bvh_nodes[next];
    }
}

float RayVisibility(Surface input, bool front_face : SV_IsFrontFace) : SV_Target0 {
    require_coverage(input, front_face);
    const float3 normal = material_geometric_normal(input, front_face);
    const float3 direction = direction_to_light.xyz;
    if (dot(normal, direction) <= 0.0) {
        return 0.0;
    }
    ShadowRay ray;
    const float position_scale = max(max(abs(input.world.x), abs(input.world.y)), abs(input.world.z));
    const float bias = max(0.00025, position_scale * 0.00000025);
    ray.origin = input.world + normal * bias + direction * bias;
    ray.direction = direction;
    ray.inverse_direction = float3(direction.x == 0.0 ? 0.0 : rcp(direction.x),
                                   direction.y == 0.0 ? 0.0 : rcp(direction.y),
                                   direction.z == 0.0 ? 0.0 : rcp(direction.z));
    return has_blocker(ray) ? 0.0 : 1.0;
}
