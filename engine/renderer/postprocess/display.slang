module display;

public float3 linear_to_srgb(float3 linear) {
    return lerp(linear * 12.92, 1.055 * pow(linear, 1.0 / 2.4) - 0.055,
                step(float3(0.0031308), linear));
}

public float3 display_rgb(float3 scene_linear) {
    const float3 positive = max(scene_linear, 0.0);
    return linear_to_srgb(positive / (1.0 + positive));
}
