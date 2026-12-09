#include "ts_paint.h"
#include "../../vendor/stb_image.h"

// ===========================================================================
// Constant buffer shared by every geometry->UV pass (ownership, paint, camo,
// decal). One explicit layout beats per-pass variants: the fields a shader does
// not use are simply ignored. Must match the HLSL declaration order exactly.
// ===========================================================================
struct SceneCB {
    M4  viewProj;                                   //   0
    f32 dScale, dBias, pad0, pad1;                  //  64
    f32 bx, by, bz, brushRadius;                    //  80
    f32 hardness, brushOpacity, unused0, unused1;   //  96
    f32 br0, br1, br2, br3;                         // 112  brush colour
    M4  decalInv;                                   // 128
    f32 decalW, decalH, slabDepth, decalOpacity;    // 192
    f32 camoScale, camoSeed, camoFeather, pad3;     // 208
    f32 c0r, c0g, c0b, c0a;                         // 224
    f32 c1r, c1g, c1b, c1a;                         // 240
    f32 c2r, c2g, c2b, c2a;                         // 256
    f32 cov1, cov2, cov3, pad4;                     // 272
};                                                  // 288 bytes

struct CompositeCB {
    f32 camoOpacity, decalOpacity, paintOpacity, maskOpacity;
    i32 camoBlend, decalBlend, paintBlend, pad1;
};

// NOTE: brushRadius is the .w of brushCenter. Declaring it again as its own float would
// shift every following field by 4 bytes and the PS would read opacity=0 -- a bug that
// made strokes silently write nothing (caught by the selftest).
// Brush parameters live in their OWN constant buffer at b1, declared only by the paint
// shader. Sharing one big cbuffer across passes looked economical but let a field
// misalignment silently discard every fragment (the distance test read brushCenter as
// garbage, so `d > radius` was always true). Per-pass buffers make that class of bug
// impossible: a shader can only read what it declares.
struct BrushCB {
    f32 cx, cy, cz, radius;
    f32 hardness, opacity, maskMode, pad0;
    f32 col0, col1, col2, col3;
};

#define VS_UV_COMMON \
"cbuffer Scene : register(b0) {\n" \
"    float4x4 viewProj;\n" \
"    float dScale; float dBias; float2 pad0;\n" \
"    float4 brushCenter; float hardness; float brushOpacity; float2 unusedB;\n" \
"    float4 brushCol;\n" \
"    float4x4 decalInv;\n" \
"    float decalW; float decalH; float slabDepth; float decalOpacity;\n" \
"    float camoScale; float camoSeed; float camoFeather; float pad3;\n" \
"    float4 camoC0; float4 camoC1; float4 camoC2; float4 camoCov;\n" \
"};\n" \
"struct VIn { float3 pos : POSITION; float2 uv : TEXCOORD0; float id : TEXCOORD1; };\n" \
"struct PIn { float4 clip : SV_POSITION; float3 pos : TEXCOORD0; float2 uv : TEXCOORD1; float id : TEXCOORD2; };\n" \
"PIn VSMain(VIn i) {\n" \
"    PIn o;\n" \
"    float4 c = mul(float4(i.pos, 1.0), viewProj);\n" \
"    // xy comes from UV so the rasterizer writes into the atlas; the Y flip makes v=0\n" \
"    // row 0, matching DDS/TGA. It also inverts winding, which is why every paint pass\n" \
"    // runs with culling OFF (M0: culling would drop 87.5% of the atlas).\n" \
"    float2 nd = float2(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0);\n" \
"    // Depth: remapped into [0,1] (raw NDC gets depth-clipped away) and biased by prim\n" \
"    // id so two fragments at exactly equal depth never tie on submission order.\n" \
"    float zn = (c.z / c.w) * dScale + dBias + i.id * 0.00001;\n" \
"    o.clip = float4(nd * c.w, zn * c.w, c.w);\n" \
"    o.pos = i.pos; o.uv = i.uv; o.id = i.id;\n" \
"    return o;\n" \
"}\n"

static const char* SH_OWNERSHIP = VS_UV_COMMON
"float4 PSMain(PIn i) : SV_TARGET { return float4(0,0,0,0); }\n";

// Brush falloff is a world-space sphere: texel density varies wildly across an atlas,
// so a screen- or UV-space stamp would paint at inconsistent sizes on different parts.
static const char* SH_PAINT = VS_UV_COMMON
"cbuffer Brush : register(b1) { float4 bc; float4 bp; float4 bcol; };\n" \
"float4 PSMain(PIn i) : SV_TARGET {\n" \
"    float d = distance(i.pos, bc.xyz);\n" \
"    if (d > bc.w) discard;\n" \
"    float t = saturate(d / max(bc.w, 1e-6));\n" \
"    float fall = 1.0 - smoothstep(max(bp.x, 0.01) * 0.9, 1.0, t);\n" \
"    float a = fall * bp.y;\n" \
"    if (a <= 0.0001) discard;\n" \
"    if (bp.z > 0.5) return float4(0, 0, 0, a);   // mask stroke: alpha only\n" \
"    return float4(bcol.rgb, a);\n" \
"}\n";

static const char* SH_CAMO = VS_UV_COMMON
"float hash13(float3 p) {\n" \
"    p = frac(p * 0.1031); p += dot(p, p.yzx + 33.33);\n" \
"    return frac((p.x + p.y) * p.z);\n" \
"}\n" \
"float vnoise(float3 p) {\n" \
"    float3 i = floor(p), f = frac(p);\n" \
"    f = f * f * (3.0 - 2.0 * f);\n" \
"    float a = lerp(hash13(i + float3(0,0,0)), hash13(i + float3(1,0,0)), f.x);\n" \
"    float b = lerp(hash13(i + float3(0,1,0)), hash13(i + float3(1,1,0)), f.x);\n" \
"    float c = lerp(hash13(i + float3(0,0,1)), hash13(i + float3(1,0,1)), f.x);\n" \
"    float d = lerp(hash13(i + float3(0,1,1)), hash13(i + float3(1,1,1)), f.x);\n" \
"    return lerp(lerp(a, b, f.y), lerp(c, d, f.y), f.z);\n" \
"}\n" \
"float4 PSMain(PIn i) : SV_TARGET {\n" \
"    float3 p = i.pos / max(camoScale, 1e-4) + camoSeed;\n" \
"    float n = vnoise(p) * 0.65 + vnoise(p * 2.13 + 7.7) * 0.35;\n" \
"    float3 col = camoC0.rgb;\n" \
"    if (n > camoCov.y) col = camoC1.rgb;\n" \
"    if (n > camoCov.z) col = camoC2.rgb;\n" \
"    // Feather the boundaries so hard-edged camo does not staircase at lower mips.\n" \
"    float e = saturate(abs(n - camoCov.y) / max(camoFeather, 0.001));\n" \
"    col = lerp(camoC0.rgb, col, e);\n" \
"    return float4(col, 1.0);\n" \
"}\n";

static const char* SH_DECAL = VS_UV_COMMON
"Texture2D shapeTex : register(t0);\n" \
"SamplerState ss : register(s0);\n" \
"float4 PSMain(PIn i) : SV_TARGET {\n" \
"    float4 l = mul(float4(i.pos, 1.0), decalInv);\n" \
"    // l.z is the stamp-plane NORMAL axis (thickness); l.x/l.y are the in-plane axes\n" \
"    // that address the tip image. (They were swapped once: the slab tested |l.y| and\n" \
"    // puv.v read l.z, so a flat surface sampled one row of the tip -- the \"decal\n" \
"    // stretches into a streak\" report. Axis order is a silent-failure class.)\n" \
"    if (abs(l.z) > slabDepth) discard;\n" \
"    // Reject surface tilted far from the stamp plane: planar projection stretches by\n" \
"    // 1/cos(theta) there, which is what smeared decals around curved edges. brushCenter\n" \
"    // carries the stamp normal (the paint pass reads it from its own b1 cbuffer).\n" \
"    float3 fn = normalize(cross(ddx(i.pos), ddy(i.pos)));\n" \
"    if (abs(dot(fn, brushCenter.xyz)) < 0.5) discard;\n" \
"    float2 puv = float2(l.x / decalW + 0.5, 0.5 - l.y / decalH);\n" \
"    if (any(puv < float2(0,0)) || any(puv > float2(1,1))) discard;\n" \
"    float4 s = shapeTex.SampleLevel(ss, puv, unusedB.x);\n" \
"    float a = s.a * decalOpacity;\n" \
"    if (a <= 0.002) discard;\n" \
"    return float4(s.rgb, a);\n" \
"}\n";

