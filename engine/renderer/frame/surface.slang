#include "frame.slangh"

float4 SurfaceProducts(Surface input) : SV_Target {
    return float4(normalize(input.normal), input.material.x);
}
