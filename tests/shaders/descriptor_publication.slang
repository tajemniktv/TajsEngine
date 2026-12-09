StructuredBuffer<uint> first : register(t0);
StructuredBuffer<uint> second : register(t1);
RWTexture2D<uint> result : register(u0);
cbuffer Destination : register(b0) { uint row; };

[numthreads(1, 1, 1)]
void DescriptorPublication(uint3 thread : SV_DispatchThreadID) {
    result[uint2(0, row)] = first[0];
    result[uint2(1, row)] = second[0];
    result[uint2(2, row)] = first[0] + 16u * second[0];
}
