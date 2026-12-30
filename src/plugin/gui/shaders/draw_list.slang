// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

struct ViewConstants {
    float2 pixels_to_clip; // 2 / framebuffer size
};

#ifdef VULKAN
[[vk::push_constant]] ConstantBuffer<ViewConstants> view;
#else
ConstantBuffer<ViewConstants> view;
#endif

[[vk::binding(0, 0)]] Texture2D<float4> tex;
[[vk::binding(1, 0)]] SamplerState tex_sampler;

struct VertexIn {
    [[vk::location(0)]] float2 pos : POSITION;
    [[vk::location(1)]] float2 uv : TEXCOORD0;
    [[vk::location(2)]] float4 col : COLOR0;
};

struct Varyings {
    float4 pos : SV_Position;
    [[vk::location(0)]] float4 col : COLOR0;
    [[vk::location(1)]] float2 uv : TEXCOORD0;
};

[shader("vertex")]
Varyings VertexMain(VertexIn input) {
    Varyings output;
    output.pos = float4(input.pos.x * view.pixels_to_clip.x - 1, 1 - input.pos.y * view.pixels_to_clip.y, 0, 1);
    output.col = input.col;
    output.uv = input.uv;
    return output;
}

// Hides banding in gradients. Below half of an 8-bit step, so solid colours stay exact.
float DitherNoise(float2 pixel) {
    float noise = frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
    return (noise - 0.5) * (0.98 / 255.0);
}

[shader("fragment")]
float4 ImageFragmentMain(Varyings input) : SV_Target {
    float4 colour = tex.Sample(tex_sampler, input.uv) * input.col;
    return float4(colour.rgb + DitherNoise(input.pos.xy), colour.a);
}

// The font atlas is single-channel: coverage for glyphs, the white texels and the blur curves.
[shader("fragment")]
float4 AtlasFragmentMain(Varyings input) : SV_Target {
    float coverage = tex.Sample(tex_sampler, input.uv).r;
    return float4(input.col.rgb + DitherNoise(input.pos.xy), input.col.a * coverage);
}