// Composite: base -> camo -> decal -> paint layers (bottom-up, straight-alpha over)
// -> mask rebuild. In War Thunder the alpha channel IS the camouflage mask (white covers
// the scalable camo, black lets it through); the mask layer writes that channel directly.
// Layers fold like Photoshop's normal-mode stack: each contributes L.a*layerOp of its
// colour over what is below. Hidden layers arrive with layerOp 0 and are not sampled.
// NOTE: the per-layer opacities are eight SCALARS, not a float[] -- d3dcompiler gave the
// array vec4-strided slots (measured: layerOp[1] read byte 48, i.e. the CPU's [4]), so
// every layer above the first folded with opacity 0 and silently vanished.
#define TS_COMP_LAYER(N) \
"    if (" #N " < layerCount && lop" #N " > 0.0) { float4 L" #N " = tL" #N ".Sample(ss, i.uv);\n" \
"        if (L" #N ".a > 0.0) rgb = lerp(rgb, L" #N ".rgb, saturate(L" #N ".a * lop" #N ")); }\n"
static const char* SH_COMPOSITE =
"struct PIn { float4 clip : SV_POSITION; float2 uv : TEXCOORD0; };\n" \
"PIn VSMain(uint id : SV_VertexID) {\n" \
"    PIn o;\n" \
"    float2 uv = float2(float((id << 1) & 2), float(id & 2));\n" \
"    o.clip = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);\n" \
"    o.uv = uv;\n" \
"    return o;\n" \
"}\n" \
"cbuffer Comp : register(b0) { float camoOp; float padA; float maskOp; float pad0;\n" \
"                             int camoBlend; int padB; int layerCount; int pad1;\n" \
"                             float lop0; float lop1; float lop2; float lop3;\n" \
"                             float lop4; float lop5; float lop6; float lop7; };\n" \
"Texture2D tBase : register(t0);\n" \
"Texture2D tCamo : register(t1);\n" \
"Texture2D tL0 : register(t2);\n" \
"Texture2D tL1 : register(t3);\n" \
"Texture2D tL2 : register(t4);\n" \
"Texture2D tL3 : register(t5);\n" \
"Texture2D tL4 : register(t6);\n" \
"Texture2D tL5 : register(t7);\n" \
"Texture2D tL6 : register(t8);\n" \
"Texture2D tL7 : register(t9);\n" \
"Texture2D tMask : register(t10);\n" \
"SamplerState ss : register(s0);\n" \
"float3 blend(float3 dst, float3 src, int mode) {\n" \
"    if (mode == 1) return dst * src;\n" \
"    if (mode == 2) return min(dst + src, 1.0);\n" \
"    if (mode == 3) return 1.0 - (1.0 - dst) * (1.0 - src);\n" \
"    return src;\n" \
"}\n" \
"float4 PSMain(PIn i) : SV_TARGET {\n" \
"    float4 base = tBase.Sample(ss, i.uv);\n" \
"    float3 rgb = base.rgb;\n" \
"    float4 camo = tCamo.Sample(ss, i.uv);\n" \
"    if (camoOp > 0.0 && camo.a > 0.0) rgb = lerp(rgb, blend(rgb, camo.rgb, camoBlend), camoOp);\n" \
TS_COMP_LAYER(0)
TS_COMP_LAYER(1)
TS_COMP_LAYER(2)
TS_COMP_LAYER(3)
TS_COMP_LAYER(4)
TS_COMP_LAYER(5)
TS_COMP_LAYER(6)
TS_COMP_LAYER(7)
"    float4 msk = tMask.Sample(ss, i.uv);\n" \
"    float mask = base.a;\n" \
"    if (maskOp > 0.0 && msk.a > 0.0) mask = lerp(mask, msk.a, msk.a * maskOp);\n" \
"    return float4(rgb, saturate(mask));\n" \
"}\n";

// ---------------------------------------------------------------------------

struct PV { f32 p[3]; f32 uv[2]; f32 id; };   // 24 bytes

static const D3D11_INPUT_ELEMENT_DESC PVL[] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT,       0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
};

static const char* g_shapeNames[] = { "circle", "ring", "square", "chevron", "cross", "triangle", "star", "bar" };

const char* painter_shape_name(int shape) {
    if (shape < 0 || shape >= (int)(sizeof(g_shapeNames) / sizeof(g_shapeNames[0]))) return "imported";
    return g_shapeNames[shape];
}

// Built-in marks generated on the CPU, so the tool ships usable decals without
// bundling artwork from anywhere. Alpha carries the shape.
static void make_shape_tex(int shape, u8* px, u32 S) {
    for (u32 y = 0; y < S; y++) {
        for (u32 x = 0; x < S; x++) {
            f32 u = (x + 0.5f) / S, v = (y + 0.5f) / S;
            f32 dx = u - 0.5f, dy = v - 0.5f;
            f32 r = sqrtf(dx * dx + dy * dy);
            f32 a = 0.0f;
            switch (shape) {
                case 0: a = r < 0.46f ? 1.0f : 0.0f; break;
                case 1: a = (r > 0.34f && r < 0.46f) ? 1.0f : 0.0f; break;
                case 2: a = (fabsf(dx) < 0.42f && fabsf(dy) < 0.42f) ? 1.0f : 0.0f; break;
                case 3: a = (fabsf(dx) + dy > 0.10f && fabsf(dx) + dy < 0.34f) ? 1.0f : 0.0f; break;
                case 4: a = ((fabsf(dx) < 0.10f && fabsf(dy) < 0.42f) ||
                             (fabsf(dy) < 0.10f && fabsf(dx) < 0.42f)) ? 1.0f : 0.0f; break;
                case 5: a = (dy > -0.42f && dy < 0.42f && fabsf(dx) < (0.42f - (dy + 0.42f) * 0.5f)) ? 1.0f : 0.0f; break;
                case 6: { f32 ang = atan2f(dy, dx); a = r < (0.30f + 0.16f * cosf(5.0f * ang)) ? 1.0f : 0.0f; } break;
                case 7: a = (fabsf(dy) < 0.12f) ? 1.0f : 0.0f; break;
            }
            u8* o = px + ((size_t)y * S + x) * 4;
            o[0] = o[1] = o[2] = 255;
            o[3] = (u8)(a * 255.0f);
        }
    }
}

// ---------------------------------------------------------------------------

bool painter_init(Painter* p, Gfx* g, MeshDB* m) {
    ZeroMemory(p, sizeof(*p));
    p->gfx = g; p->mesh = m;
    arena_init(&p->scratch, 384u << 20);
    p->activeTarget = -1;
    p->brush.radius = 0.25f;
    p->brush.hardness = 0.6f;
    p->brush.opacity = 0.85f;
    p->brush.color[0] = 0.75f; p->brush.color[1] = 0.12f; p->brush.color[2] = 0.10f; p->brush.color[3] = 1.0f;
    p->brush.mode = TS_BRUSH_COLOUR;
    p->brush.decalShape = 0;
    p->brush.decalSlot = -1;
    p->decalResK = 1;

    p->shOwnership = shader_compile(g, SH_OWNERSHIP, "VSMain", "PSMain", PVL, 3);
    p->shPaint     = shader_compile(g, SH_PAINT,     "VSMain", "PSMain", PVL, 3);
    p->shCamo      = shader_compile(g, SH_CAMO,      "VSMain", "PSMain", PVL, 3);
    p->shDecal     = shader_compile(g, SH_DECAL,     "VSMain", "PSMain", PVL, 3);
    p->shComposite = shader_compile(g, SH_COMPOSITE, "VSMain", "PSMain", 0, 0);
    if (!p->shOwnership.ps || !p->shPaint.ps || !p->shCamo.ps || !p->shDecal.ps || !p->shComposite.ps) {
        ts_log(TS_LOG_ERROR, "paint shaders failed to compile");
        return false;
    }

    for (int s = 0; s < 8; s++) {
        u8* px = (u8*)malloc(256 * 256 * 4);
        make_shape_tex(s, px, 256);
        if (tex_create_rgba8_mipped_cpu(g, &p->shapeTex[s], 256, 256, px, 256 * 4)) {
            p->shapeCount = s + 1;
            p->shapePx[s] = px;   // CPU rasteriser reads the tip directly
        } else {
            free(px);
        }
    }

    SceneCB s; ZeroMemory(&s, sizeof(s));
    p->cbScene = cbuf_create(g, &s, sizeof(s));
    struct { f32 a[12]; } b; ZeroMemory(&b, sizeof(b));
    p->cbBrush = cbuf_create(g, &b, sizeof(b));
    if (!p->cbScene.buf || !p->cbBrush.buf) return false;
    ts_log(TS_LOG_INFO, "painter ready (%u decal shapes)", p->shapeCount);
    return true;
}

void painter_destroy(Painter* p) {
    Gfx* g = p->gfx;
    for (u32 i = 0; i < p->tpCount; i++) {
        TargetPaint& t = p->tp[i];
        tex_destroy(g, &t.base);
        for (u32 L = 0; L < TS_MAX_LAYERS; L++) tex_destroy(g, &t.layer[L]);
        tex_destroy(g, &t.paintMask);
        tex_destroy(g, &t.camo); tex_destroy(g, &t.composite);
        depth_destroy(g, &t.depth);
        buf_destroy(g, &t.vb); buf_destroy(g, &t.ib);
    }
    for (u32 i = 0; i < p->shapeCount; i++) { tex_destroy(g, &p->shapeTex[i]); free(p->shapePx[i]); }
    for (u32 i = 0; i < p->customCount; i++) { tex_destroy(g, &p->customTex[i]); free(p->customPx[i]); }
    for (u32 i = 0; i < p->undoCount; i++) free(p->undo[i].prev);
    for (u32 i = 0; i < p->redoCount; i++) free(p->redo[i].prev);
    shader_destroy(g, &p->shOwnership); shader_destroy(g, &p->shPaint);
    shader_destroy(g, &p->shCamo); shader_destroy(g, &p->shDecal); shader_destroy(g, &p->shComposite);
    cbuf_destroy(g, &p->cbScene);
    cbuf_destroy(g, &p->cbBrush);
    bvh_free(&p->bvh);
    arena_free(&p->scratch);
    ZeroMemory(p, sizeof(*p));
}

// ---------------------------------------------------------------------------

