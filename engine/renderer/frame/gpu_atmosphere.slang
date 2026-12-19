import frame.frame_data;
import emitters.environment;
import materials.pbr;

// Kilometres keep planetary ray lengths and extinction in a comparable range.
static const float planet = 6360.0;
static const float top = 6440.0;
static const float pi = 3.14159265359;
Texture2D<float4> multiple_lut : register(t1);

struct Medium
{
    float3 air;
    float aerosol;
    float3 extinction;
};

Medium medium_at(float h)
{
    Medium m;
    m.air = float3(0.005802, 0.013558, 0.0331) * (aerial_controls.y * exp(-h / 8.0));
    float haze = aerial_controls.z * exp(-h / 1.2);
    m.aerosol = 0.003996 * haze;
    float ozone = sky_medium.y * saturate(1.0 - abs(h - 25.0) / 15.0);
    m.extinction = m.air + 0.00444 * haze + float3(0.000650, 0.001881, 0.000085) * ozone;
    return m;
}

float horizon_distance(float radius)
{
    return sqrt(max(0.0, (radius - planet) * (radius + planet)));
}

// Distance-to-boundary parameterization matches the CPU atmosphere reference.
// No cell interpolates through the ground into a sunlit path.
float4 SkyTransmittance(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    float2 unit = (pos.xy - 0.5) / float2(255.0, 63.0);
    float rho = horizon_distance(top) * unit.y;
    float r = sqrt(planet * planet + rho * rho);
    float extent = lerp(top - r, rho + horizon_distance(top), unit.x);
    float projected = ((top - r) * (top + r) - extent * extent) / max(2.0 * extent, 1e-6);
    float3 depth = 0.0;
    [loop] for (int i = 0; i < 48; ++i)
    {
        float s = (i + 0.5) * extent / 48.0;
        float h = sqrt(r * r + s * (2.0 * projected + s)) - planet;
        depth += medium_at(max(h, 0.0)).extinction;
    }
    return float4(exp(-depth * (extent / 48.0)), 1.0);
}

float3 transmittance(float r, float cosine)
{
    float rho = horizon_distance(r);
    float proj = r * cosine;
    if (proj < -rho) return 0.0;
    float d = sqrt(max(0.0, proj * proj + (top - r) * (top + r))) - proj;
    float2 unit = saturate(float2((d - (top - r)) / (rho + horizon_distance(top) - (top - r)),
        rho / horizon_distance(top)));
    return pass_input.SampleLevel(environment_sampler, (unit * float2(255, 63) + 0.5) / float2(256, 64), 0).rgb;
}

float3 integrate(float radius, float3 view, float3 light, bool isotropic, int steps, out float3 transfer)
{
    float projected = radius * view.y;
    float rho = horizon_distance(radius);
    bool ground = projected < -rho;
    float extent = ground ? -projected - sqrt(max(0.0, projected * projected - rho * rho)) :
        sqrt(max(0.0, projected * projected + (top - radius) * (top + radius))) - projected;
    float mu = clamp(dot(view, light), -1.0, 1.0);
    float g = sky_medium.x;
    float rayleigh = isotropic ? 1.0 / (4.0 * pi) : (3.0 / (16.0 * pi)) * (1.0 + mu * mu);
    float mie = isotropic ? 1.0 / (4.0 * pi) :
        (1.0 - g * g) / (4.0 * pi * pow(max(1e-6, 1.0 + g * g - 2.0 * g * mu), 1.5));
    float3 flux = 0.0;
    float3 throughput = 1.0;
    transfer = 0.0;
    float3 eye = float3(0, radius, 0);
    float previous = 0.0;
    [loop] for (int i = 1; i <= steps; ++i)
    {
        float u = float(i) / float(steps);
        float end = extent * u * u;
        float3 p = eye + view * (0.5 * (previous + end));
        float r = clamp(length(p), planet, top);
        float h = r - planet;
        Medium m = medium_at(h);
        float cosine = dot(p, light) / r;
        float3 source = transmittance(r, cosine) * (m.air * rayleigh + m.aerosol * mie);
        float3 scatter = m.air + m.aerosol;
        if (!isotropic && sky_medium.z > 0.0)
        {
            float2 unit = float2(0.5 + 0.5 * sign(cosine) * sqrt(abs(cosine)), sqrt(h / (top - planet)));
            source += scatter * multiple_lut.SampleLevel(environment_sampler, (saturate(unit) * 31 + 0.5) / 32.0, 0).rgb;
        }
        float3 T = exp(-m.extinction * (end - previous));
        float3 weight = throughput * (1.0 - T) / max(m.extinction, 1e-9);
        flux += source * weight;
        transfer += scatter * weight;
        throughput *= T;
        previous = end;
    }
    if (ground)
    {
        float cosine = saturate(dot(normalize(eye + view * extent), light));
        flux += throughput * sky_ground.rgb * (cosine / pi) * transmittance(planet, cosine);
    }
    return flux;
}

