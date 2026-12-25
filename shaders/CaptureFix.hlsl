// SPDX-License-Identifier: GPL-3.0-only
// Capture card correction from CapturaFX (Antonio): MJPG block edges, colour
// detail lost to chroma subsampling, and banding. SDR only. The source holds
// linear light; the corrections work on the encoded signal the card sent.
Texture2D<float4> Source : register(t0);
Texture2D<float4> StatA : register(t1);
Texture2D<float4> StatM : register(t2);
RWTexture2D<float4> Output : register(u0);
RWTexture2D<float4> Output2 : register(u1);
SamplerState linearClamp : register(s1);
cbuffer Params : register(b0)
{
    int2 extent;
    int stage;            // 0 encode, 1 blocks, 2 blurred luma, 3 statistics, 4 colour, 5 banding, 6 decode
    int chroma;           // 1 4:2:0, 2 4:2:2
    float bandThreshold;
    float bandRange;
};
static const float BlockThreshold = 0.035;

float3 encode(float3 c) { c = saturate(c); return select(c <= 0.0031308, 12.92 * c, 1.055 * pow(c, 1.0 / 2.4) - 0.055); }
float3 decode(float3 c) { return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4)); }
float3 pixel(int2 p) { return Source.Load(int3(clamp(p, 0, extent - 1), 0)).rgb; }
float luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
float3 toYcc(float3 c) { const float y = luma(c); return float3(y, (c.b - y) / 1.8556, (c.r - y) / 1.5748); }
float3 toRgb(float3 v) { return float3(v.x + 1.5748 * v.z, v.x - 0.1873 * v.y - 0.4681 * v.z, v.x + 1.8556 * v.y); }

// Smooths the step at an 8x8 edge only where both sides are flat.
float3 blockEdge(int d, float3 p1, float3 p0, float3 q0, float3 q1)
{
    const float s = abs(luma(q0) - luma(p0));
    const float inside = max(abs(luma(p1) - luma(p0)), abs(luma(q1) - luma(q0)));
    if (s < 0.5 / 255.0 || s > BlockThreshold || inside > BlockThreshold * 0.5 || inside >= s) return 0;
    return (q0 - p0) * (d == -2 ? 0.125 : d == -1 ? 0.375 : d == 0 ? -0.375 : d == 1 ? -0.125 : 0.0);
}
float3 deblock(int2 p)
{
    float3 add = 0;
    const int2 m = p & 7;
    if (m.x <= 1 || m.x >= 6) {
        const int b = m.x >= 6 ? p.x + 8 - m.x : p.x - m.x;
        if (b > 0 && b < extent.x) add += blockEdge(p.x - b, pixel(int2(b - 2, p.y)), pixel(int2(b - 1, p.y)), pixel(int2(b, p.y)), pixel(int2(b + 1, p.y)));
    }
    if (m.y <= 1 || m.y >= 6) {
        const int b = m.y >= 6 ? p.y + 8 - m.y : p.y - m.y;
        if (b > 0 && b < extent.y) add += blockEdge(p.y - b, pixel(int2(p.x, b - 2)), pixel(int2(p.x, b - 1)), pixel(int2(p.x, b)), pixel(int2(p.x, b + 1)));
    }
    return pixel(p) + add;
}
// Luma as blurred as the colour arrived.
float4 blurredLuma(int2 p)
{
    const float2 texel = 1.0 / float2(extent), at = (float2(p) + 0.5) * texel;
    const float2 reach = float2(1.25, chroma == 2 ? 0.0 : 1.25);
    float sum = 0;
    for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x)
        sum += luma(Source.SampleLevel(linearClamp, at + reach * float2(x, y) * texel, 0).rgb);
    return float4(pixel(p), sum / 9.0);
}
// How colour follows luma in each area, at half size.
void statistics(int2 at)
{
    const int2 p = at * 2;
    float sy = 0, syy = 0;
    float2 sc = 0, syc = 0, low = 9, high = -9;
    for (int y = -2; y <= 3; ++y) for (int x = -2; x <= 3; ++x) {
        const float4 v = Source.Load(int3(clamp(p + int2(x, y), 0, extent - 1), 0));
        const float2 c = toYcc(v.rgb).yz;
        sy += v.a; syy += v.a * v.a; sc += c; syc += v.a * c;
        low = min(low, c); high = max(high, c);
    }
    const float my = sy / 36.0;
    const float variance = max(syy / 36.0 - my * my, 0.0);
    Output[at] = float4(clamp((syc / 36.0 - my * sc / 36.0) / (variance + 1e-3), -2.0, 2.0), 0, 1);
    Output2[at] = float4(low, high);
}
float3 sharpColour(int2 p)
{
    uint w, h;
    StatA.GetDimensions(w, h);
    const float2 uv = (float2(p) + 0.5) / (float2(w, h) * 2.0);
    const float4 range = StatM.SampleLevel(linearClamp, uv, 0), c = Source.Load(int3(p, 0));
    const float3 y = toYcc(c.rgb);
    return saturate(toRgb(float3(y.x, clamp(y.yz + StatA.SampleLevel(linearClamp, uv, 0).xy * (y.x - c.a), range.xy, range.zw))));
}
uint mixBits(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }
float random(inout uint s) { s = mixBits(s); return float(s >> 8) * (1.0 / 16777216.0); }
// Mean of random points around when all are alike, plus very fine grain.
float3 deband(int2 p)
{
    const float2 texel = 1.0 / float2(extent), at = (float2(p) + 0.5) * texel;
    float3 c = pixel(p);
    uint seed = uint(p.x) * 1973u + uint(p.y) * 9277u + 26699u;
    for (int i = 1; i <= 2; ++i) {
        const float d = random(seed) * bandRange * float(i), angle = random(seed) * 6.2831853;
        const float2 o = d * float2(cos(angle), sin(angle));
        const float3 a = Source.SampleLevel(linearClamp, at + o * texel, 0).rgb, b = Source.SampleLevel(linearClamp, at - o * texel, 0).rgb;
        const float3 e = Source.SampleLevel(linearClamp, at + float2(-o.y, o.x) * texel, 0).rgb, f = Source.SampleLevel(linearClamp, at + float2(o.y, -o.x) * texel, 0).rgb;
        const float3 mean = (a + b + e + f) * 0.25;
        const float3 most = max(max(abs(a - c), abs(b - c)), max(abs(e - c), abs(f - c)));
        const float t = bandThreshold / float(i);
        if (max(most.r, max(most.g, most.b)) < t * 2.0) c = lerp(mean, c, step(t, abs(c - mean)));
    }
    return c + (random(seed) + random(seed) - 1.0) * (0.6 / 255.0);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const int2 p = int2(id.xy);
    if (stage == 3) { if (all(p < (extent + 1) / 2)) statistics(p); return; }
    if (any(p >= extent)) return;
    float4 c = float4(0, 0, 0, 1);
    if (stage == 0) c.rgb = encode(pixel(p));
    else if (stage == 1) c.rgb = deblock(p);
    else if (stage == 2) c = blurredLuma(p);
    else if (stage == 4) c.rgb = sharpColour(p);
    else if (stage == 5) c.rgb = deband(p);
    else c.rgb = decode(saturate(pixel(p)));
    Output[p] = c;
}