bool painter_build_picking(Painter* p) {
    MeshDB* m = p->mesh;
    p->triCount = m->triTotal;
    p->tris = (Tri*)arena_push(&p->scratch, sizeof(Tri) * (m->triTotal ? m->triTotal : 1));
    if (!p->tris) return false;
    for (u32 t = 0; t < m->targetCount; t++) {
        TargetInfo* ti = &m->targets[t];
        for (u32 i = 0; i < ti->triCount; i++) {
            const Corner* c = m->corners + ti->cornerStart + i * 3;
            Tri& tr = p->tris[ti->triStart + i];
            tr.a = c[0].pos; tr.b = c[1].pos; tr.c = c[2].pos;
            tr.uva = c[0].uv; tr.uvb = c[1].uv; tr.uvc = c[2].uv;
            tr.prim = c[0].prim;
            tr.target = (i32)t;
        }
    }
    if (!bvh_build(&p->bvh, p->tris, p->triCount, 8)) return false;

    for (u32 t = 0; t < m->targetCount; t++) {
        TargetInfo* ti = &m->targets[t];
        if (ti->triCount == 0) continue;
        TargetPaint& tp = p->tp[p->tpCount];
        ZeroMemory(&tp, sizeof(tp));
        tp.target = t;
        tp.w = ti->res; tp.h = ti->h;

        int iw = 0, ih = 0, ic = 0;
        stbi_uc* px = ti->imgMem ? stbi_load_from_memory(ti->imgMem, (int)ti->imgSize, &iw, &ih, &ic, 4) : 0;
        if (!px) { ts_log(TS_LOG_WARN, "target %u: no diffuse image, skipped", t); continue; }
        bool ok = tex_create_rgba8(p->gfx, &tp.base, tp.w, tp.h, false, false, false, px, (u32)iw * 4);
        stbi_image_free(px);
        if (!ok) continue;

        tp.dw = ts_min(tp.w * p->decalResK, 4096u);
        tp.dh = ts_min(tp.h * p->decalResK, 4096u);
        ok = ok && tex_create_rgba8(p->gfx, &tp.layer[0],   tp.dw, tp.dh, false, true, false, 0, 0);
        tp.layerCount = 1;
        tp.activeLayer = 0;
        for (u32 L = 0; L < TS_MAX_LAYERS; L++) { tp.layerOpacity[L] = 1.0f; tp.layerVisible[L] = true; }
        ok = ok && tex_create_rgba8(p->gfx, &tp.paintMask, tp.w, tp.h, false, true, false, 0, 0);
        ok = ok && tex_create_rgba8(p->gfx, &tp.camo,      tp.w, tp.h, false, true, false, 0, 0);
        ok = ok && tex_create_rgba8(p->gfx, &tp.composite, tp.dw, tp.dh, false, true, true, 0, 0);
        ok = ok && depth_create(p->gfx, &tp.depth, tp.dw, tp.dh);
        if (!ok) { ts_log(TS_LOG_ERROR, "target %u: texture set failed", t); continue; }
        tp.dirty = false;

        u32 nC = ti->triCount * 3;
        PV* verts = (PV*)arena_push(&p->scratch, sizeof(PV) * nC);
        u32* idx = (u32*)arena_push(&p->scratch, sizeof(u32) * nC);
        if (!verts || !idx) continue;
        for (u32 i = 0; i < nC; i++) {
            const Corner& c = m->corners[ti->cornerStart + i];
            verts[i].p[0] = c.pos.x; verts[i].p[1] = c.pos.y; verts[i].p[2] = c.pos.z;
            verts[i].uv[0] = c.uv.x; verts[i].uv[1] = c.uv.y;
            verts[i].id = (f32)(c.prim + 1);
            idx[i] = i;
        }
        tp.vb = buf_create(p->gfx, verts, sizeof(PV) * nC, sizeof(PV), nC, false);
        tp.ib = buf_create(p->gfx, idx, sizeof(u32) * nC, sizeof(u32), nC, true);
        tp.nCorners = nC;
        tp.ready = tp.vb.buf && tp.ib.buf && tp.composite.rtv && tp.composite.srv;
        if (!tp.ready) { ts_log(TS_LOG_ERROR, "target %u: GPU resources incomplete", t); continue; }

        // Untouched skin must export byte-identical. At K=1 the composite is an exact
        // copy of base; at K>1 an untouched target's readback goes straight to base
        // (see painter_readback), so no upscale ever reaches the exported bytes.
        if (tp.dw == tp.w) p->gfx->ctx->CopyResource(tp.composite.tex, tp.base.tex);
        else painter_composite(p, t);

        if (p->activeTarget < 0) p->activeTarget = (i32)p->tpCount;
        CamoParams& cp = p->camo[t];
        ZeroMemory(&cp, sizeof(cp));
        cp.visible = false; cp.opacity = 1.0f; cp.scale = 1.5f; cp.feather = 0.25f; cp.seed = 0.0f;
        cp.colorCount = 3;
        cp.color[0][0] = 0.31f; cp.color[0][1] = 0.36f; cp.color[0][2] = 0.22f; cp.color[0][3] = 1.0f;
        cp.color[1][0] = 0.55f; cp.color[1][1] = 0.45f; cp.color[1][2] = 0.20f; cp.color[1][3] = 1.0f;
        cp.color[2][0] = 0.16f; cp.color[2][1] = 0.18f; cp.color[2][2] = 0.13f; cp.color[2][3] = 1.0f;
        cp.coverage[0] = 0.45f; cp.coverage[1] = 0.62f; cp.coverage[2] = 0.80f;

        ts_log(TS_LOG_INFO, "paint target %u ready: %ux%u, %u tris", t, tp.w, tp.h, ti->triCount);
        p->tpCount++;
    }
    return p->tpCount > 0;
}

static TargetPaint* target_of(Painter* p, u32 t) {
    for (u32 i = 0; i < p->tpCount; i++) if (p->tp[i].target == t) return &p->tp[i];
    return 0;
}

static TargetPaint* active_target(Painter* p) {
    if (p->activeTarget < 0 || (u32)p->activeTarget >= p->tpCount) return 0;
    return &p->tp[p->activeTarget];
}

bool painter_pick(Painter* p, Ray r, Hit* out) {
    if (!bvh_raycast(&p->bvh, r, 1e30f, true, out)) return false;
    return out->target >= 0;
}

// ---------------------------------------------------------------------------
// Pass driver
// ---------------------------------------------------------------------------

static bool m4_same(const M4& a, const M4& b) { return memcmp(&a, &b, sizeof(M4)) == 0; }

static void fill_scene(Painter* p, TargetPaint& tp, const M4& viewProj, SceneCB* s) {
    ZeroMemory(s, sizeof(*s));
    s->viewProj = viewProj;
    // The depth-range scan walks every corner of the target: once per frame per stamp it
    // was a serious CPU cost. The result is a pure function of viewProj, so cache it
    // across stamps of the same stroke (the camera cannot orbit while painting).
    if (tp.sceneValid && m4_same(tp.sceneVP, viewProj)) {
        s->dScale = tp.dScale;
        s->dBias = tp.dBias;
        return;
    }
    // Fit this target's depth into the middle of [0,1]. Left raw, M0 measured coverage
    // collapsing from 77% to 31% because the hardware depth-clips whole fragments.
    f32 z0 = 1e30f, z1 = -1e30f;
    const TargetInfo* ti = &p->mesh->targets[tp.target];
    const Corner* corners = p->mesh->corners + ti->cornerStart;
    for (u32 i = 0; i < tp.nCorners; i += 3) {
        Vec4 c = m4xform(viewProj, corners[i].pos.x, corners[i].pos.y, corners[i].pos.z, 1.0f);
        if (c.w <= 0.0f) continue;
        f32 nd = c.z / c.w;
        if (nd < z0) z0 = nd;
        if (nd > z1) z1 = nd;
    }
    if (!(z1 > z0) || z1 - z0 < 1e-6f) { z0 = 0.0f; z1 = 1.0f; }
    s->dScale = 0.9f / (z1 - z0);
    s->dBias = 0.05f - z0 * s->dScale;
    tp.sceneVP = viewProj;
    tp.dScale = s->dScale;
    tp.dBias = s->dBias;
    tp.sceneValid = true;
}

