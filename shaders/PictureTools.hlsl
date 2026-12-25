// SPDX-License-Identifier: GPL-3.0-only
// Magnifier and crosshair from CapturaFX (Antonio), over the finished picture.
Texture2D<float4> Copy : register(t0);
SamplerState linearClamp : register(s0);
cbuffer Params : register(b0)
{
    float2 origin;        // corner of the drawn square in the window
    float side;           // its size in pixels
    int mode;             // 0 magnifier, 1 crosshair
    float2 copySize;      // magnifier: copied area and the point under its centre
    float2 centre;
    float zoom;
    int shape;            // magnifier: 1 round; crosshair: 0 cross+dot, 1 cross, 2 dot, 3 circle, 4 T
    int output;           // 0 SDR, 1 scRGB, 2 HDR10
    float white;          // nits of SDR white in HDR
    float3 colour;
    float opacity;
    float size;
    float thickness;
    float gap;
    float outline;
};
float4 vsMain(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0, 1); }

float3 show(float3 srgb)
{
    if (output == 0) return srgb;
    const float3 c = select(srgb <= 0.04045, srgb / 12.92, pow((srgb + 0.055) / 1.055, 2.4)) * white;
    if (output == 1) return c / 80.0;
    const float3 wide = float3(dot(c, float3(0.6274, 0.3293, 0.0433)), dot(c, float3(0.0691, 0.9195, 0.0114)), dot(c, float3(0.0164, 0.0880, 0.8956)));
    const float3 y = pow(saturate(wide / 10000.0), 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 78.84375);
}
float3 catmullRom(float2 p)
{
    const float2 t1 = floor(p - 0.5) + 0.5, f = p - t1;
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    const float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    float3 sum = 0;
    for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) {
        const float wx = x == 0 ? w0.x : x == 1 ? w1.x : x == 2 ? w2.x : w3.x, wy = y == 0 ? w0.y : y == 1 ? w1.y : y == 2 ? w2.y : w3.y;
        sum += Copy.Load(int3(clamp(int2(t1) + int2(x, y) - 1, 0, int2(copySize) - 1), 0)).rgb * wx * wy;
    }
    return output == 1 ? sum : saturate(sum);
}
float box(float2 d, float2 low, float2 high) { return max(max(low.x - d.x, d.x - high.x), max(low.y - d.y, d.y - high.y)); }
// Signed distance to the crosshair, grown by `extra`.
float aim(float2 d, float extra)
{
    const float half_ = thickness * 0.5 + extra;
    float s = 1e6;
    if (shape == 0 || shape == 1 || shape == 4) {
        const float from = gap - extra, to = gap + size + extra;
        s = min(s, box(d, float2(from, -half_), float2(to, half_)));
        s = min(s, box(d, float2(-to, -half_), float2(-from, half_)));
        s = min(s, box(d, float2(-half_, from), float2(half_, to)));
        if (shape != 4) s = min(s, box(d, float2(-half_, -to), float2(half_, -from)));
    }
    if (shape == 3) s = min(s, abs(length(d) - (gap + size)) - max(0.5, half_));
    if (shape == 0 || shape == 2 || shape == 3) s = min(s, length(d) - (thickness * (shape == 2 ? 0.9 : 0.7) + extra));
    return s;
}
float4 psMain(float4 position : SV_Position) : SV_Target
{
    const float2 d = position.xy - origin - 0.5 * side;
    if (mode == 0) {
        const float r = side * 0.5, distance_ = shape == 1 ? length(d) : max(abs(d.x), abs(d.y));
        const float a = 1.0 - smoothstep(r - 1.5, r - 0.5, distance_);
        if (a <= 0) return 0;
        const float ring = max(2.0, r * 0.025);
        const float3 c = distance_ > r - ring ? show(0.92) : distance_ > r - 2.0 * ring ? show(0.05) : catmullRom(centre + d / zoom);
        return float4(c * a, a);
    }
    const float inner = saturate(0.5 - aim(d, 0)), outer = outline > 0 ? saturate(0.5 - aim(d, outline)) : inner;
    const float a = max(inner, outer) * opacity;
    return float4(show(colour) * inner * opacity, a);
}