float4 SkyMultipleScattering(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    float2 unit = (pos.xy - 0.5) / 31.0;
    float t = 2.0 * unit.x - 1.0;
    float y = t * abs(t);
    float3 light = float3(sqrt(saturate(1.0 - y*y)), y, 0.0);
    float radius = planet + unit.y * unit.y * (top - planet);
    float3 sum = 0.0, scatter = 0.0;
    // Isotropic higher orders via the geometric series of mean throughput.
    [loop] for (int i = 0; i < 32; ++i)
    {
        float up = 1.0 - (i + 0.5) / 16.0;
        float az = 2.39996323 * i;
        float horizontal = sqrt(saturate(1.0 - up * up));
        float3 transfer;
        sum += integrate(radius, float3(horizontal * cos(az), up, horizontal * sin(az)), light, true, 16, transfer);
        scatter += transfer;
    }
    return float4(sum / max(32.0 - scatter, 1e-4), 1.0);
}

float3 sky_direction(float2 uv)
{
    float az = (uv.x - 0.5) * (2.0 * pi);
    float y = 1.0 - 2.0 * uv.y;
    float el = y * abs(y) * (0.5 * pi);
    return float3(sin(az) * cos(el), sin(el), -cos(az) * cos(el));
}

float cloud_noise(float2 p)
{
    const int2 cell = int2(floor(p));
    const float2 f = frac(p);
    const float2 weight = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(sky_hash(cell & 255), sky_hash((cell + int2(1, 0)) & 255), weight.x),
                lerp(sky_hash((cell + int2(0, 1)) & 255), sky_hash((cell + 1) & 255), weight.x), weight.y);
}

float cloud_density(float2 p)
{
    float noise = 0.55 * cloud_noise(p) + 0.26 * cloud_noise(2.0 * p + float2(17, 29)) +
        0.13 * cloud_noise(4.0 * p + float2(-11, 7)) + 0.06 * cloud_noise(8.0 * p);
    return smoothstep(0.91, 1.32, noise + sky_cloud_controls.x);
}

// A thin spherical layer. Sample towards the dominant source to distinguish
// lit rims from the interior. Expose the same extinction to the camera disc.
float cloud_layer(float3 direction, float3 light, inout float3 radiance, float3 illumination)
{
    if (sky_cloud_controls.x == 0.0)
    {
        return 1.0;
    }
    const float eye_radius = 6360000.0 + sky_cloud_controls.z;
    const float layer_radius = 6360000.0 + sky_cloud_controls.y;
    const float delta = (sky_cloud_controls.y - sky_cloud_controls.z) * (layer_radius + eye_radius);
    const float projected = eye_radius * direction.y;
    const float projected_squared = projected * projected;
    const float discriminant = projected_squared + delta;
    if (discriminant <= 0.0 || (delta < 0.0 && projected >= 0.0) ||
        (delta >= 0.0 && projected < 0.0 && projected_squared >= sky_cloud_controls.z * (eye_radius + 6360000.0)))
    {
        return 1.0;
    }
    const float root = sqrt(discriminant);
    const float distance = delta < 0.0 ? -delta / (root - projected) :
            (projected > 0.0 ? delta / (projected + root) : root - projected);
    const float2 p = direction.xz * (distance / 1600.0) + sky_cloud_controls.w;
    // Below the angular sampling limit converge toward mean cover instead
    // of aliasing successive noise cells into horizontal streaks.
    float resolved = 1.0 - smoothstep(6500.0, 25000.0, distance);
    float density = lerp(smoothstep(0.15, 0.9, sky_cloud_controls.x), cloud_density(p), resolved);
    float transmission = exp(-4.5 * density / max(0.20, root / layer_radius));
    float2 step = light.xz * (0.12 / max(abs(light.y), 0.30));
    float shade = 0.55 * density + 0.30 * cloud_density(p + step) + 0.15 * cloud_density(p + 2.0 * step);
    float lit = lerp(0.5, exp(-2.8 * shade), resolved);
    float3 source = illumination * (0.43 + 1.32 * lit) + 0.27 * radiance;
    float3 extinction = float3(0.005802, 0.013558, 0.0331) * aerial_controls.y + 0.00444 * aerial_controls.z;
    float3 haze = exp(-distance * 0.001 * extinction) * (0.55 + 0.45 * resolved);
    radiance = lerp(radiance, source, haze * (1.0 - transmission));
    return transmission;
}

