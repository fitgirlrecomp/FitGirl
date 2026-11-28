#define RS "RootFlags(ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT),RootConstants(num32BitConstants=5,b0),DescriptorTable(SRV(t0,numDescriptors=1)),DescriptorTable(Sampler(s0,numDescriptors=1))"
cbuffer Parameters : register(b0) { float4 tint; float depth; }
Texture2D<float4> image : register(t0);
SamplerState image_sampler : register(s0);
struct Input { float2 position : POSITION; float2 uv : TEXCOORD0; };
struct Varying { float4 position : SV_Position; float2 uv : TEXCOORD0; };
[RootSignature(RS)] Varying vertex_main(Input i) {
    Varying o; o.position=float4(i.position,depth,1); o.uv=i.uv;
#ifdef VS_RESOURCE
    o.position.z += image.SampleLevel(image_sampler,i.uv,0).x*.001;
#endif
    return o;
}
[RootSignature(RS)] float4 fragment_main(Varying i) : SV_Target0 {
    return image.Sample(image_sampler,i.uv)*tint;
}
