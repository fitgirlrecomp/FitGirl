// Own shader. Dispatch intentionally exceeds the 128-element UAV view in the fixture.
RWStructuredBuffer<uint> Destination : register(u0);
cbuffer Constants : register(b0) { uint Seed; };
[RootSignature("DescriptorTable(UAV(u0, numDescriptors=1, offset=2, flags=DESCRIPTORS_STATIC_KEEPING_BUFFER_BOUNDS_CHECKS)),RootConstants(num32BitConstants=1,b0)")]
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
#ifdef SYNTHETIC_FRAME
    Destination[id.x] = 0xff400000 | (((id.x / 16) * 31) << 8) | ((Seed + 19 * (id.x % 16)) & 255);
#else
    Destination[id.x] = Seed + 7 * id.x;
#endif
}
