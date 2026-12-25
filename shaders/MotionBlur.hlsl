// SPDX-License-Identifier: GPL-3.0-only
// Motion blur (gfx::MotionBlur) with the optical flow of CapturaFX (Antonio):
// patches fitted from coarse to fine as DIS does, then five smoothing rounds.
// One shader; `stage` picks the step.
cbuffer Params : register(b0)
{
    float2 lSize; float2 cSize;          // nivel actual y nivel más grueso (píxeles)
    float2 inSize; int lPatch; int lStride;
    int lIters; int lHasInit; int lOutUv; int stage;
    float lAlpha; float lSigma; float lEps; int linearLight;
    float2 flowPx; float blurAmt; float unused;
};
SamplerState linearClamp : register(s0);
Texture2D<float4> gIn   : register(t0);   // entrada genérica (RGB, luma de otro nivel o flujo)
Texture2D<float4> gRef  : register(t1);   // imagen de partida: (I, dI/dx, dI/dy); en el desenfoque, flujo A -> B
Texture2D<float4> gTgt  : register(t2);   // imagen de llegada (luma en .r); en el desenfoque, flujo B -> A
Texture2D<float4> gInit : register(t3);   // flujo del nivel más grueso (píxeles de ese nivel)
Texture2D<float4> gPatch: register(t4);   // flujo de cada parche

float4 vsMain(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0, 1); }

