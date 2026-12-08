struct PIn { float4 clip : SV_POSITION; float2 uv : TEXCOORD0; };
PIn VSMain(uint id : SV_VertexID) {
    PIn o;
    float2 uv = float2(float((id << 1) & 2), float(id & 2));
    o.clip = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.uv = uv;
    return o;
}
cbuffer Comp : register(b0) { float camoOp; float decalOp; float maskOp; float pad0;
                             int camoBlend; int decalBlend; int layerCount; int pad1;
                             float layerOp[8]; };
Texture2D tBase : register(t0);
Texture2D tCamo : register(t1);
Texture2D tDecal : register(t2);
Texture2D tL0 : register(t3);
Texture2D tL1 : register(t4);
Texture2D tL2 : register(t5);
Texture2D tL3 : register(t6);
Texture2D tL4 : register(t7);
Texture2D tL5 : register(t8);
Texture2D tL6 : register(t9);
Texture2D tL7 : register(t10);
Texture2D tMask : register(t11);
SamplerState ss : register(s0);
float3 blend(float3 dst, float3 src, int mode) {
    if (mode == 1) return dst * src;
    if (mode == 2) return min(dst + src, 1.0);
    if (mode == 3) return 1.0 - (1.0 - dst) * (1.0 - src);
    return src;
}
float4 PSMain(PIn i) : SV_TARGET {
    float4 base = tBase.Sample(ss, i.uv);
    float3 rgb = base.rgb;
    float4 camo = tCamo.Sample(ss, i.uv);
    if (camoOp > 0.0 && camo.a > 0.0) rgb = lerp(rgb, blend(rgb, camo.rgb, camoBlend), camoOp);
    float4 dec = tDecal.Sample(ss, i.uv);
    if (decalOp > 0.0 && dec.a > 0.0) rgb = lerp(rgb, blend(rgb, dec.rgb, decalBlend), dec.a * decalOp);
    if (0 < layerCount && layerOp[0] > 0.0) { float4 L0 = tL0.Sample(ss, i.uv);
        if (L0.a > 0.0) rgb = lerp(rgb, L0.rgb, saturate(L0.a * layerOp[0])); }
    if (1 < layerCount && layerOp[1] > 0.0) { float4 L1 = tL1.Sample(ss, i.uv);
        if (L1.a > 0.0) rgb = lerp(rgb, L1.rgb, saturate(L1.a * layerOp[1])); }
    if (2 < layerCount && layerOp[2] > 0.0) { float4 L2 = tL2.Sample(ss, i.uv);
        if (L2.a > 0.0) rgb = lerp(rgb, L2.rgb, saturate(L2.a * layerOp[2])); }
    if (3 < layerCount && layerOp[3] > 0.0) { float4 L3 = tL3.Sample(ss, i.uv);
        if (L3.a > 0.0) rgb = lerp(rgb, L3.rgb, saturate(L3.a * layerOp[3])); }
    if (4 < layerCount && layerOp[4] > 0.0) { float4 L4 = tL4.Sample(ss, i.uv);
        if (L4.a > 0.0) rgb = lerp(rgb, L4.rgb, saturate(L4.a * layerOp[4])); }
    if (5 < layerCount && layerOp[5] > 0.0) { float4 L5 = tL5.Sample(ss, i.uv);
        if (L5.a > 0.0) rgb = lerp(rgb, L5.rgb, saturate(L5.a * layerOp[5])); }
    if (6 < layerCount && layerOp[6] > 0.0) { float4 L6 = tL6.Sample(ss, i.uv);
        if (L6.a > 0.0) rgb = lerp(rgb, L6.rgb, saturate(L6.a * layerOp[6])); }
    if (7 < layerCount && layerOp[7] > 0.0) { float4 L7 = tL7.Sample(ss, i.uv);
        if (L7.a > 0.0) rgb = lerp(rgb, L7.rgb, saturate(L7.a * layerOp[7])); }
    if (layerCount > 1) { float4 dbg = tL1.Sample(ss, i.uv); return float4(layerOp[1], layerOp[0], dbg.a, 1.0); }
    float4 msk = tMask.Sample(ss, i.uv);
    float mask = base.a;
    if (maskOp > 0.0 && msk.a > 0.0) mask = lerp(mask, msk.a, msk.a * maskOp);
    return float4(rgb, saturate(mask));
}
