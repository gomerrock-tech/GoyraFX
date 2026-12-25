// Scales the picture to the lines a ShaderGlass filter reads (FilterChain):
// the average of the source area behind each output pixel.
cbuffer Size : register(b0)
{
    float2 sourceSize;
    float2 outputSize;
};
Texture2D<float4> source : register(t0);
SamplerState linearClamp : register(s0);

float4 vsMain(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.0, 1.0);
}

float4 psMain(float4 position : SV_Position) : SV_Target
{
    const float2 ratio = sourceSize / outputSize;
    if (all(abs(ratio - 1.0) < 1e-4))
        return float4(source.Load(int3(position.xy, 0)).rgb, 1.0);
    const float2 first = (position.xy - 0.5) * ratio;
    // One bilinear tap covers two source texels.
    const int2 taps = clamp(int2(ceil(ratio * 0.5 - 1e-3)), 1, 8);
    float3 sum = 0.0;
    for (int y = 0; y < taps.y; ++y)
        for (int x = 0; x < taps.x; ++x)
            sum += source.SampleLevel(linearClamp, (first + (float2(x, y) + 0.5) * ratio / float2(taps)) / sourceSize, 0).rgb;
    return float4(sum / float(taps.x * taps.y), 1.0);
}
