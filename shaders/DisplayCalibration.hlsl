// SPDX-License-Identifier: GPL-3.0-only
// Guided HDR calibration of the monitor, from CapturaFX (Antonio): the four test
// pictures and the adjustment they lead to (peak, white point and saturation).
Texture2D<float4> picture : register(t0);
cbuffer Params : register(b0)
{
    float2 origin;    // the picture in the target
    float2 size;
    float3 whiteGain;
    float saturation;
    float peak;       // nits, 0 no limit
    float sourcePeak;
    float white;      // nits of reference white
    int step;         // -1 adjust the picture; 0 peak, 1 white, 2 white point, 3 saturation
    int scRgb;
};
static const float3x3 to2020 = {0.6274, 0.3293, 0.0433, 0.0691, 0.9195, 0.0114, 0.0164, 0.0880, 0.8956};
static const float3x3 to709 = {1.6605, -0.5876, -0.0728, -0.1246, 1.1329, -0.0083, -0.0182, -0.1006, 1.1187};
float4 vsMain(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0, 1); }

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
float3 fitPeak(float3 n)
{
    const float m = max(n.r, max(n.g, n.b));
    if (peak <= 0.0 || sourcePeak <= peak || m <= 0.0) return n;
    const float top = toPq(sourcePeak.xxx).x, limit = toPq(peak.xxx).x / top;
    float e = min(toPq(m.xxx).x / top, 1.0);
    const float knee = max(1.5 * limit - 0.5, 0.0);
    if (e > knee) {
        const float t = (e - knee) / (1.0 - knee), t2 = t * t, t3 = t2 * t;
        e = (2.0 * t3 - 3.0 * t2 + 1.0) * knee + (t3 - 2.0 * t2 + t) * (1.0 - knee) + (-2.0 * t3 + 3.0 * t2) * limit;
    }
    return n * (min(fromPq((e * top).xxx).x, peak) / m);
}
float3 adjust(float3 n)   // BT.2020, nits
{
    const float y = dot(n, float3(0.2627, 0.6780, 0.0593));
    return fitPeak(max(y + (n - y) * saturation, 0.0) * whiteGain);
}
float4 show(float3 nits) { return float4(scRgb == 1 ? mul(to709, nits) / 80.0 : toPq(nits), 1.0); }

float3 panel(float2 uv)   // sRGB
{
    if (step == 1) {
        if (uv.y < 0.62) { const int k = min(int(uv.x * 4.0), 3); return (k == 0 ? 1.0 : k == 1 ? 0.85 : k == 2 ? 0.6 : 0.35).xxx; }
        return (floor(uv.x * 11.0) / 10.0).xxx;
    }
    const int k = min(int(uv.x * 6.0), 5);
    if (step == 2) return uv.y > 0.82 ? 1.0 : (0.25 + 0.15 * float(k)).xxx;
    static const float3 bars[6] = {float3(0.75, 0, 0), float3(0, 0.75, 0), float3(0, 0, 0.75), float3(0, 0.75, 0.75), float3(0.75, 0, 0.75), float3(0.75, 0.75, 0)};
    static const float3 natural[6] = {float3(232, 190, 160), float3(198, 134, 96), float3(120, 75, 50), float3(110, 160, 220), float3(70, 130, 60), float3(128, 128, 128)};
    return uv.y < 0.5 ? bars[k] : natural[k] / 255.0;
}
float4 psMain(float4 position : SV_Position) : SV_Target
{
    if (step < 0) {
        const float3 c = picture.Load(int3(position.xy, 0)).rgb;
        return show(adjust(scRgb == 1 ? max(mul(to2020, c * 80.0), 0.0) : fromPq(c)));
    }
    const float2 uv = (position.xy - origin) / size;
    if (any(uv < 0.0) || any(uv >= 1.0)) return float4(0, 0, 0, 1);
    if (step == 0) {
        const float2 q = (uv - 0.5) * float2(size.x / size.y, 1.0);
        const float d = max(abs(q.x), abs(q.y));
        return show((d < 0.07 ? 10000.0 : d < 0.20 ? peak : 0.0).xxx);
    }
    // The panels go through the adjustment, but not the peak limit's source: white is far below it.
    const float3 c = panel(uv);
    return show(adjust(mul(to2020, select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4)) * white)));
}
