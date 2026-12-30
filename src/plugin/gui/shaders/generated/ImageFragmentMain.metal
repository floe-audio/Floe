#include <metal_stdlib>
#include <metal_math>
#include <metal_texture>
using namespace metal;
float DitherNoise_0(float2 pixel_0)
{
    return (fract(52.982917785644531f * fract(dot(pixel_0, float2(0.067110560834407806f, 0.0058371499180793762f)))) - 0.5f) * 0.0038431372959166765f;
}

struct pixelOutput_0
{
    float4 output_0 [[color(0)]];
};

struct pixelInput_0
{
    float4 col_0 [[user(COLOR)]];
    float2 uv_0 [[user(TEXCOORD)]];
};

struct KernelContext_0
{
    texture2d<float, access::sample> tex_0;
    sampler tex_sampler_0;
};

[[fragment]] pixelOutput_0 ImageFragmentMain(pixelInput_0 _S1 [[stage_in]], float4 pos_0 [[position]], texture2d<float, access::sample> tex_1 [[texture(0)]], sampler tex_sampler_1 [[sampler(0)]])
{
    thread KernelContext_0 kernelContext_0;
    (&kernelContext_0)->tex_0 = tex_1;
    (&kernelContext_0)->tex_sampler_0 = tex_sampler_1;
    float4 colour_0 = ((tex_1).sample((tex_sampler_1), (_S1.uv_0))) * _S1.col_0;
    pixelOutput_0 _S2 = { float4(colour_0.xyz + float3(DitherNoise_0(pos_0.xy)) , colour_0.w) };
    return _S2;
}

