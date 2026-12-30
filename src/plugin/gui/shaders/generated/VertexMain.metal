#include <metal_stdlib>
#include <metal_math>
#include <metal_texture>
using namespace metal;
struct VertexMain_Result_0
{
    float4 pos_0 [[position]];
    float4 col_0 [[user(COLOR)]];
    float2 uv_0 [[user(TEXCOORD)]];
};

struct vertexInput_0
{
    float2 pos_1 [[attribute(0)]];
    float2 uv_1 [[attribute(1)]];
    float4 col_1 [[attribute(2)]];
};

struct ViewConstants_0
{
    float2 pixels_to_clip_0;
};

struct Varyings_0
{
    float4 pos_2;
    float4 col_2;
    float2 uv_2;
};

[[vertex]] VertexMain_Result_0 VertexMain(vertexInput_0 _S1 [[stage_in]], ViewConstants_0 constant* view_0 [[buffer(0)]])
{
    thread Varyings_0 output_0;
    (&output_0)->pos_2 = float4(_S1.pos_1.x * view_0->pixels_to_clip_0.x - 1.0f, 1.0f - _S1.pos_1.y * view_0->pixels_to_clip_0.y, 0.0f, 1.0f);
    (&output_0)->col_2 = _S1.col_1;
    (&output_0)->uv_2 = _S1.uv_1;
    thread VertexMain_Result_0 _S2;
    (&_S2)->pos_0 = output_0.pos_2;
    (&_S2)->col_0 = output_0.col_2;
    (&_S2)->uv_0 = output_0.uv_2;
    return _S2;
}

