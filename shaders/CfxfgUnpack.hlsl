// SPDX-License-Identifier: GPL-3.0-only
// CapturaFX Frame Generation (CfxfgBackend): the network's half-float tensors
// [1,h,w,c] -> textures the final blend can filter.
cbuffer Constants : register(b0) { uint2 tensor; uint2 unused0; uint4 unused1; };
// Raw buffers stay in UNORDERED_ACCESS: DirectML writes them in that state.
RWByteAddressBuffer flowTensor : register(u0);   // 4: previous.xy, current.xy (uv)
RWByteAddressBuffer auxTensor : register(u1);    // 4: mask, confidence, still, 0
RWByteAddressBuffer resTensor : register(u2);    // 3: colour correction
RWTexture2D<float4> flowTexture : register(u3);
RWTexture2D<float4> auxTexture : register(u4);
RWTexture2D<float4> resTexture : register(u5);

float4 halves(uint2 v) { return float4(f16tof32(v.x), f16tof32(v.x >> 16), f16tof32(v.y), f16tof32(v.y >> 16)); }

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= tensor)) return;
    const uint index = id.y * tensor.x + id.x;
    flowTexture[id.xy] = halves(flowTensor.Load2(index * 8));
    auxTexture[id.xy] = halves(auxTensor.Load2(index * 8));
    const uint at = index * 6;
    const uint2 raw = resTensor.Load2(at & ~3u);
    const float4 v = halves(raw);
    resTexture[id.xy] = float4((at & 2u) != 0 ? v.yzw : v.xyz, 0.0);
}
