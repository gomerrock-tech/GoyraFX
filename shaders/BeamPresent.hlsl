// SPDX-License-Identifier: GPL-3.0-only
// One refresh of the CRT beam simulation or of black frame insertion, from
// CapturaFX (Antonio). The beam follows the published method of Mark Rejhon
// (Blur Busters) and Timothy Lottes: each pixel lights for as long as its
// brightness asks, starting when the beam passes over its row.
Texture2D<float4> previous : register(t0);
Texture2D<float4> older : register(t1);
Texture2D<float4> next : register(t2);
cbuffer Params : register(b0)
{
    float height;
    float start;      // refreshes since the cycle began
    float cycle;      // refreshes per cycle
    float gain;       // beam: share of the brightness kept
    int mode;         // 0 as it is, 1 beam (SDR only), 2 black frames
    float lit;        // black frames: refreshes with picture
};
float4 vsMain(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0, 1); }

float3 toLinear(float3 c) { c = saturate(c); return select(c > 0.04045, pow((c + 0.055) / 1.055, 2.4), c / 12.92); }
float3 toSrgb(float3 c) { c = saturate(c); return select(c > 0.0031308, pow(c, 1.0 / 2.4) * 1.055 - 0.055, c * 12.92); }
float3 light(float from, float3 length_) { return max(0.0, min(from + length_, start + 1.0) - max(from, start)); }

float4 psMain(float4 position : SV_Position) : SV_Target
{
    const int3 at = int3(position.xy, 0);
    const float3 now = previous.Load(at).rgb;
    if (mode == 0) return float4(now, 1.0);
    if (mode == 2) return float4(start < lit - 0.001 ? now : 0.0, 1.0);
    const float scale = cycle * gain, row = position.y / height * cycle;
    return float4(toSrgb(light(row - cycle, toLinear(older.Load(at).rgb) * scale) + light(row, toLinear(now) * scale) +
                         light(row + cycle, toLinear(next.Load(at).rgb) * scale)), 1.0);
}
