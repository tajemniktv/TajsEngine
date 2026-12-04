import frame.frame_data;
import transport.ray_query;
import transport.ray_surface;
import emitters.environment;
import materials.pbr;

cbuffer ReferenceCamera : register(b1) {
    row_major float4x4 inverse_view_projection;
};

static const float path_infinity = 3.402823e38;
static const uint path_max_bounces = 16;

uint path_hash(uint input) {
    const uint state = input * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float path_random(inout uint state) {
    state = path_hash(state);
    return float(state >> 8u) * (1.0 / 16777216.0);
}

float3 path_to_world(float3 local, float3 normal) {
    const float3 auxiliary = abs(normal.z) < 0.999 ? float3(0, 0, 1) : float3(0, 1, 0);
    const float3 tangent = normalize(cross(auxiliary, normal));
    return tangent * local.x + cross(normal, tangent) * local.y + normal * local.z;
}

float path_ggx_pdf(float3 normal, float3 view, float3 outgoing, float alpha_squared) {
    const float3 half_vector = ray_surface_normalize(view + outgoing, normal);
    const float nh = saturate(dot(normal, half_vector));
    const float vh = saturate(dot(view, half_vector));
    const float denominator = (1.0 - nh) * (1.0 + nh) + alpha_squared * nh * nh;
    const float distribution = alpha_squared / (pbr_pi * denominator * denominator);
    return vh > 0.0 ? distribution * nh / (4.0 * vh) : 0.0;
}

bool path_scatter(RaySurfaceMaterial material, float3 view, inout uint random_state,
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
        direction = ray_surface_normalize(reflect(-view, half_vector), material.normal);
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

float reference_ray_bias(RayHit hit, float3 normal, float3 incoming) {
    // Stand clear of FP32 position and ray reconstruction error without tying transport
    // to the editor camera's near plane or a global world-space shadow bias.
    const float position_scale = dot(abs(hit.position), abs(normal));
    const float travel_scale = hit.distance * abs(dot(incoming, normal));
    return max(1.0e-7, (position_scale + travel_scale) * 4.76837158e-7);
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
        const RaySurfaceMaterial material = ray_surface_material(hit, view);
        const float bias = reference_ray_bias(hit, material.geometric_normal, direction);
        // Delta lights are sampled explicitly. Emissive triangles and the environment are reached by BSDF sampling.
        radiance += throughput * (material.emission + ray_surface_direct(hit, material, view, bias));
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
        origin = hit.position + material.geometric_normal * bias;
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
    // The inverse matrix has no camera translation. Its homogeneous xyz describes
    // a direction at unit view depth, even when projected far-plane depth rounds to 1.
    const float3 ray = mul(float4(ndc, 0.0, 1.0), inverse_view_projection).xyz;
    const float ray_length = length(ray);
    const float3 direction = ray / ray_length;
    const uint bounce_limit = clamp(path_options.y, 1u, path_max_bounces);
    const float3 sample = path_sample(camera_position.xyz, direction,
                                      camera_clip_distances.x * ray_length,
                                      camera_clip_distances.y * ray_length, bounce_limit, random_state);
    if (sample_index == 0u) {
        return float4(sample, 1.0);
    }
    const float3 previous = pass_input.Load(int3(pixel, 0)).rgb;
    return float4(previous + (sample - previous) / (float(sample_index) + 1.0), 1.0);
}
