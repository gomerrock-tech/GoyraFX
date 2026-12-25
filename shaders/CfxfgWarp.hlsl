// SPDX-License-Identifier: GPL-3.0-only
// CapturaFX Frame Generation (CfxfgBackend): the generated frame at full
// resolution, as interpAI in CapturaFX does it. Both real frames follow the
// network's motion; where it is not sure, the nearest one wins; still pixels
// (HUD) come from it without moving. After a cut, the new frame as it is.
cbuffer Constants : register(b0) { uint2 frame; float time; float unused0; uint4 unused1; };
Texture2D<float4> previous : register(t0);
Texture2D<float4> current : register(t1);
Texture2D<float4> flow : register(t2);
Texture2D<float4> aux : register(t3);
Texture2D<float4> correction : register(t4);
ByteAddressBuffer cut : register(t5);
SamplerState linearClamp : register(s1);
RWTexture2D<float4> output : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= frame)) return;
    if (cut.Load(0) != 0) { output[id.xy] = float4(current.Load(int3(id.xy, 0)).rgb, 1.0); return; }
    const float2 at = (float2(id.xy) + 0.5) / float2(frame);
    const float4 motion = flow.SampleLevel(linearClamp, at, 0), a = aux.SampleLevel(linearClamp, at, 0);
    const float3 from = previous.SampleLevel(linearClamp, at + motion.xy, 0).rgb, to = current.SampleLevel(linearClamp, at + motion.zw, 0).rgb;
    const bool early = time < 0.5;
    float3 c = saturate(lerp(to, from, saturate(a.r)) + correction.SampleLevel(linearClamp, at, 0).rgb);
    c = lerp(early ? from : to, c, saturate((a.g - 0.25) / 0.35));
    c = lerp(c, early ? previous.Load(int3(id.xy, 0)).rgb : current.Load(int3(id.xy, 0)).rgb, saturate(a.b));
    output[id.xy] = float4(c, 1.0);
}