float brightness(float3 c)
{
    if (linearLight == 1) c = sqrt(saturate(c / 12.5));   // scRGB: hasta 1000 nits
    return dot(c, float3(0.299, 0.587, 0.114));
}
// luma (0..255) al tamaño del flujo: promedio de 4x4 muestras sobre el área de cada píxel
float4 FLuma(float2 pos) {
    float2 k = inSize / lSize;
    float2 base = floor(pos) * k;
    float acc = 0.0;
    [unroll] for (int b = 0; b < 4; b++)
        [unroll] for (int a = 0; a < 4; a++) {
            float2 q = (base + (float2(a, b) + 0.5) * k * 0.25) / inSize;
            acc += brightness(gIn.SampleLevel(linearClamp, q, 0).rgb);
        }
    return float4(acc / 16.0 * 255.0, 0, 0, 1);
}
// mitad de tamaño (promedio 2x2)
float4 FDown(float2 pos) {
    int2 p = int2(pos) * 2;
    int2 m = int2(inSize) - 1;
    float v = gIn.Load(int3(min(p, m), 0)).r + gIn.Load(int3(min(p + int2(1, 0), m), 0)).r
            + gIn.Load(int3(min(p + int2(0, 1), m), 0)).r + gIn.Load(int3(min(p + int2(1, 1), m), 0)).r;
    return float4(v * 0.25, 0, 0, 1);
}
// imagen de partida con su gradiente
float4 FPack(float2 pos) {
    int2 p = int2(pos);
    int2 m = int2(lSize) - 1;
    float c = gIn.Load(int3(p, 0)).r;
    float l = gIn.Load(int3(max(p - int2(1, 0), 0), 0)).r, r = gIn.Load(int3(min(p + int2(1, 0), m), 0)).r;
    float u = gIn.Load(int3(max(p - int2(0, 1), 0), 0)).r, d = gIn.Load(int3(min(p + int2(0, 1), m), 0)).r;
    return float4(c, 0.5 * (r - l), 0.5 * (d - u), 1);
}
float tgtAt(float2 px) { return gTgt.SampleLevel(linearClamp, (px + 0.5) / lSize, 0).r; }
// ¿cae dentro de la imagen de llegada? (lo que entra por un borde no tiene con qué compararse)
float inside(float2 px) { return (px.x >= -0.5 && px.y >= -0.5 && px.x <= lSize.x - 0.5 && px.y <= lSize.y - 0.5) ? 1.0 : 0.0; }
float2 initAt(float2 px) {
    if (lHasInit == 0) return float2(0, 0);
    return gInit.SampleLevel(linearClamp, (px + 0.5) / lSize, 0).xy * (lSize / cSize);
}
int2 patchOrigin(int2 q) { return min(q * lStride, int2(lSize) - lPatch); }
// coste de un parche con la media quitada (aguanta cambios de brillo)
float patchCost(int2 o, float2 u) {
    float sd = 0.0, sd2 = 0.0;
    for (int b = 0; b < lPatch; b++)
        for (int a = 0; a < lPatch; a++) {
            float2 px = float2(o + int2(a, b));
            float d = tgtAt(px + u) - gRef.Load(int3(o + int2(a, b), 0)).r;
            sd += d;
            sd2 += d * d;
        }
    float n = float(lPatch * lPatch);
    return (sd2 - sd * sd / n) / n;
}
// un parche: el mejor de varios puntos de partida y luego Gauss-Newton inverso (como DIS)
float4 FPatch(float2 pos) {
    int2 o = patchOrigin(int2(pos));
    float P = float(lPatch);
    float2 cands[5];
    cands[0] = initAt(float2(o) + P * 0.5);
    cands[1] = initAt(float2(o));
    cands[2] = initAt(float2(o) + float2(P, 0));
    cands[3] = initAt(float2(o) + float2(0, P));
    cands[4] = initAt(float2(o) + float2(P, P));
    float2 u = cands[0];
    float best = patchCost(o, u);
    int nc = lHasInit == 1 ? 5 : 1;
    for (int c = 1; c < nc; c++) {
        float e = patchCost(o, cands[c]);
        if (e < best) { best = e; u = cands[c]; }
    }
    float2 u0 = u;
    // constantes del parche de partida
    float sT = 0, sgx = 0, sgy = 0, hxx = 0, hxy = 0, hyy = 0, sgxT = 0, sgyT = 0;
    for (int b = 0; b < lPatch; b++)
        for (int a = 0; a < lPatch; a++) {
            float4 r = gRef.Load(int3(o + int2(a, b), 0));
            sT += r.x; sgx += r.y; sgy += r.z;
            hxx += r.y * r.y; hxy += r.y * r.z; hyy += r.z * r.z;
            sgxT += r.y * r.x; sgyT += r.z * r.x;
        }
    float n = P * P;
    float mT = sT / n;
    float cx = sgxT - mT * sgx, cy = sgyT - mT * sgy;
    float det = hxx * hyy - hxy * hxy;
    float reg = 1e-2 * (hxx + hyy) + 1e-3;
    hxx += reg; hyy += reg;
    det = hxx * hyy - hxy * hxy;
    if (det > 1e-6) {
        float ixx = hyy / det, ixy = -hxy / det, iyy = hxx / det;
        // cada vuelta mide también el coste del punto actual: se queda el mejor visto (no se pasa de largo)
        float2 bu = u;
        float be = best;
        bool stop = false;
        for (int it = 0; it <= lIters; it++) {
            float sI = 0, sgxI = 0, sgyI = 0, sd = 0, sd2 = 0, nin = 0;
            for (int b = 0; b < lPatch; b++)
                for (int a = 0; a < lPatch; a++) {
                    float4 r = gRef.Load(int3(o + int2(a, b), 0));
                    float2 q = float2(o + int2(a, b)) + u;
                    nin += inside(q);
                    float v = tgtAt(q);
                    sI += v; sgxI += r.y * v; sgyI += r.z * v;
                    float d = v - r.x;
                    sd += d; sd2 += d * d;
                }
            float e = (sd2 - sd * sd / n) / n;
            float2 jump = abs(u - u0);
            if (nin < n * 0.75) break;   // el parche se sale de la imagen: no hay con qué ajustarlo
            if (e < be && max(jump.x, jump.y) <= P * 2.0) { be = e; bu = u; }
            if (it == lIters || stop) break;
            float m1 = sI / n;
            float bx = sgxI - m1 * sgx - cx, by = sgyI - m1 * sgy - cy;
            float2 du = float2(ixx * bx + ixy * by, ixy * bx + iyy * by);
            u -= du;
            if (dot(du, du) < 1e-4) stop = true;   // ya no se mueve: una vuelta más para medir el coste
        }
        u = bu;
        best = be;
    }
    return float4(u, best, 1);
}
// densificado: cada píxel mezcla los parches que lo cubren, pesados por cuánto encajan en ese píxel
float4 FDensify(float2 pos) {
    int2 x = int2(pos);
    int2 np = (int2(lSize) - lPatch + lStride - 1) / lStride + 1;
    float i0 = gRef.Load(int3(x, 0)).r;
    float2 acc = 0;
    float wsum = 0.0;
    int2 hi = min(np - 1, x / lStride);
    int2 lo = max(int2(0, 0), (x - lPatch) / lStride);
    for (int qy = lo.y; qy <= np.y - 1; qy++) {
        int oy = min(qy * lStride, int(lSize.y) - lPatch);
        if (oy > x.y) break;
        if (x.y >= oy + lPatch) continue;
        for (int qx = lo.x; qx <= np.x - 1; qx++) {
            int ox = min(qx * lStride, int(lSize.x) - lPatch);
            if (ox > x.x) break;
            if (x.x >= ox + lPatch) continue;
            float2 u = gPatch.Load(int3(qx, qy, 0)).xy;
            float d = abs(tgtAt(float2(x) + u) - i0);
            float w = (inside(float2(x) + u) * 0.95 + 0.05) / max(1.0, d);
            acc += u * w;
            wsum += w;
        }
    }
    float2 f = wsum > 0.0 ? acc / wsum : float2(0, 0);
    return float4(lOutUv == 1 ? f / lSize : f, 0, 1);
}
// refinado (como el variacional de DIS): encaje de brillo con peso robusto + suavidad que respeta los
// bordes de la imagen. Una vuelta de Jacobi por pasada.
float4 FRefine(float2 pos) {
    int2 x = int2(pos);
    int2 m = int2(lSize) - 1;
    float2 u = gIn.Load(int3(x, 0)).xy;
    float i0 = gRef.Load(int3(x, 0)).r;
    float2 acc = 0;
    float ws = 0.0;
    [unroll] for (int k = 0; k < 4; k++) {
        int2 d = k == 0 ? int2(-1, 0) : (k == 1 ? int2(1, 0) : (k == 2 ? int2(0, -1) : int2(0, 1)));
        int2 q = clamp(x + d, int2(0, 0), m);
        float w = exp(-abs(gRef.Load(int3(q, 0)).r - i0) / lSigma);
        acc += w * gIn.Load(int3(q, 0)).xy;
        ws += w;
    }
    float2 ub = acc / ws;
    float2 px = float2(x) + u;
    float iw = tgtAt(px);
    float2 g = 0.5 * float2(tgtAt(px + float2(1, 0)) - tgtAt(px - float2(1, 0)),
                            tgtAt(px + float2(0, 1)) - tgtAt(px - float2(0, 1)));
    float r = iw - i0 + dot(g, ub - u);
    float dw = inside(px) / sqrt(r * r + lEps * lEps);
    float2 v = ub - g * (dw * r) / (lAlpha + dw * dot(g, g));
    return float4(lOutUv == 1 ? v / lSize : v, 0, 1);
}

// Media de 12 puntos a lo largo del movimiento, solo donde los dos flujos coinciden.
float4 Blur(float2 pos)
{
    const float2 s = pos / inSize;
    const float2 f = gTgt.SampleLevel(linearClamp, s, 0).xy;
    const float2 err = (f + gRef.SampleLevel(linearClamp, s + f, 0).xy) * flowPx;
    const float trust = exp(-dot(err, err) * 0.15);
    const float2 len = f * flowPx;
    if (dot(len, len) * trust < 0.25) return gIn.Load(int3(pos, 0));
    float3 acc = 0;
    for (int k = 0; k < 12; k++) acc += gIn.SampleLevel(linearClamp, s + f * ((float(k) / 11.0 - 0.5) * blurAmt * trust), 0).rgb;
    return float4(acc / 12.0, 1.0);
}
float4 psMain(float4 position : SV_Position) : SV_Target
{
    switch (stage) {
    case 0: return FLuma(position.xy);
    case 1: return FDown(position.xy);
    case 2: return FPack(position.xy);
    case 3: return FPatch(position.xy);
    case 4: return FDensify(position.xy);
    case 5: return FRefine(position.xy);
    default: return Blur(position.xy);
    }
}
