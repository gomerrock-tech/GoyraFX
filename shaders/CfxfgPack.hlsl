// SPDX-License-Identifier: GPL-3.0-only
// CapturaFX Frame Generation (CfxfgBackend): colour frame -> the network's
// uint8 BGR tensor [1,h,w,3], averaging the area behind each texel. Mode 1
// writes the timestep; mode 2 clears the still-pixel counter.
cbuffer Constants : register(b0)
{
    uint2 frame;
    uint2 tensor;   // width is a multiple of 128
    uint mode;
    float value;
    uint2 unused;
};
Texture2D<float4> colour : register(t0);
SamplerState linearClamp : register(s1);
RWByteAddressBuffer target : register(u0);

uint3 texel(uint2 at)
{
    const float2 ratio = float2(frame) / float2(tensor);
    const int2 taps = clamp(int2(ceil(ratio * 0.5 - 1e-3)), 1, 8);
    float3 sum = 0.0;
    for (int y = 0; y < taps.y; ++y)
        for (int x = 0; x < taps.x; ++x)
            sum += colour.SampleLevel(linearClamp, (float2(at) + (float2(x, y) + 0.5) / float2(taps)) * ratio / float2(frame), 0).rgb;
    return uint3(saturate(sum / float(taps.x * taps.y)) * 255.0 + 0.5);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (mode == 1) { if (all(id == 0)) target.Store(0, asuint(value)); return; }
    if (mode == 2) { if (all(id.xy < tensor)) target.Store((id.y * tensor.x + id.x) * 4, 0u); return; }
    // Four pixels are three words.
    const uint2 at = uint2(id.x * 4, id.y);
    if (any(at >= tensor)) return;
    const uint3 a = texel(at), b = texel(at + uint2(1, 0)), c = texel(at + uint2(2, 0)), d = texel(at + uint2(3, 0));
    target.Store3((at.y * tensor.x + at.x) * 3, uint3(
        a.b | a.g << 8 | a.r << 16 | b.b << 24,
        b.g | b.r << 8 | c.b << 16 | c.g << 24,
        c.r | d.b << 8 | d.g << 16 | d.r << 24));
}