float4 SkyRadiance(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    float3 view = sky_direction(uv);
    float3 sun = environment_direction(sky_sun_direction.xyz);
    float3 moon = environment_direction(sky_moon_direction_phase.xyz);
    float radius = planet + sky_cloud_controls.z * 0.001;
    float3 ignored;
    float darkness = sky_night_controls.x;
    float3 daylight = sky_solar_flux.rgb * (1.0 - smoothstep(0.8, 1.0, darkness));
    float3 sky = 0.0;
    if (any(daylight > 0.0)) sky += daylight * integrate(radius, view, sun, false, 24, ignored);
    if (any(sky_lunar_flux.rgb > 0.0)) sky += sky_lunar_flux.rgb * integrate(radius, view, moon, false, 16, ignored);
    float3 night = darkness * lerp(float3(0.00060, 0.00056, 0.00057), float3(0.00028, 0.00040, 0.00066), saturate(view.y));
    if (view.y * radius < -horizon_distance(radius)) night = 0.0;
    float3 cloud = daylight * smoothstep(-0.07, 0.23, sun.y) * (0.18 + 0.18 * pow(saturate(dot(view,sun)),6.0))
        + 0.22 * sky_lunar_flux.rgb * smoothstep(-0.03, 0.27, moon.y) + 0.28 * night;
    // Direct discs belong exclusively to primary camera rays.
    float3 radiance = sky + night;
    float transmission = cloud_layer(view, darkness < 0.5 ? sun : moon, radiance, cloud);
    return float4(clamp(radiance * sky_night_controls.w, 0.0, 65504.0), transmission);
}

float4 SkyFilter(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    int tile = int(pos.x) / 128;
    float3 n = sky_direction(float2((pos.x - 128 * tile - 1.0) / 126.0, uv.y));
    float3 tangent = normalize(cross(abs(n.y) < 0.999 ? float3(0,1,0) : float3(1,0,0), n));
    float3 bitangent = cross(n, tangent);
    float roughness = (tile + 1.0) / 3.0;
    float alpha = roughness * roughness;
    float3 sum = 0.0;
    float weight = 0.0;
    [loop] for (int i = 0; i < 48; ++i)
    {
        float u = (i + 0.5) / 48.0;
        float az = 2.39996323 * i;
        // Cosine hemisphere for diffuse, GGX half vectors for glossy lobes.
        float cosine = tile == 3 ? sqrt(1.0 - u) : sqrt((1.0 - u) / (1.0 + (alpha * alpha - 1.0) * u));
        float3 h = cosine * n + sqrt(saturate(1.0 - cosine * cosine)) * (cos(az) * tangent + sin(az) * bitangent);
        float3 d = tile == 3 ? h : reflect(-n, h);
        // At normal view the half-vector PDF already includes D/4.
        // Only the Smith masking factor remains in the projected GGX lobe.
        float w = tile == 3 ? 1.0 : pbr_ggx_g1(saturate(dot(n,d)), alpha);
        sum += w * pass_input.SampleLevel(environment_sampler, sky_uv(d), 0).rgb;
        weight += w;
    }
    return float4(sum / max(1e-6, weight), 1.0);
}
