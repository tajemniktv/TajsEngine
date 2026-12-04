#include "ray_query.slangh"
#include "../emitters/environment.slangh"
#include "../emitters/lights.slangh"
#include "../materials/pbr.slangh"

cbuffer ReferenceCamera : register(b1) {
    row_major float4x4 inverse_view_projection;
};

static const float path_infinity = 3.402823e38;
static const uint path_max_bounces = 16;

struct PathMaterial {
    float3 base_color;
    float3 emission;
    float3 geometric_normal;
    float3 normal;
    float roughness;
    float metallic;
};

uint path_hash(uint input) {
    const uint state = input * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float path_random(inout uint state) {
    state = path_hash(state);
    return float(state >> 8u) * (1.0 / 16777216.0);
}

float3 path_normalize(float3 vector, float3 fallback) {
    const float length_squared = dot(vector, vector);
    return isfinite(length_squared) && length_squared > 1e-20 ? vector * rsqrt(length_squared) : fallback;
}

float4 path_texture(uint binding, RayHit hit) {
    const uint texture = binding & 255u;
    if (texture == 0u) {
        return 1.0;
    }
    const uint sampler = (binding >> 9u) & 15u;
    const float2 uv = (binding & 256u) == 0u ? hit.uv0 : hit.uv1;
    // The reference has no propagated ray footprint yet. Use the same base image for every hit.
    return material_textures[NonUniformResourceIndex(texture)].SampleLevel(
        material_samplers[NonUniformResourceIndex(sampler)], uv, 0.0);
}

float3 path_shading_normal(RayHit hit, float3 geometric, RayGpuMaterial material) {
    const uint binding = material.textures.z;
    if ((binding & 255u) == 0u) {
        return geometric;
    }
    const RayGeometryTriangle triangle = ray_triangles[hit.triangle];
    const bool second_uv = (binding & 256u) != 0u;
    const float2 uv_a = second_uv ? triangle.uv1_a : triangle.uv0_a;
    const float2 uv_b = second_uv ? triangle.uv1_b : triangle.uv0_b;
    const float2 uv_c = second_uv ? triangle.uv1_c : triangle.uv0_c;
    const float2 ab = uv_b - uv_a;
    const float2 ac = uv_c - uv_a;
    const float uv_determinant = ab.x * ac.y - ab.y * ac.x;
    if (abs(uv_determinant) < 1e-12) {
        return geometric;
    }

    // Reconstruct the tangent frame from the selected UV set and the actual affine triangle.
    const float3x3 world_to_local = (float3x3)ray_instances[hit.instance].world_to_local;
    const float3 cofactor_x = cross(world_to_local[1], world_to_local[2]);
    const float3 cofactor_y = cross(world_to_local[2], world_to_local[0]);
    const float3 cofactor_z = cross(world_to_local[0], world_to_local[1]);
    const float determinant = dot(world_to_local[0], cofactor_x);
    if (determinant == 0.0 || !isfinite(determinant)) {
        return geometric;
    }
    const float3x3 local_to_world = transpose(float3x3(cofactor_x, cofactor_y, cofactor_z)) / determinant;
    const float3 edge_ab = mul(triangle.b - triangle.a, local_to_world);
    const float3 edge_ac = mul(triangle.c - triangle.a, local_to_world);
    float3 tangent = (edge_ab * ac.y - edge_ac * ab.y) / uv_determinant;
    const float3 bitangent = (edge_ac * ab.x - edge_ab * ac.x) / uv_determinant;
    tangent -= geometric * dot(geometric, tangent);
    tangent = path_normalize(tangent, 0.0);
    if (dot(tangent, tangent) == 0.0) {
        return geometric;
    }
    const float3 cross_bitangent = cross(geometric, tangent);
    const float sign = dot(cross_bitangent, bitangent) < 0.0 ? -1.0 : 1.0;
    float3 mapped = 2.0 * path_texture(binding, hit).xyz - 1.0;
    mapped.xy *= material.material_factors.z;
    return path_normalize(tangent * mapped.x + cross_bitangent * (sign * mapped.y) + geometric * mapped.z, geometric);
}

PathMaterial path_material(RayHit hit, float3 view) {
    const RayGpuMaterial source = ray_materials[hit.instance];
    PathMaterial material;
    material.base_color = saturate(source.color_opacity.rgb * path_texture(source.textures.x, hit).rgb);
    material.emission = max(source.emission_cutoff.rgb * path_texture(source.emissive_sided.x, hit).rgb, 0.0);
    const float2 packed = path_texture(source.textures.y, hit).gb;
    material.roughness = clamp(source.material_factors.x * packed.x, pbr_min_roughness, 1.0);
    material.metallic = saturate(source.material_factors.y * packed.y);
    material.geometric_normal = dot(hit.geometric_normal, view) >= 0.0 ? hit.geometric_normal : -hit.geometric_normal;
    material.normal = path_shading_normal(hit, material.geometric_normal, source);
    if (dot(material.normal, view) <= 0.0 || dot(material.normal, material.geometric_normal) <= 0.0) {
        material.normal = material.geometric_normal;
    }
    return material;
}

float path_bias(float3 position) {
    return max(0.00025, max(max(abs(position.x), abs(position.y)), abs(position.z)) * 0.00000025);
}

float3 path_direct(RayHit hit, PathMaterial material, float3 view) {
    float3 result = 0.0;
    const float bias = path_bias(hit.position);
    uint light_count, stride;
    scene_lights.GetDimensions(light_count, stride);
    [loop] for (uint index = 0u; index < light_count; ++index) {
        const AnalyticLight light = scene_lights[index];
        float3 direction = light.direction;
        float3 incident = light.radiance;
        float distance = path_infinity;
        if (light.kind != 0u && !local_light_incident(light, hit.position, direction, incident, distance)) {
            continue;
        }
        if (dot(material.geometric_normal, direction) <= 0.0 || dot(material.normal, direction) <= 0.0) {
            continue;
        }
        if (light.shadows != 0u) {
            const float3 shadow_origin = hit.position + (material.geometric_normal + direction) * bias;
            if (ray_occluded(shadow_origin, direction, 0.0, max(0.0, distance - 2.0 * bias), true)) {
                continue;
            }
        }
        result += pbr_direct_light(material.base_color, material.roughness, material.metallic,
                                   material.normal, view, direction) * incident;
    }
    return result;
}

float3 path_to_world(float3 local, float3 normal) {
    const float3 auxiliary = abs(normal.z) < 0.999 ? float3(0, 0, 1) : float3(0, 1, 0);
    const float3 tangent = normalize(cross(auxiliary, normal));
    return tangent * local.x + cross(normal, tangent) * local.y + normal * local.z;
}

float path_ggx_pdf(float3 normal, float3 view, float3 outgoing, float alpha_squared) {
    const float3 half_vector = path_normalize(view + outgoing, normal);
    const float nh = saturate(dot(normal, half_vector));
    const float vh = saturate(dot(view, half_vector));
    const float denominator = (1.0 - nh) * (1.0 + nh) + alpha_squared * nh * nh;
    const float distribution = alpha_squared / (pbr_pi * denominator * denominator);
    return vh > 0.0 ? distribution * nh / (4.0 * vh) : 0.0;
}

bool path_scatter(PathMaterial material, float3 view, inout uint random_state,
                  out float3 direction, out float3 weight) {
    const float nv = saturate(dot(material.normal, view));
    const float3 f0 = pbr_normal_reflectance(material.base_color, material.metallic);
    const float3 fresnel_at_view = lerp(f0, float3(1.0), pbr_schlick_weight(nv));
    const float3 luminance = float3(0.2126, 0.7152, 0.0722);
    const float specular_energy = dot(fresnel_at_view, luminance);
    const float diffuse_energy = (1.0 - material.metallic) * pbr_dielectric_transmittance(nv) *
                                 dot(material.base_color, luminance);
    const float specular_probability = diffuse_energy <= 1e-8 ? 1.0 :
        clamp(specular_energy / max(specular_energy + diffuse_energy, 1e-8), 0.05, 0.95);
    const float alpha = material.roughness * material.roughness;
    const float alpha_squared = alpha * alpha;
    const bool sample_specular = path_random(random_state) < specular_probability;
    const float azimuth = 2.0 * pbr_pi * path_random(random_state);
    const float u = path_random(random_state);
    float sine, cosine;
    sincos(azimuth, sine, cosine);
    weight = 0.0;

    if (sample_specular) {
        // Sample the GGX normal distribution D(h) * NdotH and reflect about h.
        const float denominator = (1.0 - u) + alpha_squared * u;
        const float sin_theta = sqrt(alpha_squared * u / denominator);
        const float cos_theta = sqrt((1.0 - u) / denominator);
        const float3 half_vector = path_to_world(float3(cosine * sin_theta, sine * sin_theta, cos_theta), material.normal);
        if (dot(view, half_vector) <= 0.0) {
            direction = 0.0;
            return false;
        }
        direction = path_normalize(reflect(-view, half_vector), material.normal);
    } else {
        // Cosine hemisphere sampling has density NdotL / pi in solid angle.
        const float radius = sqrt(u);
        direction = path_to_world(float3(cosine * radius, sine * radius, sqrt(1.0 - u)), material.normal);
    }

    const float nl = dot(material.normal, direction);
    if (nl <= 0.0 || dot(material.geometric_normal, direction) <= 0.0) {
        return false;
    }
    const float diffuse_pdf = nl / pbr_pi;
    const float specular_pdf = path_ggx_pdf(material.normal, view, direction, alpha_squared);
    // The denominator is the mixture PDF, regardless of which lobe supplied this direction.
    const float pdf = lerp(diffuse_pdf, specular_pdf, specular_probability);
    if (!(pdf > 1e-15) || !isfinite(pdf)) {
        return false;
    }
    weight = pbr_direct_light(material.base_color, material.roughness, material.metallic,
                              material.normal, view, direction) / pdf;
    return all(isfinite(weight));
}

float3 path_sample(float3 origin, float3 direction, float primary_minimum, float primary_maximum,
                   uint bounce_limit, inout uint random_state) {
    float3 radiance = 0.0;
    float3 throughput = 1.0;
    [loop] for (uint bounce = 0u; bounce < bounce_limit; ++bounce) {
        RayHit hit;
        if (path_options.z == 0u ||
            !ray_nearest(origin, direction, bounce == 0u ? primary_minimum : 0.0,
                         bounce == 0u ? primary_maximum : path_infinity, hit)) {
            radiance += throughput * environment_radiance(direction);
            break;
        }

        const float3 view = -direction;
        const PathMaterial material = path_material(hit, view);
        // Delta lights are sampled explicitly. Emissive triangles and the environment are reached by BSDF sampling.
        radiance += throughput * (material.emission + path_direct(hit, material, view));
        if (bounce + 1u == bounce_limit) {
            break;
        }

        float3 continuation, weight;
        if (!path_scatter(material, view, random_state, continuation, weight)) {
            break;
        }
        throughput *= weight;
        const float strength = max(max(throughput.x, throughput.y), throughput.z);
        if (!(strength > 0.0) || !all(isfinite(throughput))) {
            break;
        }
        if (bounce >= 2u) {
            const float survival = clamp(strength, 0.05, 0.95);
            if (path_random(random_state) >= survival) {
                break;
            }
            throughput /= survival;
        }
        origin = hit.position + material.geometric_normal * path_bias(hit.position);
        direction = continuation;
    }
    return all(isfinite(radiance)) ? max(radiance, 0.0) : float3(0.0);
}

float4 TraceReference(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0 {
    const uint2 pixel = uint2(position.xy);
    const uint sample_index = path_options.x;
    uint random_state = path_hash(pixel.x ^ path_hash(pixel.y) ^ path_hash(sample_index + 1u));
    uint width, height;
    pass_input.GetDimensions(width, height);
    const float jitter_x = path_random(random_state);
    const float jitter_y = path_random(random_state);
    const float2 jitter = float2(jitter_x, jitter_y) - 0.5;
    const float2 sample_uv = uv + jitter / float2(width, height);
    const float2 ndc = sample_uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 near_clip = mul(float4(ndc, 0.0, 1.0), inverse_view_projection);
    const float4 far_clip = mul(float4(ndc, 1.0, 1.0), inverse_view_projection);
    const float3 origin = camera_position.xyz;
    const float3 near_point = near_clip.xyz / near_clip.w - origin;
    const float3 far_point = far_clip.xyz / far_clip.w - origin;
    const float3 direction = path_normalize(far_point, float3(0, 0, 1));
    const uint bounce_limit = clamp(path_options.y, 1u, path_max_bounces);
    const float3 sample = path_sample(origin, direction, max(dot(near_point, direction), 0.0),
                                      dot(far_point, direction), bounce_limit, random_state);
    if (sample_index == 0u) {
        return float4(sample, 1.0);
    }
    const float3 previous = pass_input.Load(int3(pixel, 0)).rgb;
    return float4(previous + (sample - previous) / (float(sample_index) + 1.0), 1.0);
}