// Establish the ownership map (nearest fragment per texel, colour writes off) for the
// whole atlas, once per (camera, layer kind). Callers upload cbScene themselves -- the
// same upload feeds both this and the layer pass that follows.
//
// Why it used to run per stamp, and why that was wrong twice over: the old code set the
// scissor AFTER this draw, so stamps 2..N owned only the previous stamp's rect, and the
// fresh-clear left everything else at depth 1.0 -- LESS_EQUAL then let far-side geometry
// paint through shared UVs exactly where strokes looked patchy.
static void ensure_ownership(Painter* p, TargetPaint& tp, const M4& viewProj, u32 kind) {
    if (tp.ownValid && tp.ownKind == kind && m4_same(tp.ownVP, viewProj)) return;
    Gfx* g = p->gfx;
    // Only depth matters here; paint is bound for kind 0, decal for kind 1 so the RT and
    // the dw x dh depth stencil always overlap the viewport.
    Texture* probe = kind ? &tp.layer[0] : &tp.paintMask;
    g->ctx->OMSetRenderTargets(1, &probe->rtv, tp.depth.dsv);
    g->ctx->ClearDepthStencilView(tp.depth.dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    D3D11_VIEWPORT vp; ZeroMemory(&vp, sizeof(vp));
    vp.Width = (f32)(kind ? tp.dw : tp.w);
    vp.Height = (f32)(kind ? tp.dh : tp.h);
    vp.MaxDepth = 1.0f;
    g->ctx->RSSetViewports(1, &vp);
    D3D11_RECT full;
    full.left = 0; full.top = 0; full.right = (LONG)vp.Width; full.bottom = (LONG)vp.Height;
    g->ctx->RSSetScissorRects(1, &full);
    PassState ps; ZeroMemory(&ps, sizeof(ps));
    ps.rs = g->rsNoCullScissor;
    ps.bs = g->blendNoWrite;
    ps.ds = g->dsTestLess;
    ps.vsConst = &p->cbScene;
    ps.psConst = &p->cbScene;
    gfx_draw(g, &p->shOwnership, &tp.vb, &tp.ib, &ps);
    tp.ownValid = true;
    tp.ownKind = kind;
    tp.ownVP = viewProj;
}

// One scissored layer draw against the cached ownership depth. Deliberately does NOT
// clear depth (the map must survive the whole stroke) and does NOT flush: a stroke is a
// sequence of these, the flush belongs at the batch boundary. The paint/decal passes
// write depth with LESS_EQUAL, but every fragment that passes wrote the very value it
// tested (same VS, same vertex), so the map is content-invariant across stamps.
static void layer_pass(Painter* p, TargetPaint& tp, Texture* rt, const Shader* sh,
                       ID3D11ShaderResourceView* srv, ID3D11BlendState* bs,
                       ID3D11SamplerState* samp, bool clearRt, u32 kind,
                       i32 x0, i32 y0, i32 x1, i32 y1) {
    Gfx* g = p->gfx;
    g->ctx->OMSetRenderTargets(1, &rt->rtv, tp.depth.dsv);
    if (clearRt) {
        const float zero[4] = { 0, 0, 0, 0 };
        g->ctx->ClearRenderTargetView(rt->rtv, zero);
    }
    D3D11_VIEWPORT vp; ZeroMemory(&vp, sizeof(vp));
    vp.Width = (f32)(kind ? tp.dw : tp.w);
    vp.Height = (f32)(kind ? tp.dh : tp.h);
    vp.MaxDepth = 1.0f;
    g->ctx->RSSetViewports(1, &vp);
    D3D11_RECT r;
    if (x1 > x0 && y1 > y0) {
        r.left = ts_max(x0, 0); r.top = ts_max(y0, 0);
        r.right = ts_min(x1, (i32)vp.Width); r.bottom = ts_min(y1, (i32)vp.Height);
    } else {
        r.left = 0; r.top = 0; r.right = (LONG)vp.Width; r.bottom = (LONG)vp.Height;
    }
    g->ctx->RSSetScissorRects(1, &r);
    PassState ps; ZeroMemory(&ps, sizeof(ps));
    ps.rs = g->rsNoCullScissor;
    ps.bs = bs;
    ps.ds = g->dsTestLessEq;
    ps.vsConst = &p->cbScene;
    // The camo and decal pixel shaders READ Scene fields (camoScale, decalInv,
    // slabDepth...) at PS b0. Binding cbScene at VS b0 only left the PS reading an
    // unbound slot = zeros: decals discarded every fragment (slabDepth 0) and camo
    // flattened to black (bug #17). Same disease as the composite cbuffer, new pass.
    ps.psConst = &p->cbScene;
    ps.psConst1 = &p->cbBrush;    // only the paint shader declares b1; others ignore it
    ps.srv = srv;
    ps.samp = samp ? samp : g->samplerPoint;
    gfx_draw(g, sh, &tp.vb, &tp.ib, &ps);
}

// Release the layer RTVs so the next painter_composite can sample them as SRVs without
// a same-resource RT-as-SRV binding hazard.
static void unbind_layers(Painter* p) {
    ID3D11RenderTargetView* none = 0;
    p->gfx->ctx->OMSetRenderTargets(1, &none, 0);
}

// ---------------------------------------------------------------------------
// Strokes
// ---------------------------------------------------------------------------

// How many texels a world-space brush covers, estimated from the triangle under the
// cursor. Density varies by an order of magnitude across a real atlas (a fuselage panel
// versus a rivet strip), so a fixed radius-in-texels would paint enormous blobs on
// sparse parts and nothing on dense ones.
static f32 texels_per_world_unit(const Tri& t, u32 w, u32 h) {
    f32 worldArea = 0.5f * v3len(v3cross(v3sub(t.b, t.a), v3sub(t.c, t.a)));
    Vec2 e1 = { t.uvb.x - t.uva.x, t.uvb.y - t.uva.y };
    Vec2 e2 = { t.uvc.x - t.uva.x, t.uvc.y - t.uva.y };
    f32 uvArea = 0.5f * fabsf(e1.x * e2.y - e1.y * e2.x);
    f32 texelArea = uvArea * (f32)w * (f32)h;
    if (worldArea < 1e-9f || texelArea < 1e-6f) return 8.0f;   // sane fallback
    return sqrtf(texelArea / worldArea);
}

// The brush sphere's footprint in UV space is an ELLIPSE whenever the hit triangle's
// island is anisotropic (wing strips: dense chordwise, sparse spanwise). The old square
// rect from the mean texel density clipped that ellipse, and the visible decal became a
// straight-edged parallelogram -- the "decal stretches badly on the wing" report. Derive
// the rect from the triangle's world->UV Jacobian instead: map two orthonormal in-plane
// axes into UV and take the componentwise radius extent.
static void uv_rect_of(const Tri& hitTri, Vec2 c, f32 radius, u32 lw, u32 lh,
                       i32* x0, i32* y0, i32* x1, i32* y1) {
    f32 rTexelsU = 0.0f, rTexelsV = 0.0f;
    Vec3 e1 = v3sub(hitTri.b, hitTri.a), e2 = v3sub(hitTri.c, hitTri.a);
    Vec2 f1 = { hitTri.uvb.x - hitTri.uva.x, hitTri.uvb.y - hitTri.uva.y };
    Vec2 f2 = { hitTri.uvc.x - hitTri.uva.x, hitTri.uvc.y - hitTri.uva.y };
    f32 d00 = v3dot(e1, e1), d01 = v3dot(e1, e2), d11 = v3dot(e2, e2);
    f32 den = d00 * d11 - d01 * d01;
    if (fabsf(den) > 1e-12f) {
        Vec3 u1 = e1; f32 l1 = v3len(u1);
        if (l1 > 1e-9f) { u1.x /= l1; u1.y /= l1; u1.z /= l1; }
        f32 kk = v3dot(e2, u1);
        Vec3 u2 = v3sub(e2, v3(u1.x * kk, u1.y * kk, u1.z * kk)); f32 l2 = v3len(u2);
        if (l2 > 1e-9f) { u2.x /= l2; u2.y /= l2; u2.z /= l2; }
        f32 au = 0.0f, av = 0.0f;
        const Vec3* ax[2] = { &u1, &u2 };
        for (int k = 0; k < 2; k++) {
            f32 b0 = v3dot(*ax[k], e1), b1 = v3dot(*ax[k], e2);
            f32 s = (d11 * b0 - d01 * b1) / den;
            f32 t = (d00 * b1 - d01 * b0) / den;
            au += fabsf(f1.x * s + f2.x * t);
            av += fabsf(f1.y * s + f2.y * t);
        }
        rTexelsU = radius * au * (f32)lw;
        rTexelsV = radius * av * (f32)lh;
    }
    if (!(rTexelsU > 1.0f) || !(rTexelsV > 1.0f)) {   // degenerate triangle: sane fallback
        f32 d = texels_per_world_unit(hitTri, lw, lh);
        rTexelsU = rTexelsV = radius * d;
    }
    rTexelsU = rTexelsU * 1.2f + 4.0f;   // margin: interpolation between hit triangles
    rTexelsV = rTexelsV * 1.2f + 4.0f;
    *x0 = (i32)floorf(c.x * (f32)lw - rTexelsU);
    *y0 = (i32)floorf(c.y * (f32)lh - rTexelsV);
    *x1 = (i32)ceilf(c.x * (f32)lw + rTexelsU);
    *y1 = (i32)ceilf(c.y * (f32)lh + rTexelsV);
}

// Undo depth. Each entry is a full snapshot of the layer a stroke touches: at 2048^2
// that is 16.8MB, so 8 entries is ~134MB -- deliberate, because per-rect snapshots need
// the stroke's final bbox, which does not exist until the stroke ends. Bumping this is
// a memory trade, not a correctness one.
#define TS_UNDO_DEPTH 8

bool painter_stroke_begin(Painter* p, const Hit& h) {
    TargetPaint* tp = target_of(p, (u32)h.target);
    if (!tp) return false;
    p->activeTarget = (i32)(tp - p->tp);

    i32 li = (tp->activeLayer >= 0 && (u32)tp->activeLayer < tp->layerCount) ? tp->activeLayer : 0;
    Texture& layer = (p->brush.mode == TS_BRUSH_MASK) ? tp->paintMask : tp->layer[li];
    // Mask snapshots are atlas-sized; colour/decal layers live at dw x dh.
    u32 lw = (p->brush.mode == TS_BRUSH_MASK) ? tp->w : tp->dw;
    u32 lh = (p->brush.mode == TS_BRUSH_MASK) ? tp->h : tp->dh;
    size_t bytes = (size_t)lw * lh * 4;
    u8* prev = (u8*)malloc(bytes);
    if (!prev) return false;
    if (!tex_readback_rgba8(p->gfx, &layer, prev)) { free(prev); return false; }

    // Drop the oldest entry when full.
    if (p->undoCount == TS_UNDO_DEPTH) {
        free(p->undo[0].prev);
        memmove(&p->undo[0], &p->undo[1], sizeof(UndoEntry) * (TS_UNDO_DEPTH - 1));
        p->undoCount--;
    }
    UndoEntry& e = p->undo[p->undoCount++];
    ZeroMemory(&e, sizeof(e));
    e.target = tp->target;
    e.x = 0; e.y = 0; e.w = lw; e.h = lh;
    e.prev = prev;
    e.kind = (u32)p->brush.mode | ((u32)li << 8);   // 0 colour, 1 mask, 2 decal + layer slot;
                                                    // undo restores exactly that texture

    p->strokeOpen = true;
    p->liveDirtyMask = 0;
    p->lastWorld = h.world;
    p->lastU = h.uv.x; p->lastV = h.uv.y;
    p->lastTri = h.tri;
    return true;
}

// Scissor rect for one stamp = UNION of the UV-space footprints of every triangle the
// brush sphere can touch (bvh_sphere_query), not just the hit triangle's local density
// box. The wing is several prims (panel/flap/aileron) whose UV mappings disagree: a rect
// derived from the hit triangle alone clipped the neighbouring prims' share of the same
// world-space circle, and the decal came out cut into a stretched quad -- the "stretch
// only on the wing" report. Fragments outside the sphere still discard in the PS, so a
// generous union costs fill rate, not correctness.
static void stamp_rect(Painter* p, const TargetPaint& tp, Vec3 world, f32 radius,
                       u32 triIdx, Vec2 cuv, u32 lw, u32 lh, i32* x0, i32* y0, i32* x1, i32* y1) {
    u32 idx[1024];
    bool overflow = false;
    u32 n = bvh_sphere_query(&p->bvh, world, radius, idx, 1024, &overflow);
    f32 u0 = 1e30f, v0 = 1e30f, u1 = -1e30f, v1 = -1e30f;
    if (overflow) {
        // Cap exceeded (dense regions): enumerate the target's triangles with a
        // world-bbox reject instead -- dropping them silently clips the stroke
        // wherever prims disagree on UV mapping (the wing case).
        const TargetInfo* ti = &p->mesh->targets[tp.target];
        for (u32 i = 0; i < ti->triCount; i++) {
            const Tri& t = p->tris[ti->triStart + i];
            f32 lox = ts_min(t.a.x, ts_min(t.b.x, t.c.x)) - radius;
            f32 hix = ts_max(t.a.x, ts_max(t.b.x, t.c.x)) + radius;
            f32 loy = ts_min(t.a.y, ts_min(t.b.y, t.c.y)) - radius;
            f32 hiy = ts_max(t.a.y, ts_max(t.b.y, t.c.y)) + radius;
            f32 loz = ts_min(t.a.z, ts_min(t.b.z, t.c.z)) - radius;
            f32 hiz = ts_max(t.a.z, ts_max(t.b.z, t.c.z)) + radius;
            if (world.x < lox || world.x > hix || world.y < loy || world.y > hiy ||
                world.z < loz || world.z > hiz) continue;
            const Vec2* uv[3] = { &t.uva, &t.uvb, &t.uvc };
            for (int k = 0; k < 3; k++) {
                if (uv[k]->x < u0) u0 = uv[k]->x;
                if (uv[k]->x > u1) u1 = uv[k]->x;
                if (uv[k]->y < v0) v0 = uv[k]->y;
                if (uv[k]->y > v1) v1 = uv[k]->y;
            }
        }
    } else {
        for (u32 i = 0; i < n; i++) {
            const Tri& t = p->tris[idx[i]];
            if (t.target != (i32)tp.target) continue;
            const Vec2* uv[3] = { &t.uva, &t.uvb, &t.uvc };
            for (int k = 0; k < 3; k++) {
                if (uv[k]->x < u0) u0 = uv[k]->x;
                if (uv[k]->x > u1) u1 = uv[k]->x;
                if (uv[k]->y < v0) v0 = uv[k]->y;
                if (uv[k]->y > v1) v1 = uv[k]->y;
            }
        }
    }
    if (!overflow && u1 > u0 && v1 > v0) {
        *x0 = (i32)floorf(u0 * (f32)lw) - 2;
        *y0 = (i32)floorf(v0 * (f32)lh) - 2;
        *x1 = (i32)ceilf(u1 * (f32)lw) + 2;
        *y1 = (i32)ceilf(v1 * (f32)lh) + 2;
        return;
    }
    uv_rect_of(p->tris[triIdx], cuv, radius, lw, lh, x0, y0, x1, y1);
}
// so a stamp is now a single scissored draw instead of two full-atlas passes plus a
// Flush -- the difference between a fluid line and a dotted one.
static void stamp(Painter* p, TargetPaint& tp, const M4& viewProj, Vec3 world, Vec2 uv, u32 triIdx, bool maskLayer) {
    SceneCB s;
    fill_scene(p, tp, viewProj, &s);
    s.bx = world.x; s.by = world.y; s.bz = world.z;
    s.brushRadius = p->brush.radius;
    s.hardness = p->brush.hardness;
    s.brushOpacity = p->brush.opacity;
    s.br0 = p->brush.color[0]; s.br1 = p->brush.color[1]; s.br2 = p->brush.color[2]; s.br3 = p->brush.color[3];

    struct { f32 a[12]; } b;
    b.a[0] = world.x; b.a[1] = world.y; b.a[2] = world.z; b.a[3] = p->brush.radius;
    b.a[4] = p->brush.hardness; b.a[5] = p->brush.opacity; b.a[6] = maskLayer ? 1.0f : 0.0f; b.a[7] = 0;
    b.a[8] = p->brush.color[0]; b.a[9] = p->brush.color[1]; b.a[10] = p->brush.color[2]; b.a[11] = 1.0f;
    cbuf_update(p->gfx, &p->cbScene, &s, sizeof(s));   // feeds ownership (on miss) AND the layer pass
    cbuf_update(p->gfx, &p->cbBrush, &b, sizeof(b));

    i32 x0, y0, x1, y1;
    // Colour stamps rasterise at layer resolution (dw x dh), mask stamps at atlas
    // resolution (the mask IS game data at the albedo's own size).
    u32 rw = maskLayer ? tp.w : tp.dw, rh = maskLayer ? tp.h : tp.dh;
    stamp_rect(p, tp, world, p->brush.radius, triIdx, uv, rw, rh, &x0, &y0, &x1, &y1);

    ensure_ownership(p, tp, viewProj, maskLayer ? 0 : 1);
    i32 li = (tp.activeLayer >= 0 && (u32)tp.activeLayer < tp.layerCount) ? tp.activeLayer : 0;
    Texture* dst = maskLayer ? &tp.paintMask : &tp.layer[li];
    // Straight-alpha OVER, never blendNormal: that state is Src=ONE/Dest=ZERO, a plain
    // overwrite -- a soft stamp edge (a=0.2) would REPLACE solid paint (a=0.85) under it,
    // i.e. repainting erased the old stroke and each stamp's leading edge ate the
    // previous stamp's body (the "不连贯 + 重画擦除" report). blendAlpha is the correct
    // src-over with a proper alpha channel (dstA = srcA + dstA*(1-srcA)).
    layer_pass(p, tp, dst, &p->shPaint, 0, p->gfx->blendAlpha, 0, false, maskLayer ? 0 : 1,
               x0, y0, x1, y1);
    tp.dirty = true;
    p->liveDirtyMask |= (1u << tp.target);
    p->texelsPainted += (u64)ts_max(0, x1 - x0) * ts_max(0, y1 - y0);
    p->strokesApplied++;
}

// One decal-brush stamp, rasterised ON THE CPU into the active layer rect.
//
// Why not the GPU pass: the stamp lives in UV space but is defined in world space, and
// every GPU-side ingredient measured unreliable exactly where the user looks -- the
// wing: derivative-based LOD, scissor rects derived from one triangle's UV density
// (the wing is several prims with disagreeing UV mappings, so neighbours got clipped
// into a stretched quad), and shared-texel ownership. The CPU path evaluates, per layer
// texel, the triangle that OWNS it (nearest camera depth, same rule as the ownership
// pass), inverts that triangle's UV->world map exactly, and box-supersamples the tip at
// the true minification ratio. Slow-ish (rect-sized, per stamp) but deterministic and
// immune to the whole class of silent GPU misreads this feature kept hitting.
static void stamp_decal(Painter* p, TargetPaint& tp, const M4& viewProj, const Hit& h) {
    const Tri& t = p->tris[h.tri];
    Vec3 n = v3cross(v3sub(t.b, t.a), v3sub(t.c, t.a));
    f32 nl = v3len(n);
    if (nl < 1e-8f) return;
    n.x /= nl; n.y /= nl; n.z /= nl;

    // Tip source pixels (CPU side): built-in shape or imported image.
    const u8* tip = 0; u32 tw = 0, th = 0;
    if (p->brush.decalShape >= 0 && (u32)p->brush.decalShape < p->shapeCount) {
        tip = p->shapePx[p->brush.decalShape]; tw = th = 256;
    } else if (p->brush.decalShape == -1 && p->brush.decalSlot >= 0 &&
               (u32)p->brush.decalSlot < p->customCount) {
        u32 sl = (u32)p->brush.decalSlot;
        tip = p->customPx[sl]; tw = p->customW[sl]; th = p->customH[sl];
    }
    if (!tip || !tw || !th) return;

    f32 decalW = p->brush.radius * 2.0f;
    f32 decalH = decalW;
    if (p->brush.decalShape == -1 && p->brush.decalSlot >= 0 &&
        (u32)p->brush.decalSlot < p->customCount && p->customW[p->brush.decalSlot])
        decalH = decalW * (f32)p->customH[p->brush.decalSlot] / (f32)p->customW[p->brush.decalSlot];
    if (!(decalW > 1e-6f) || !(decalH > 1e-6f)) return;

    // Stamp basis (same convention as the old GPU pass): x/y in-plane, z = normal.
    Vec3 up = (fabsf(n.y) > 0.9f) ? v3(1, 0, 0) : v3(0, 1, 0);
    Vec3 xr = v3cross(up, n);
    f32 xl = v3len(xr);
    if (xl < 1e-6f) return;
    xr.x /= xl; xr.y /= xl; xr.z /= xl;
    Vec3 yr = v3cross(n, xr);

    u32 idx[1024];
    bool overflow = false;
    u32 nTri = bvh_sphere_query(&p->bvh, h.world, p->brush.radius, idx, 1024, &overflow);

    // Candidate triangles: everything the brush sphere reaches on this target. The
    // sphere query has a fixed cap; when it overflows (dense fuselage regions) fall
    // back to scanning the target's triangle range with a world-bbox reject -- same
    // set, just enumerated differently. Getting this set wrong silently drops the
    // whole stamp (measured: overflow -> wrote=0 -> "magenta stamped 0 texels").
    static u32 s_cand[65536];
    u32 nCand = 0;
    if (!overflow) {
        for (u32 i = 0; i < nTri && nCand < 65536; i++)
            if (p->tris[idx[i]].target == (i32)tp.target) s_cand[nCand++] = idx[i];
    } else {
        const TargetInfo* ti = &p->mesh->targets[tp.target];
        for (u32 i = 0; i < ti->triCount && nCand < 65536; i++) {
            u32 ti3 = ti->triStart + i;
            const Tri& tr = p->tris[ti3];
            f32 lox = ts_min(tr.a.x, ts_min(tr.b.x, tr.c.x)) - p->brush.radius;
            f32 hix = ts_max(tr.a.x, ts_max(tr.b.x, tr.c.x)) + p->brush.radius;
            f32 loy = ts_min(tr.a.y, ts_min(tr.b.y, tr.c.y)) - p->brush.radius;
            f32 hiy = ts_max(tr.a.y, ts_max(tr.b.y, tr.c.y)) + p->brush.radius;
            f32 loz = ts_min(tr.a.z, ts_min(tr.b.z, tr.c.z)) - p->brush.radius;
            f32 hiz = ts_max(tr.a.z, ts_max(tr.b.z, tr.c.z)) + p->brush.radius;
            if (h.world.x < lox || h.world.x > hix || h.world.y < loy || h.world.y > hiy ||
                h.world.z < loz || h.world.z > hiz) continue;
            s_cand[nCand++] = ti3;
        }
    }
    i32 x0, y0, x1, y1;
    {
        f32 u0 = 1e30f, v0 = 1e30f, u1 = -1e30f, v1 = -1e30f;
        for (u32 i = 0; i < nCand; i++) {
            const Tri& tr = p->tris[s_cand[i]];
            u0 = ts_min(u0, ts_min(tr.uva.x, ts_min(tr.uvb.x, tr.uvc.x)));
            u1 = ts_max(u1, ts_max(tr.uva.x, ts_max(tr.uvb.x, tr.uvc.x)));
            v0 = ts_min(v0, ts_min(tr.uva.y, ts_min(tr.uvb.y, tr.uvc.y)));
            v1 = ts_max(v1, ts_max(tr.uva.y, ts_max(tr.uvb.y, tr.uvc.y)));
        }
        if (nCand && u1 > u0 && v1 > v0) {
            x0 = ts_max((i32)floorf(u0 * (f32)tp.dw) - 2, 0);
            y0 = ts_max((i32)floorf(v0 * (f32)tp.dh) - 2, 0);
            x1 = ts_min((i32)ceilf(u1 * (f32)tp.dw) + 2, (i32)tp.dw);
            y1 = ts_min((i32)ceilf(v1 * (f32)tp.dh) + 2, (i32)tp.dh);
        } else {
            uv_rect_of(p->tris[h.tri], h.uv, p->brush.radius, tp.dw, tp.dh, &x0, &y0, &x1, &y1);
            x0 = ts_max(x0, 0); y0 = ts_max(y0, 0);
            x1 = ts_min(x1, (i32)tp.dw); y1 = ts_min(y1, (i32)tp.dh);
        }
    }
    if (x1 <= x0 || y1 <= y0) return;
    u32 rw = (u32)(x1 - x0), rh = (u32)(y1 - y0);

    u8* buf = (u8*)malloc((size_t)rw * rh * 4);
    if (!buf) return;
    if (!tex_readback_rect_rgba8(p->gfx, &tp.layer[tp.activeLayer < 0 ? 0 : tp.activeLayer],
                                 x0, y0, rw, rh, buf)) { free(buf); return; }

    // Per-texel owner depth (camera-nearest wins, mirroring the ownership pass).
    f32* bestZ = (f32*)malloc((size_t)rw * rh * sizeof(f32));
    if (!bestZ) { free(buf); return; }
    for (u32 i = 0; i < rw * rh; i++) bestZ[i] = 1e30f;

    f32 ss = 1.0f;   // tip texels per layer texel, for supersample count
    {
        f32 dens = texels_per_world_unit(t, tp.dw, tp.dh);
        f32 tipPerWorld = (f32)tw / decalW;
        ss = tipPerWorld / ts_max(dens, 1e-3f);
        ss = ts_clampf(ss, 1.0f, 4.0f);
    }
    u32 ssn = (u32)ss;

    for (u32 ti = 0; ti < nCand; ti++) {
        const Tri& tr = p->tris[s_cand[ti]];
        // Face tilt vs stamp plane: planar projection stretches by 1/cos(theta).
        Vec3 fn = v3cross(v3sub(tr.b, tr.a), v3sub(tr.c, tr.a));
        f32 fnl = v3len(fn);
        if (fnl < 1e-8f) continue;
        if (fabsf(v3dot(fn, n) / fnl) < 0.5f) continue;
        // UV bbox of this triangle, clipped to the rect.
        f32 uu0 = ts_min(tr.uva.x, ts_min(tr.uvb.x, tr.uvc.x));
        f32 uu1 = ts_max(tr.uva.x, ts_max(tr.uvb.x, tr.uvc.x));
        f32 vv0 = ts_min(tr.uva.y, ts_min(tr.uvb.y, tr.uvc.y));
        f32 vv1 = ts_max(tr.uva.y, ts_max(tr.uvb.y, tr.uvc.y));
        i32 rx0 = ts_max((i32)floorf(uu0 * (f32)tp.dw), x0);
        i32 ry0 = ts_max((i32)floorf(vv0 * (f32)tp.dh), y0);
        i32 rx1 = ts_min((i32)ceilf(uu1 * (f32)tp.dw), x1);
        i32 ry1 = ts_min((i32)ceilf(vv1 * (f32)tp.dh), y1);
        // UV->world affine for this triangle.
        Vec2 e1 = { tr.uvb.x - tr.uva.x, tr.uvb.y - tr.uva.y };
        Vec2 e2 = { tr.uvc.x - tr.uva.x, tr.uvc.y - tr.uva.y };
        f32 den = e1.x * e2.y - e1.y * e2.x;
        if (fabsf(den) < 1e-12f) continue;
        for (i32 y = ry0; y < ry1; y++) {
            for (i32 x = rx0; x < rx1; x++) {
                f32 u = ((f32)x + 0.5f) / (f32)tp.dw;
                f32 v = ((f32)y + 0.5f) / (f32)tp.dh;
                f32 du = u - tr.uva.x, dv = v - tr.uva.y;
                f32 b1 = (du * e2.y - dv * e2.x) / den;
                f32 b2 = (e1.x * dv - e1.y * du) / den;
                f32 b0 = 1.0f - b1 - b2;
                if (b0 < 0.0f || b1 < 0.0f || b2 < 0.0f) continue;
                Vec3 wpos = v3(tr.a.x * b0 + tr.b.x * b1 + tr.c.x * b2,
                               tr.a.y * b0 + tr.b.y * b1 + tr.c.y * b2,
                               tr.a.z * b0 + tr.b.z * b1 + tr.c.z * b2);
                Vec4 cp = m4xform(viewProj, wpos.x, wpos.y, wpos.z, 1.0f);
                f32 z = cp.w > 1e-9f ? cp.z / cp.w : 1e30f;
                u32 o = (u32)(y - y0) * rw + (u32)(x - x0);
                if (z >= bestZ[o]) continue;      // a nearer surface owns this texel
                // Stamp-space coords.
                Vec3 d = v3sub(wpos, h.world);
                f32 lz = v3dot(d, n);
                if (fabsf(lz) > p->brush.radius) continue;
                f32 lx = v3dot(d, xr), ly = v3dot(d, yr);
                f32 pu = lx / decalW + 0.5f, pv = 0.5f - ly / decalH;
                if (pu < 0.0f || pv < 0.0f || pu >= 1.0f || pv >= 1.0f) continue;
                // Box-supersample the tip at the true minification ratio.
                u32 ar = 0, ag = 0, ab = 0, aa = 0;
                {
                    // simple ssn x ssn box over the tip texel the fragment lands in
                    f32 tu = pu * (f32)tw - 0.5f, tv = pv * (f32)th - 0.5f;
                    f32 half = 0.5f * ss;
                    u32 cnt = 0;
                    for (u32 sy = 0; sy < ssn; sy++) for (u32 sx = 0; sx < ssn; sx++) {
                        f32 qu = tu + ((f32)sx + 0.5f) / (f32)ssn * 2.0f * half - half;
                        f32 qv = tv + ((f32)sy + 0.5f) / (f32)ssn * 2.0f * half - half;
                        i32 iu = (i32)floorf(qu + 0.5f), iv = (i32)floorf(qv + 0.5f);
                        if (iu < 0 || iv < 0 || iu >= (i32)tw || iv >= (i32)th) continue;
                        const u8* s = tip + ((size_t)iv * tw + iu) * 4;
                        ar += s[0]; ag += s[1]; ab += s[2]; aa += s[3]; cnt++;
                    }
                    if (!cnt) continue;
                    ar /= cnt; ag /= cnt; ab /= cnt; aa /= cnt;
                }
                f32 a = (aa / 255.0f) * p->brush.opacity;
                if (a <= 0.002f) continue;
                bestZ[o] = z;
                u8* dpx = buf + (size_t)o * 4;
                dpx[0] = (u8)(ar * a + dpx[0] * (1.0f - a) + 0.5f);
                dpx[1] = (u8)(ag * a + dpx[1] * (1.0f - a) + 0.5f);
                dpx[2] = (u8)(ab * a + dpx[2] * (1.0f - a) + 0.5f);
                dpx[3] = (u8)(255.0f * a + dpx[3] * (1.0f - a) + 0.5f);
            }
        }
    }
    free(bestZ);
    tex_upload_rect_rgba8(p->gfx, &tp.layer[tp.activeLayer < 0 ? 0 : tp.activeLayer],
                          x0, y0, rw, rh, buf);
    free(buf);
    tp.dirty = true;
    p->liveDirtyMask |= (1u << tp.target);
    p->texelsPainted += (u64)rw * rh;
    p->strokesApplied++;
}

bool painter_stroke_move(Painter* p, const M4& viewProj, const Hit& h) {
    TargetPaint* tp = target_of(p, (u32)h.target);
    if (!tp || !p->strokeOpen) return false;

    // Interpolate so a fast pointer move does not leave gaps between samples. The cap
    // used to be 512: with a small brush over a long jump the effective spacing silently
    // exceeded 0.33*radius and the line became a dotted one. Per-stamp cost dropped by
    // roughly the ownership+Flush removal, so the headroom exists now.
    Vec3 d = v3sub(h.world, p->lastWorld);
    f32 len = v3len(d);
    // The decal brush stamps a whole image per step: spacing near the stamp size keeps
    // a dragged trail readable instead of saturating one spot with overdraw.
    f32 step = ts_max(p->brush.radius * (p->brush.mode == TS_BRUSH_DECAL ? 0.9f : 0.33f), 1e-5f);
    u32 n = (u32)(len / step) + 1;
    if (n > 2048) n = 2048;
    for (u32 i = 1; i <= n; i++) {
        f32 k = (f32)i / (f32)n;
        Vec3 w = v3(p->lastWorld.x + d.x * k, p->lastWorld.y + d.y * k, p->lastWorld.z + d.z * k);
        Vec2 uv = { p->lastU + (h.uv.x - p->lastU) * k, p->lastV + (h.uv.y - p->lastV) * k };
        // Density comes from the sample's own triangle where possible, else the last hit.
        u32 triIdx = (i == n) ? h.tri : p->lastTri;
        if (p->brush.mode == TS_BRUSH_DECAL) {
            Hit hs; ZeroMemory(&hs, sizeof(hs));
            hs.hit = true; hs.tri = triIdx; hs.world = w; hs.uv = uv; hs.target = h.target;
            stamp_decal(p, *tp, viewProj, hs);
        } else {
            stamp(p, *tp, viewProj, w, uv, triIdx, p->brush.mode == TS_BRUSH_MASK);
        }
    }
    // The layers stay bound as RTVs until this: every caller that samples them next
    // (composite, readback at the next stroke begin) needs them out of the OM slots.
    unbind_layers(p);
    p->lastWorld = h.world;
    p->lastU = h.uv.x; p->lastV = h.uv.y;
    p->lastTri = h.tri;
    return true;
}

void painter_stroke_live(Painter* p) {
    // The viewport samples the COMPOSITE texture. Stamps only write the layer textures,
    // so without this per-frame composite a drag is invisible until stroke_end --
    // exactly the "落笔没有任何效果，抬笔才出现" report. Composite is a handful of
    // fullscreen passes on touched targets only; the mask keeps it proportional to what
    // actually got stamped this frame.
    while (p->liveDirtyMask) {
        u32 bit = 0;
        while (!(p->liveDirtyMask & (1u << bit))) bit++;
        p->liveDirtyMask &= ~(1u << bit);
        painter_composite(p, bit);
    }
}

void painter_stroke_end(Painter* p) {
    p->strokeOpen = false;
    painter_stroke_live(p);
    TargetPaint* tp = active_target(p);
    if (tp) painter_composite(p, tp->target);
}

// ---------------------------------------------------------------------------
// Camo / decals / composite
// ---------------------------------------------------------------------------

void painter_set_active_target(Painter* p, u32 target) {
    for (u32 i = 0; i < p->tpCount; i++) if (p->tp[i].target == target) { p->activeTarget = (i32)i; return; }
}

// --- PS-style layer stack ---------------------------------------------------

i32 painter_layer_add(Painter* p, u32 target) {
    TargetPaint* tp = target_of(p, target);
    if (!tp || tp->layerCount >= TS_MAX_LAYERS) return -1;
    u32 idx = tp->layerCount;
    if (!tex_create_rgba8(p->gfx, &tp->layer[idx], tp->dw, tp->dh, false, true, false, 0, 0)) return -1;
    tp->layerOpacity[idx] = 1.0f;
    tp->layerVisible[idx] = true;
    tp->layerCount++;
    tp->activeLayer = (i32)idx;      // a new layer is what the user wants to paint into
    painter_composite(p, target);
    ts_log(TS_LOG_INFO, "target %u: layer %u added (%u total)", target, idx, tp->layerCount);
    return (i32)idx;
}

bool painter_layer_delete(Painter* p, u32 target, i32 idx) {
    TargetPaint* tp = target_of(p, target);
    if (!tp || idx < 0 || (u32)idx >= tp->layerCount || tp->layerCount <= 1) return false;
    Gfx* g = p->gfx;
    tex_destroy(g, &tp->layer[idx]);
    for (u32 i = (u32)idx; i + 1 < tp->layerCount; i++) {
        tp->layer[i] = tp->layer[i + 1];
        tp->layerOpacity[i] = tp->layerOpacity[i + 1];
        tp->layerVisible[i] = tp->layerVisible[i + 1];
    }
    ZeroMemory(&tp->layer[tp->layerCount - 1], sizeof(Texture));
    tp->layerOpacity[tp->layerCount - 1] = 1.0f;
    tp->layerVisible[tp->layerCount - 1] = true;
    tp->layerCount--;
    if (tp->activeLayer >= (i32)tp->layerCount) tp->activeLayer = (i32)tp->layerCount - 1;
    // Undo snapshots name a layer SLOT; after a shift they would restore the wrong
    // layer, so the history goes with the deleted one (same rule as a decal resize).
    for (u32 i = 0; i < p->undoCount; i++) free(p->undo[i].prev);
    for (u32 i = 0; i < p->redoCount; i++) free(p->redo[i].prev);
    p->undoCount = p->redoCount = 0;
    painter_composite(p, target);
    ts_log(TS_LOG_INFO, "target %u: layer %d deleted (%u left)", target, idx, tp->layerCount);
    return true;
}

void painter_layer_set_active(Painter* p, u32 target, i32 idx) {
    TargetPaint* tp = target_of(p, target);
    if (!tp || idx < 0 || (u32)idx >= tp->layerCount) return;
    tp->activeLayer = idx;
}

void painter_layer_set_opacity(Painter* p, u32 target, i32 idx, f32 op) {
    TargetPaint* tp = target_of(p, target);
    if (!tp || idx < 0 || (u32)idx >= tp->layerCount) return;
    tp->layerOpacity[idx] = ts_clampf(op, 0.0f, 1.0f);
    painter_composite(p, target);
}

void painter_layer_set_visible(Painter* p, u32 target, i32 idx, bool vis) {
    TargetPaint* tp = target_of(p, target);
    if (!tp || idx < 0 || (u32)idx >= tp->layerCount) return;
    tp->layerVisible[idx] = vis;
    painter_composite(p, target);
}

void painter_regen_camo(Painter* p, u32 target, const M4& viewProj) {
    TargetPaint* tp = target_of(p, target);
    if (!tp) return;
    CamoParams& cp = p->camo[target];
    SceneCB s;
    fill_scene(p, *tp, viewProj, &s);
    s.camoScale = cp.scale; s.camoSeed = cp.seed; s.camoFeather = cp.feather;
    for (int i = 0; i < 3; i++) {
        f32* dst = i == 0 ? &s.c0r : (i == 1 ? &s.c1r : &s.c2r);
        dst[0] = cp.color[i][0]; dst[1] = cp.color[i][1]; dst[2] = cp.color[i][2]; dst[3] = 1.0f;
    }
    s.cov1 = cp.coverage[0]; s.cov2 = cp.coverage[1]; s.cov3 = cp.coverage[2];

    if (!cp.visible) {
        // Clear to transparent so the composite leaves the base untouched.
        p->gfx->ctx->ClearRenderTargetView(tp->camo.rtv, (float[4]){ 0, 0, 0, 0 });
        tp->dirty = true;
        painter_composite(p, target);
        return;
    }
    // The camo generator is world-space noise; ownership needs the real camera matrix
    // so shared texels are coloured by the surface the user is looking at, not by
    // whichever owner an identity projection's world-Z ordering happens to pick.
    cbuf_update(p->gfx, &p->cbScene, &s, sizeof(s));
    ensure_ownership(p, *tp, viewProj, 0);
    layer_pass(p, *tp, &tp->camo, &p->shCamo, 0, p->gfx->blendNormal, 0, true, 0, 0, 0, 0, 0);
    unbind_layers(p);
    gfx_end(p->gfx);   // a regen is one burst, not a stroke: flush here
    tp->dirty = true;
    painter_composite(p, target);
}

// png/jpg/tga/bmp through stb (the same decoder the model textures use). The bytes live
// in the painter scratch arena only until they are decoded; the GPU texture outlives them.
// Bilinear resample for the import resolution knob. Upsampling adds no detail -- it
// only normalises tiny sources; downsampling huge ones keeps VRAM and the mip chain
// sane. The honest ceiling on stamp sharpness is the source file itself.
static u8* resample_rgba8(Arena* a, const u8* src, u32 sw, u32 sh, u32 dw, u32 dh) {
    u8* dst = (u8*)arena_push(a, (size_t)dw * dh * 4, 16);
    if (!dst) return 0;
    for (u32 y = 0; y < dh; y++) {
        f32 sy = ((f32)y + 0.5f) * (f32)sh / (f32)dh - 0.5f;
        i32 y0 = (i32)ts_clampf(floorf(sy), 0.0f, (f32)(sh - 1));
        i32 y1 = (i32)ts_clampf(floorf(sy) + 1.0f, 0.0f, (f32)(sh - 1));
        f32 fy = sy - floorf(sy);
        for (u32 x = 0; x < dw; x++) {
            f32 sx = ((f32)x + 0.5f) * (f32)sw / (f32)dw - 0.5f;
            i32 x0 = (i32)ts_clampf(floorf(sx), 0.0f, (f32)(sw - 1));
            i32 x1 = (i32)ts_clampf(floorf(sx) + 1.0f, 0.0f, (f32)(sw - 1));
            f32 fx = sx - floorf(sx);
            for (int ch = 0; ch < 4; ch++) {
                f32 v00 = src[((size_t)y0 * sw + x0) * 4 + ch];
                f32 v10 = src[((size_t)y0 * sw + x1) * 4 + ch];
                f32 v01 = src[((size_t)y1 * sw + x0) * 4 + ch];
                f32 v11 = src[((size_t)y1 * sw + x1) * 4 + ch];
                f32 v = (v00 * (1 - fx) + v10 * fx) * (1 - fy) + (v01 * (1 - fx) + v11 * fx) * fy;
                dst[((size_t)y * dw + x) * 4 + ch] = (u8)(v + 0.5f);
            }
        }
    }
    return dst;
}

i32 painter_import_decal_tex(Painter* p, const char* pathUtf8, u32 resampleEdge) {
    if (p->customCount >= TS_MAX_CUSTOM_DECALS) {
        ts_log(TS_LOG_WARN, "decal image slots full (%u)", p->customCount);
        return -1;
    }
    size_t len = 0;
    void* buf = ts_read_file(&p->scratch, pathUtf8, &len);
    if (!buf) return -1;
    int w = 0, h = 0, c = 0;
    stbi_uc* px = stbi_load_from_memory((const stbi_uc*)buf, (int)len, &w, &h, &c, 4);
    if (!px) { ts_log(TS_LOG_ERROR, "decal image not decodable: %s", pathUtf8); return -1; }
    u32 fw = (u32)w, fh = (u32)h;
    const u8* use = px;
    if (resampleEdge) {
        f32 k = (f32)resampleEdge / (f32)(w > h ? w : h);
        if (k > 0.0f && fabsf(k - 1.0f) > 1e-3f) {
            u32 nw = ts_max(1u, (u32)((f32)w * k + 0.5f));
            u32 nh = ts_max(1u, (u32)((f32)h * k + 0.5f));
            u8* rs = resample_rgba8(&p->scratch, px, (u32)w, (u32)h, nw, nh);
            if (rs) { use = rs; fw = nw; fh = nh; }
        }
    }
    Texture t;
    bool ok = tex_create_rgba8_mipped_cpu(p->gfx, &t, fw, fh, use, fw * 4);
    u8* cp = (u8*)malloc((size_t)fw * fh * 4);   // before stbi frees `use`/px below
    if (cp) memcpy(cp, use, (size_t)fw * fh * 4);
    stbi_image_free(px);
    if (!ok) { ts_log(TS_LOG_ERROR, "decal texture create failed: %s", pathUtf8); free(cp); return -1; }
    u32 slot = p->customCount++;
    p->customTex[slot] = t;
    p->customPx[slot] = cp;   // CPU rasteriser reads the tip directly
    p->customW[slot] = fw;
    p->customH[slot] = fh;
    const char* base = strrchr(pathUtf8, '/');
    const char* b2 = strrchr(pathUtf8, '\\');
    if (b2 && (!base || b2 > base)) base = b2;
    snprintf(p->customName[slot], sizeof(p->customName[slot]), "%s", base ? base + 1 : pathUtf8);
    ts_log(TS_LOG_INFO, "decal image imported: %s native %dx%d -> stored %ux%u (mipped) slot %u",
           p->customName[slot], w, h, fw, fh, slot);
    return (i32)slot;
}

void painter_composite(Painter* p, u32 target) {
    TargetPaint* tp = target_of(p, target);
    if (!tp) return;
    Gfx* g = p->gfx;
    CamoParams& cp = p->camo[target];

    struct { f32 a[4]; i32 b[4]; f32 layerOp[8]; } cb;
    cb.a[0] = cp.visible ? cp.opacity : 0.0f;
    cb.a[1] = 0.0f;
    cb.a[2] = 1.0f;   // mask opacity
    cb.a[3] = 0.0f;
    cb.b[0] = TS_BLEND_NORMAL; cb.b[1] = 0;
    cb.b[2] = (i32)tp->layerCount; cb.b[3] = 0;
    for (u32 i = 0; i < 8; i++)
        cb.layerOp[i] = (i < tp->layerCount && tp->layerVisible[i]) ? tp->layerOpacity[i] : 0.0f;
    static CBuf cbc = { 0 };
    if (!cbc.buf) cbc = cbuf_create(g, &cb, sizeof(cb));
    else cbuf_update(g, &cbc, &cb, sizeof(cb));

    ID3D11ShaderResourceView* srvs[11] = {
        tp->base.srv, tp->camo.srv,
        tp->layer[0].srv,
        tp->layer[1 < tp->layerCount ? 1 : 0].srv,
        tp->layer[2 < tp->layerCount ? 2 : 0].srv,
        tp->layer[3 < tp->layerCount ? 3 : 0].srv,
        tp->layer[4 < tp->layerCount ? 4 : 0].srv,
        tp->layer[5 < tp->layerCount ? 5 : 0].srv,
        tp->layer[6 < tp->layerCount ? 6 : 0].srv,
        tp->layer[7 < tp->layerCount ? 7 : 0].srv,
        tp->paintMask.srv };
    g->ctx->OMSetRenderTargets(1, &tp->composite.rtv, 0);
    D3D11_VIEWPORT vp; ZeroMemory(&vp, sizeof(vp));
    vp.Width = (f32)tp->dw; vp.Height = (f32)tp->dh; vp.MaxDepth = 1.0f;
    g->ctx->RSSetViewports(1, &vp);
    D3D11_RECT full = { 0, 0, (LONG)tp->dw, (LONG)tp->dh };
    g->ctx->RSSetScissorRects(1, &full);
    g->ctx->RSSetState(g->rsNoCullScissor);
    g->ctx->IASetInputLayout(0);
    g->ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g->ctx->VSSetShader(p->shComposite.vs, 0, 0);
    g->ctx->PSSetShader(p->shComposite.ps, 0, 0);
    // The composite cbuffer is declared in the PIXEL stage. Binding it at VS b0 left the
    // PS reading an unbound slot, so every layer contribution silently vanished and the
    // composite was always just the base texture (that is what made strokes look like
    // no-ops). Bind both stages; the extra VS bind is harmless.
    g->ctx->PSSetConstantBuffers(0, 1, &cbc.buf);
    g->ctx->VSSetConstantBuffers(0, 1, &cbc.buf);
    g->ctx->PSSetShaderResources(0, 11, srvs);
    // K=1: every layer is sampled 1:1 and point keeps the bytes exact (export promise).
    // K>1: the atlas-res layers are upscaled onto the composite grid, where linear
    // avoids blocky edges; the decal layer is sampled 1:1 there, where linear == point.
    ID3D11SamplerState* csamp = (tp->dw == tp->w) ? g->samplerPoint : g->samplerLinear;
    g->ctx->PSSetSamplers(0, 1, &csamp);
    g->ctx->OMSetBlendState(g->blendNormal, 0, 0xffffffff);
    g->ctx->OMSetDepthStencilState(g->dsNone, 0);
    g->ctx->Draw(3, 0);
    ID3D11ShaderResourceView* nulls[11] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    g->ctx->PSSetShaderResources(0, 11, nulls);
    g->ctx->Flush();
}

void painter_composite_all(Painter* p) {
    for (u32 i = 0; i < p->tpCount; i++) painter_composite(p, p->tp[i].target);
}

// ---------------------------------------------------------------------------
// Undo: rect snapshots of the layer that a stroke touches.
// A 128px brush rect at 2048^2 is ~64KB versus 16.8MB for a whole layer, which is
// what makes hundreds of undo steps affordable (the plan's requirement).
// ---------------------------------------------------------------------------

bool painter_undo(Painter* p) {
    if (p->undoCount == 0) return false;
    UndoEntry& e = p->undo[p->undoCount - 1];
    TargetPaint* tp = target_of(p, e.target);
    if (!tp) return false;
    u32 mode = e.kind & 0xFFu;
    u32 li = (e.kind >> 8) & 0xFFu;
    if (li >= tp->layerCount) li = tp->layerCount - 1;   // layer deleted since: nearest slot
    Texture& layer = (mode == TS_BRUSH_MASK) ? tp->paintMask : tp->layer[li];
    D3D11_BOX box = { 0, 0, 0, e.w, e.h, 1 };
    p->gfx->ctx->UpdateSubresource(layer.tex, 0, &box, e.prev, e.w * 4, 0);
    painter_composite(p, e.target);
    free(e.prev);
    p->undoCount--;
    return true;
}

bool painter_redo(Painter* p) {
    (void)p;
    return false;   // redo replays the stroke parameters; not wired yet (M2 follow-up)
}

bool painter_readback(Painter* p, u32 target, u8* out) {
    TargetPaint* tp = target_of(p, target);
    if (!tp) return false;
    // Untouched supersampled target: hand back the base bytes verbatim. The
    // byte-identical export promise must not depend on the supersample knob.
    if (!tp->dirty && tp->dw != tp->w) return tex_readback_rgba8(p->gfx, &tp->base, out);
    if (tp->dw == tp->w) return tex_readback_rgba8(p->gfx, &tp->composite, out);
    // Box-downsample the Kx composite into the atlas-sized export buffer.
    u8* hi = (u8*)malloc((size_t)tp->dw * tp->dh * 4);
    if (!hi) return false;
    bool ok = tex_readback_rgba8(p->gfx, &tp->composite, hi);
    if (ok) {
        for (u32 y = 0; y < tp->h; y++) {
            for (u32 x = 0; x < tp->w; x++) {
                u32 x0 = x * tp->dw / tp->w, x1 = (x + 1) * tp->dw / tp->w;
                u32 y0 = y * tp->dh / tp->h, y1 = (y + 1) * tp->dh / tp->h;
                if (x1 <= x0) x1 = x0 + 1;
                if (y1 <= y0) y1 = y0 + 1;
                u32 acc[4] = { 0, 0, 0, 0 }, n = 0;
                for (u32 yy = y0; yy < y1 && yy < tp->dh; yy++)
                    for (u32 xx = x0; xx < x1 && xx < tp->dw; xx++) {
                        const u8* s = hi + ((size_t)yy * tp->dw + xx) * 4;
                        acc[0] += s[0]; acc[1] += s[1]; acc[2] += s[2]; acc[3] += s[3]; n++;
                    }
                u8* d = out + ((size_t)y * tp->w + x) * 4;
                for (int ch = 0; ch < 4; ch++) d[ch] = n ? (u8)(acc[ch] / n) : 0;
            }
        }
    }
    free(hi);
    return ok;
}

u32 painter_set_decal_res(Painter* p, u32 k) {
    if (k < 1) k = 1;
    if (k > 4) k = 4;
    if (p->tpCount && k == p->decalResK) return k;
    p->decalResK = k;
    if (!p->tpCount) return k;          // pre-build: remembered and applied at build
    // Undo snapshots hold decal-layer bytes at the OLD resolution; restoring them into
    // a resized layer would write garbage, so the history goes with the old layers.
    for (u32 i = 0; i < p->undoCount; i++) free(p->undo[i].prev);
    for (u32 i = 0; i < p->redoCount; i++) free(p->redo[i].prev);
    p->undoCount = p->redoCount = 0;
    p->strokeOpen = false;
    Gfx* g = p->gfx;
    for (u32 i = 0; i < p->tpCount; i++) {
        TargetPaint& tp = p->tp[i];
        // Layers live at dw x dh, so a resolution switch recreates (and empties) them --
        // same trade the old decal-only layer had, now documented in the panel note.
        for (u32 L = 0; L < tp.layerCount; L++) tex_destroy(g, &tp.layer[L]);
        tex_destroy(g, &tp.composite);
        depth_destroy(g, &tp.depth);
        tp.ownValid = false;   // the ownership cache lives in the depth target being rebuilt
        tp.dw = ts_min(tp.w * k, 4096u);
        tp.dh = ts_min(tp.h * k, 4096u);
        bool ok = true;
        for (u32 L = 0; L < tp.layerCount; L++)
            ok = ok && tex_create_rgba8(g, &tp.layer[L], tp.dw, tp.dh, false, true, false, 0, 0);
        ok = ok && tex_create_rgba8(g, &tp.composite, tp.dw, tp.dh, false, true, true, 0, 0)
               && depth_create(g, &tp.depth, tp.dw, tp.dh);
        if (!ok) { ts_log(TS_LOG_ERROR, "target %u: decal-layer resize failed", tp.target); continue; }
        tp.ready = tp.vb.buf && tp.ib.buf && tp.composite.rtv && tp.composite.srv;
        painter_composite(p, tp.target);
    }
    ts_log(TS_LOG_INFO, "decal layer resolution: %ux atlas (edge capped at 4096)", k);
    return k;
}

u32 painter_target_res(Painter* p, u32 target) {
    TargetPaint* tp = target_of(p, target);
    return tp ? tp->w : 0;
}
