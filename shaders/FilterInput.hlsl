// Colour and size conversion around the presentation filters (FilterChain and
// NetScaler): the average of the source area behind each output pixel, and the
// way in and out of HDR. The HDR part comes from CapturaFX (Antonio).
cbuffer Size : register(b0)
{
    float2 sourceSize;
    float2 outputSize;
    int mode;      // 0 copy; to SDR: 1 PQ, 2 scRGB; 3 scRGB to PQ; 4 PQ to scRGB; SDR back to HDR: 5 PQ, 6 scRGB
    float white;   // nits of SDR white
    float peak;    // nits where the tone curve of the SDR copy ends
    float unused;
    float2 corner; // of the viewport in the target
};
Texture2D<float4> source : register(t0);
Texture2D<float4> original : register(t1);   // modes 5 and 6: the HDR picture the filter started from
SamplerState linearClamp : register(s0);

static const float3x3 to2020 = {0.6274, 0.3293, 0.0433, 0.0691, 0.9195, 0.0114, 0.0164, 0.0880, 0.8956};
static const float3x3 to709 = {1.6605, -0.5876, -0.0728, -0.1246, 1.1329, -0.0083, -0.0182, -0.1006, 1.1187};
static const float3 luma2020 = float3(0.2627, 0.6780, 0.0593);

float3 fromPq(float3 e)
{
    const float3 p = pow(saturate(e), 1.0 / 78.84375);
    return 10000.0 * pow(max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 1.0 / 0.1593017578125);
}
float3 toPq(float3 nits)
{
    const float3 y = pow(saturate(nits / 10000.0), 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 78.84375);
}
// BT.2390 shoulder from the HDR peak to SDR white, in nits.
float toneCurve(float nits)
{
    const float top = toPq(peak.xxx).x, limit = toPq(white.xxx).x / top;
    float e = min(toPq(nits.xxx).x / top, 1.0);
    const float knee = max(1.5 * limit - 0.5, 0.0);
    if (e > knee) {
        const float t = (e - knee) / (1.0 - knee), t2 = t * t, t3 = t2 * t;
        e = (2.0 * t3 - 3.0 * t2 + 1.0) * knee + (t3 - 2.0 * t2 + t) * (1.0 - knee) + (-2.0 * t3 + 3.0 * t2) * limit;
    }
    return fromPq((e * top).xxx).x;
}
float3 srgbEncode(float3 c) { c = saturate(c); return select(c <= 0.0031308, 12.92 * c, 1.055 * pow(c, 1.0 / 2.4) - 0.055); }
float3 srgbDecode(float3 c) { c = saturate(c); return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4)); }
float3 wideNits(float3 c, bool pq) { return pq ? fromPq(c) : max(mul(to2020, c * 80.0), 0.0); }

float4 vsMain(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.0, 1.0);
}

float3 area(float2 at)
{
    const float2 ratio = sourceSize / outputSize;
    if (all(abs(ratio - 1.0) < 1e-4)) return source.Load(int3(at, 0)).rgb;
    const float2 first = (at - 0.5) * ratio;
    // One bilinear tap covers two source texels.
    const int2 taps = clamp(int2(ceil(ratio * 0.5 - 1e-3)), 1, 8);
    float3 sum = 0.0;
    for (int y = 0; y < taps.y; ++y)
        for (int x = 0; x < taps.x; ++x)
            sum += source.SampleLevel(linearClamp, (first + (float2(x, y) + 0.5) * ratio / float2(taps)) / sourceSize, 0).rgb;
    return sum / float(taps.x * taps.y);
}


float4 psMain(float4 position : SV_Position) : SV_Target
{
    const float2 at = position.xy - corner;
    const float3 c = area(at);
    if (mode == 0) return float4(c, 1.0);
    if (mode == 3) return float4(toPq(wideNits(c, false)), 1.0);
    if (mode == 4) return float4(mul(to709, fromPq(c)) / 80.0, 1.0);
    if (mode <= 2) {
        float3 nits = wideNits(c, mode == 1);
        const float y = dot(nits, luma2020);
        nits *= (y > 1e-6 ? toneCurve(y) / y : 0.0) / white;
        return float4(srgbEncode(mul(to709, nits)), 1.0);
    }
    // Each area gets back the brightness the SDR copy took from it.
    float3 nits = mul(to2020, srgbDecode(c) * white);
    const float y = min(dot(wideNits(original.SampleLevel(linearClamp, at / outputSize, 0).rgb, mode == 5), luma2020), peak);
    if (y > 1.0) nits *= max(1.0, y / max(toneCurve(y), 1e-3));
    return float4(mode == 5 ? toPq(nits) : mul(to709, nits) / 80.0, 1.0);
}
