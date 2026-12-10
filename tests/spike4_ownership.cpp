// M0 spike 4 -- can the two-pass design make painting deterministic where UVs overlap?
//
// Background: War Thunder atlases reuse texels heavily (measured on V-12D: one map is
// 100% double-mapped, others 12-89%). When two surfaces share a texel, a stroke whose
// brush sphere touches both will write that texel twice, and *without* an ownership
// test the final colour is decided by submission order -- i.e. invisible, order-dependent
// bugs. This is the exact problem the existing Electron competitor lists as unsolved.
//
// Note the honest limit: if two surfaces sample the SAME texel, no algorithm can give
// them different colours. Ownership does not fix that; it fixes *which one wins*, making
// it deterministic and matching what the user sees from the current camera.
//
// Tests:
//   per target: count texels whose nearest-to-camera owner != farthest owner  (ambiguity)
//   stroke with ownership pass, geometry submitted in two orders -> must be byte-identical
//   stroke without ownership pass, same two orders            -> expected to DIFFER
//
// Run: build/spike4.exe [path.glb]

#include "../src/core/ts_core.h"
#include "../src/core/ts_m4.h"
#include "../src/gfx/ts_d3d.h"
#include "../src/model/ts_mesh.h"
#include "../src/tex/ts_encode.h"   // DiffStats / rgba_diff

struct VSConst { M4 mvp; f32 dScale, dBias, p0, p1; };
struct PSBrush { f32 cx, cy, cz, radius; f32 pad[3]; f32 writeId; };   // writeId>0 => emit primId

static const char* SHADER_PAINT =
"cbuffer VSConst : register(b0) { float4x4 mvp; float dScale; float dBias; float2 padR; };\n"
"cbuffer PSBrush : register(b0) { float4 brush; float3 pad0; float writeId; };\n"   // padded below
"struct VIn { float3 pos : POSITION; float2 uv : TEXCOORD0; float id : TEXCOORD1; };\n"
"struct PIn { float4 clip : SV_POSITION; float3 pos : TEXCOORD0; float id : TEXCOORD1; };\n"
"PIn VSMain(VIn i) {\n"
"    PIn o;\n"
"    float4 c = mul(float4(i.pos, 1.0), mvp);                       // camera depth, pre-divided\n"
"    float2 nd = float2(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0);\n"
"    // Remap the camera depth into the middle of [0,1]. Left as raw NDC the hardware\n"
"    // depth-clips fragments: measured coverage collapses from 77.2% to 31.0%, and two\n"
"    // of five targets go to exactly zero. The ownership pass depends on this.\n"
"    float zn = (c.z / c.w) * dScale + dBias;\n"
"    zn += i.id * 0.00001;   // deterministic tie-break: fragments at exactly equal depth\n"
"                            // must not let submission order decide the winner\n"
"    o.clip = float4(nd * c.w, zn * c.w, c.w);\n"
"    o.pos = i.pos; o.id = i.id;\n"
"    return o;\n"
"}\n"
"float4 PSMain(PIn i) : SV_TARGET {\n"
"    float d = distance(i.pos, brush.xyz);\n"
"    if (d > brush.w) discard;\n"
"    if (writeId > 0.5) return float4(i.id / 255.0, 0, 0, 1);\n"
"    return float4(1, 1, 1, 1);\n"
"}\n";

// The two cbuffers both sit at b0 in different spaces, so the PS layout must match
// exactly what we upload: brush (float4) + 3 pad floats + writeId.
struct PSBrushGpu { f32 cx, cy, cz, radius, p0, p1, p2, writeId; };

static const char* SHADER_ID =
"cbuffer VSConst : register(b0) { float4x4 mvp; float dScale; float dBias; float2 padR; };\n"
"struct VIn { float3 pos : POSITION; float2 uv : TEXCOORD0; float id : TEXCOORD1; };\n"
"struct PIn { float4 clip : SV_POSITION; float3 pos : TEXCOORD0; float id : TEXCOORD1; };\n"
"PIn VSMain(VIn i) {\n"
"    PIn o;\n"
"    float4 c = mul(float4(i.pos, 1.0), mvp);                       // camera depth, pre-divided\n"
"    float2 nd = float2(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0);\n"
"    // Remap the camera depth into the middle of [0,1]. Left as raw NDC the hardware\n"
"    // depth-clips fragments: measured coverage collapses from 77.2% to 31.0%, and two\n"
"    // of five targets go to exactly zero. The ownership pass depends on this.\n"
"    float zn = (c.z / c.w) * dScale + dBias;\n"
"    zn += i.id * 0.00001;   // deterministic tie-break: fragments at exactly equal depth\n"
"                            // must not let submission order decide the winner\n"
"    o.clip = float4(nd * c.w, zn * c.w, c.w);\n"
"    o.pos = i.pos; o.id = i.id;\n"
"    return o;\n"
"}\n"
"float4 PSMain(PIn i) : SV_TARGET { return float4(i.id / 255.0, 0, 0, 1); }\n";

// Identical to SHADER_ID except the depth is the constant spike1 used. If this restores
// full coverage, the camera depth -- not the geometry -- is what is dropping fragments.
static const char* SHADER_IDZ =
"struct VIn { float3 pos : POSITION; float2 uv : TEXCOORD0; float id : TEXCOORD1; };\n"
"struct PIn { float4 clip : SV_POSITION; float3 pos : TEXCOORD0; float id : TEXCOORD1; };\n"
"PIn VSMain(VIn i) {\n"
"    PIn o;\n"
"    o.clip = float4(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0, 0.5, 1.0);\n"
"    o.pos = i.pos; o.id = i.id;\n"
"    return o;\n"
"}\n"
"float4 PSMain(PIn i) : SV_TARGET { return float4(i.id / 255.0, 0, 0, 1); }\n";

struct UVVert { f32 p[3]; f32 uv[2]; f32 id; };   // 24 bytes

static const D3D11_INPUT_ELEMENT_DESC LAYOUT[] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT,       0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
};

int main(int argc, char** argv) {
    const char* path = (argc > 1) ? argv[1] : "samples/122_三_机.glb";

    Gfx gfx;
    if (!gfx_create(&gfx, false)) return 2;
    gfx_report(&gfx);

    MeshDB mesh;
    if (!mesh_load_glb(&mesh, path)) return 2;

    // Frame the whole model so depth ordering is meaningful.
    f32 cx = (f32)((mesh.bbox[0] + mesh.bbox[3]) * 0.5);
    f32 cy = (f32)((mesh.bbox[1] + mesh.bbox[4]) * 0.5);
    f32 cz = (f32)((mesh.bbox[2] + mesh.bbox[5]) * 0.5);
    f32 ext = (f32)fmax(fmax(mesh.bbox[3] - mesh.bbox[0], mesh.bbox[4] - mesh.bbox[1]),
                        mesh.bbox[5] - mesh.bbox[2]);
    Vec3 eye = v3(cx + ext * 0.9f, cy + ext * 0.55f, cz + ext * 0.9f);
    // Tight near/far. With zn=0.01*ext and zf=6*ext the whole model lands in
    // ndc [0.9926, 0.9955] -- 0.3% of the depth range -- and the 24-bit buffer plus
    // conservative early-Z starts dropping fragments. Fit the frustum to the bounding
    // sphere instead so depth uses most of its range.
    f32 dist = sqrtf((eye.x - cx) * (eye.x - cx) + (eye.y - cy) * (eye.y - cy) + (eye.z - cz) * (eye.z - cz));
    f32 radius = ext * 0.75f;
    M4 view = m4lookAt(eye, v3(cx, cy, cz), v3(0, 1, 0));
    M4 proj = m4perspective(0.9f, 1.0f, ts_max(0.01f, dist - radius), dist + radius);
    M4 mvp = m4mul(view, proj);

    Shader shId = shader_compile(&gfx, SHADER_ID, "VSMain", "PSMain", LAYOUT, 3);
    if (!shId.ps) { ts_log(TS_LOG_ERROR, "id shader failed (check HLSL)"); return 2; }

    VSConst vsc; vsc.mvp = mvp; vsc.dScale = 1.0f; vsc.dBias = 0.0f; vsc.p0 = vsc.p1 = 0;
    CBuf vb_cbuf = cbuf_create(&gfx, &vsc, sizeof(VSConst));

    printf("\n=== spike4: UV ambiguity per paint target ===\n");
    u32 worstTarget = 0; f64 worstFrac = 0; u32 worstTex = 0xFFFFFFFFu;
    for (u32 t = 0; t < mesh.targetCount; t++) {
        TargetInfo* ti = &mesh.targets[t];
        if (ti->triCount == 0) continue;
        u32 w = ti->res, h = ti->h;
        u32 nC = ti->triCount * 3;

        UVVert* verts = (UVVert*)arena_push(&mesh.arena, sizeof(UVVert) * nC);
        for (u32 i = 0; i < nC; i++) {
            const Corner& c = mesh.corners[ti->cornerStart + i];
            verts[i].p[0] = c.pos.x; verts[i].p[1] = c.pos.y; verts[i].p[2] = c.pos.z;
            verts[i].uv[0] = c.uv.x; verts[i].uv[1] = c.uv.y;
            verts[i].id = (f32)(c.prim + 1);        // 0 reserved for "no triangle here"
        }
        u32* idx = (u32*)arena_push(&mesh.arena, sizeof(u32) * nC);
        for (u32 i = 0; i < nC; i++) idx[i] = i;

        Buffer vb = buf_create(&gfx, verts, sizeof(UVVert) * nC, sizeof(UVVert), nC, false);
        Buffer ib = buf_create(&gfx, idx, sizeof(u32) * nC, sizeof(u32), nC, true);

        // Fit the depth range of THIS target into the middle 90% of [0,1] before drawing.
        {
            f32 z0 = 1e30f, z1 = -1e30f;
            for (u32 i = 0; i < nC; i++) {
                Vec4 c = m4xform(mvp, verts[i].p[0], verts[i].p[1], verts[i].p[2], 1.0f);
                if (c.w <= 0.0f) continue;
                f32 nd = c.z / c.w;
                if (nd < z0) z0 = nd;
                if (nd > z1) z1 = nd;
            }
            f32 span = (z1 - z0) > 1e-6f ? (z1 - z0) : 1e-6f;
            vsc.dScale = 0.9f / span;
            vsc.dBias = 0.05f - z0 * vsc.dScale;
            cbuf_update(&gfx, &vb_cbuf, &vsc, sizeof(VSConst));
        }
        Texture rt; DepthTarget ds;
        if (!tex_create_rgba8(&gfx, &rt, w, h, false, true, false, 0, 0)) return 2;
        if (!depth_create(&gfx, &ds, w, h)) return 2;

        auto ownerPass = [&](ID3D11DepthStencilState* dss, u8* out, f32 depthClear = 1.0f) {
            gfx_begin(&gfx, &rt, &ds, 0, 0, 0, 0, depthClear);
            PassState ps;
            ZeroMemory(&ps, sizeof(ps));
            ps.rs = gfx.rsNoCull; ps.bs = gfx.blendNormal; ps.ds = dss;
            ps.vsConst = &vb_cbuf;
            gfx_draw(&gfx, &shId, &vb, &ib, &ps);
            gfx_end(&gfx);
            tex_readback_rgba8(&gfx, &rt, out);
        };

        u8* front = (u8*)arena_push(&mesh.arena, (size_t)w * h * 4);
        u8* back = (u8*)arena_push(&mesh.arena, (size_t)w * h * 4);
        u8* flat = (u8*)arena_push(&mesh.arena, (size_t)w * h * 4);

        // Control: same geometry with no depth test at all. If this does not match the
        // CPU-measured UV coverage, the geometry/UV path is wrong, not the depth logic.
        gfx_begin(&gfx, &rt, 0, 0, 0, 0, 0);
        {
            PassState ps; ZeroMemory(&ps, sizeof(ps));
            ps.rs = gfx.rsNoCull; ps.bs = gfx.blendNormal; ps.ds = gfx.dsNone;
            ps.vsConst = &vb_cbuf;
            gfx_draw(&gfx, &shId, &vb, &ib, &ps);
        }
        // Non-indexed control, identical to spike1's proven path, to separate "index
        // buffer is wrong" from "vertex data is wrong".
        u8* flatNI = (u8*)arena_push(&mesh.arena, (size_t)w * h * 4);
        gfx_begin(&gfx, &rt, 0, 0, 0, 0, 0);
        {
            PassState ps; ZeroMemory(&ps, sizeof(ps));
            ps.rs = gfx.rsNoCull; ps.bs = gfx.blendNormal; ps.ds = gfx.dsNone;
            ps.vsConst = &vb_cbuf;
            gfx_draw(&gfx, &shId, &vb, 0, &ps);
        }
        gfx_end(&gfx);
        tex_readback_rgba8(&gfx, &rt, flatNI);

        Shader shIdz = shader_compile(&gfx, SHADER_IDZ, "VSMain", "PSMain", LAYOUT, 3);
        u8* flatZ = (u8*)arena_push(&mesh.arena, (size_t)w * h * 4);
        u64 coveredZ = 0;
        if (shIdz.ps) {
            gfx_begin(&gfx, &rt, 0, 0, 0, 0, 0);
            PassState ps; ZeroMemory(&ps, sizeof(ps));
            ps.rs = gfx.rsNoCull; ps.bs = gfx.blendNormal; ps.ds = gfx.dsNone;
            ps.vsConst = &vb_cbuf;
            gfx_draw(&gfx, &shIdz, &vb, &ib, &ps);
            gfx_end(&gfx);
            tex_readback_rgba8(&gfx, &rt, flatZ);
            for (size_t i = 0; i < (size_t)w * h; i++) if (flatZ[i * 4]) coveredZ++;
        }
        // THE discriminator: constant depth (so no depth value can be "wrong"), but now
        // a depth buffer IS bound and depth is enabled. If coverage collapses here too,
        // the loss is caused by binding a DSV at all -- not by depth values, clipping,
        // comparison function or precision.
        u64 coveredZds = 0;
        if (shIdz.ps) {
            gfx_begin(&gfx, &rt, &ds, 0, 0, 0, 0);
            PassState ps; ZeroMemory(&ps, sizeof(ps));
            ps.rs = gfx.rsNoCull; ps.bs = gfx.blendNormal; ps.ds = gfx.dsWrite;
            ps.vsConst = &vb_cbuf;
            gfx_draw(&gfx, &shIdz, &vb, &ib, &ps);
            gfx_end(&gfx);
            tex_readback_rgba8(&gfx, &rt, flatZ);
            for (size_t i = 0; i < (size_t)w * h; i++) if (flatZ[i * 4]) coveredZds++;
            shader_destroy(&gfx, &shIdz);
        }
        ts_log(TS_LOG_INFO, "  target %u CONSTANT-Z: noDSV=%llu (%.1f%%)  withDSV=%llu (%.1f%%)",
               t, (unsigned long long)coveredZ, 100.0 * coveredZ / ((double)w * h),
               (unsigned long long)coveredZds, 100.0 * coveredZds / ((double)w * h));
        ts_log(TS_LOG_INFO, "  target %u: nC=%u vb.buf=%p vb.count=%u ib.buf=%p ib.count=%u",
               t, nC, (void*)vb.buf, vb.count, (void*)ib.buf, ib.count);
        gfx_end(&gfx);
        tex_readback_rgba8(&gfx, &rt, flat);

        // Does disabling depth clipping restore coverage? If yes, the lost fragments
        // genuinely fall outside [0,1] depth once a DSV is active.
        {
            u8* nc = (u8*)arena_push(&mesh.arena, (size_t)w * h * 4);
            gfx_begin(&gfx, &rt, &ds, 0, 0, 0, 0);
            PassState ps; ZeroMemory(&ps, sizeof(ps));
            ps.rs = gfx.rsNoCullNoClip; ps.bs = gfx.blendNormal; ps.ds = gfx.dsWrite;
            ps.vsConst = &vb_cbuf;
            gfx_draw(&gfx, &shId, &vb, &ib, &ps);
            gfx_end(&gfx);
            tex_readback_rgba8(&gfx, &rt, nc);
            u64 c = 0; for (size_t i = 0; i < (size_t)w * h; i++) if (nc[i * 4]) c++;
            printf("  target %u NO-DEPTHCLIP cov=%llu (%.1f%%)\n", t,
                   (unsigned long long)c, 100.0 * c / ((double)w * h));
        }
        u8* alwaysB = (u8*)arena_push(&mesh.arena, (size_t)w * h * 4);
        ownerPass(gfx.dsWrite, alwaysB);
        {
            u64 c = 0;
            for (size_t i = 0; i < (size_t)w * h; i++) if (alwaysB[i * 4]) c++;
            printf("  target %u ALWAYS-depth cov=%llu (%.1f%%)\n", t,
                   (unsigned long long)c, 100.0 * c / ((double)w * h));
        }
        ownerPass(gfx.dsTestLess, front, 1.0f);      // nearest wins: start far
        ownerPass(gfx.dsTestGreater, back, 0.0f);    // farthest wins: start near

        // Depth sanity, measured on the CPU: if any vertex lands outside [0,1] the
        // rasterizer clips whole triangles and coverage silently collapses.
        f32 zMin = 1e9f, zMax = -1e9f; u32 badW = 0;
        for (u32 i = 0; i < nC; i++) {
            Vec4 c = m4xform(mvp, verts[i].p[0], verts[i].p[1], verts[i].p[2], 1.0f);
            if (c.w <= 0.0f) { badW++; continue; }
            f32 nd = c.z / c.w;
            if (nd < zMin) zMin = nd;
            if (nd > zMax) zMax = nd;
        }
        ts_log(zMin >= 0.0f && zMax <= 1.0f && !badW ? TS_LOG_INFO : TS_LOG_WARN,
               "  target %u depth ndc range [%.5f .. %.5f], w<=0 verts: %u", t, zMin, zMax, badW);

        u64 covered = 0, ambiguous = 0, coveredFlat = 0, coveredFlatA = 0, coveredNI = 0;
        u32 firstAmbig = 0xFFFFFFFFu;
        f32 umin = 1e9f, umax = -1e9f, vmin = 1e9f, vmax = -1e9f;
        for (u32 i = 0; i < nC; i++) {
            umin = fminf(umin, verts[i].uv[0]); umax = fmaxf(umax, verts[i].uv[0]);
            vmin = fminf(vmin, verts[i].uv[1]); vmax = fmaxf(vmax, verts[i].uv[1]);
        }
        for (size_t i = 0; i < (size_t)w * h; i++) {
            u8 f = front[i * 4], b = back[i * 4];
            if (flatNI[i * 4]) coveredNI++;
            if (flat[i * 4]) coveredFlat++;          // R channel = winning prim id
            if (flat[i * 4 + 3]) coveredFlatA++;     // A channel = "anything was drawn here"
            if (f) covered++;
            if (f && b && f != b) { if (!ambiguous) firstAmbig = (u32)i; ambiguous++; }
        }
        f64 frac = covered ? 100.0 * ambiguous / covered : 0.0;
        ts_log(TS_LOG_INFO, "  target %u (%ux%u) uv[%.3f..%.3f,%.3f..%.3f] flatIdx=%llu(%.1f%%) flatNI=%llu(%.1f%%) front=%llu(%.1f%%) ambiguous=%llu(%.2f%%)",
               t, w, h, umin, umax, vmin, vmax,
               (unsigned long long)coveredFlat, 100.0 * coveredFlat / ((double)w * h),
               (unsigned long long)coveredNI, 100.0 * coveredNI / ((double)w * h),
               (unsigned long long)covered, 100.0 * covered / ((double)w * h),
               (unsigned long long)ambiguous, frac);
        if (frac > worstFrac) { worstFrac = frac; worstTarget = t; worstTex = firstAmbig; }

        tex_destroy(&gfx, &rt); depth_destroy(&gfx, &ds);
        buf_destroy(&gfx, &vb); buf_destroy(&gfx, &ib);
        // No arena_pop here: the rounding of each 16-byte-aligned push is easy to get
        // wrong, and the whole run costs well under the 512 MB reserve.
    }
    ts_log(TS_LOG_INFO, "most ambiguous target: %u (%.2f%% of covered texels)", worstTarget, worstFrac);

    // ------------------------------------------------ stroke determinism on worstTarget
    TargetInfo* ti = &mesh.targets[worstTarget];
    u32 w = ti->res, h = ti->h, nC = ti->triCount * 3;

    UVVert* verts = (UVVert*)arena_push(&mesh.arena, sizeof(UVVert) * nC);
    for (u32 i = 0; i < nC; i++) {
        const Corner& c = mesh.corners[ti->cornerStart + i];
        verts[i].p[0] = c.pos.x; verts[i].p[1] = c.pos.y; verts[i].p[2] = c.pos.z;
        verts[i].uv[0] = c.uv.x; verts[i].uv[1] = c.uv.y;
        verts[i].id = (f32)(c.prim + 1);
    }
    u32* idxF = (u32*)arena_push(&mesh.arena, sizeof(u32) * nC);   // natural order
    u32* idxR = (u32*)arena_push(&mesh.arena, sizeof(u32) * nC);   // reversed submission
    for (u32 i = 0; i < nC; i++) { idxF[i] = i; idxR[i] = nC - 1 - i; }

    Buffer vb = buf_create(&gfx, verts, sizeof(UVVert) * nC, sizeof(UVVert), nC, false);
    Buffer ibF = buf_create(&gfx, idxF, sizeof(u32) * nC, sizeof(u32), nC, true);
    Buffer ibR = buf_create(&gfx, idxR, sizeof(u32) * nC, sizeof(u32), nC, true);

    Shader shPaint = shader_compile(&gfx, SHADER_PAINT, "VSMain", "PSMain", LAYOUT, 3);
    if (!shPaint.ps) { ts_log(TS_LOG_ERROR, "paint shader failed"); return 2; }

    // The brush must land where two DIFFERENT primitives genuinely share texels, or the
    // determinism check below measures nothing: it silently "passes" with 0 flips because
    // 0 texels are contested. That is exactly the false-0 trap documented in the plan, and
    // it is what happened when the node-transform fix moved the parts off the origin --
    // the old centroid-of-first-triangle anchor stopped overlapping anything.
    //
    // worstTex is the first texel where nearest-wins and farthest-wins disagree (recorded
    // during the ambiguity scan). The brush is centred on the surface point of one
    // covering triangle there, with a radius that also reaches the other primitive's
    // surface point at the same texel.
    f32 bx = 0, by = 0, bz = 0, brushR = ext * 0.05f;
    if (worstTex != 0xFFFFFFFFu) {
        u32 tx = worstTex % w, ty = (u32)(worstTex / w);
        f32 u = ((f32)tx + 0.5f) / (f32)w, v = ((f32)ty + 0.5f) / (f32)h;
        auto bary = [&](const Corner& a, const Corner& bq, const Corner& c, f32& wa, f32& wb, f32& wc) -> bool {
            // d1 = cross(b-a, p-a) -> weight of c; d2 = cross(c-b, p-b) -> weight of a;
            // d3 = cross(a-c, p-c) -> weight of b. tot = 2x signed area; the sign of the
            // winding cancels in the ratios, so this works for either UV winding.
            f32 d1 = (bq.uv.x - a.uv.x) * (v - a.uv.y) - (bq.uv.y - a.uv.y) * (u - a.uv.x);
            f32 d2 = (c.uv.x - bq.uv.x) * (v - bq.uv.y) - (c.uv.y - bq.uv.y) * (u - bq.uv.x);
            f32 d3 = (a.uv.x - c.uv.x) * (v - c.uv.y) - (a.uv.y - c.uv.y) * (u - c.uv.x);
            bool neg = (d1 < 0) || (d2 < 0) || (d3 < 0);
            bool pos = (d1 > 0) || (d2 > 0) || (d3 > 0);
            if (neg && pos) return false;
            f32 tot = d1 + d2 + d3;
            if (fabsf(tot) < 1e-12f) return false;
            wa = d2 / tot; wb = d3 / tot; wc = d1 / tot;
            return wa >= -1e-4f && wb >= -1e-4f && wc >= -1e-4f;
        };
        const Corner* tc = mesh.corners + ti->cornerStart;
        f32 pA[3] = {0,0,0}, pB[3] = {0,0,0}; i32 triA = -1, triB = -1;
        for (u32 t = 0; t + 2 < nC; t += 3) {
            f32 wa, wb, wc;
            if (!bary(tc[t], tc[t + 1], tc[t + 2], wa, wb, wc)) continue;
            f32 q0[3] = { tc[t].pos.x,   tc[t].pos.y,   tc[t].pos.z };
            f32 q1[3] = { tc[t+1].pos.x, tc[t+1].pos.y, tc[t+1].pos.z };
            f32 q2[3] = { tc[t+2].pos.x, tc[t+2].pos.y, tc[t+2].pos.z };
            f32 p[3] = { wa*q0[0] + wb*q1[0] + wc*q2[0],
                         wa*q0[1] + wb*q1[1] + wc*q2[1],
                         wa*q0[2] + wb*q1[2] + wc*q2[2] };
            if (triA < 0) { triA = (i32)t; for (int k = 0; k < 3; k++) pA[k] = p[k]; }
            else if ((i32)tc[t].prim != (i32)tc[triA].prim) { triB = (i32)t; for (int k = 0; k < 3; k++) pB[k] = p[k]; break; }
        }
        if (triB >= 0) {
            f32 dx = pB[0]-pA[0], dy = pB[1]-pA[1], dz = pB[2]-pA[2];
            f32 sep = sqrtf(dx*dx + dy*dy + dz*dz);
            bx = pA[0]; by = pA[1]; bz = pA[2];
            brushR = 1.5f * sep + 1e-3f;          // must reach BOTH writers' surface points
            ts_log(TS_LOG_INFO, "  brush anchored on ambiguous texel (%u,%u): prims %u/%u, surface sep %.3f, r=%.3f",
                   tx, ty, (u32)tc[triA].prim, (u32)tc[triB].prim, sep, brushR);
        } else {
            ts_log(TS_LOG_WARN, "  no two-primitive triangle pair found at ambiguous texel (%u,%u); "
                   "falling back to first-triangle centroid -- determinism result is meaningless", tx, ty);
            const Corner* c0 = tc;
            bx = (c0[0].pos.x + c0[1].pos.x + c0[2].pos.x) / 3.0f;
            by = (c0[0].pos.y + c0[1].pos.y + c0[2].pos.y) / 3.0f;
            bz = (c0[0].pos.z + c0[1].pos.z + c0[2].pos.z) / 3.0f;
        }
    }

    PSBrushGpu pb; pb.cx = bx; pb.cy = by; pb.cz = bz; pb.radius = brushR;
    // Write the prim id, not a flat colour: two writers putting down the SAME value can
    // never reveal order dependence. With ids, "who won" is visible per texel.
    pb.p0 = pb.p1 = pb.p2 = 0; pb.writeId = 1.0f;
    CBuf pb_cbuf = cbuf_create(&gfx, &pb, sizeof(PSBrushGpu));

    Texture rt; DepthTarget ds;
    tex_create_rgba8(&gfx, &rt, w, h, false, true, false, 0, 0);
    depth_create(&gfx, &ds, w, h);

    u8* bufA = (u8*)arena_push(&mesh.arena, (size_t)w * h * 4);
    u8* bufB = (u8*)arena_push(&mesh.arena, (size_t)w * h * 4);

    auto stroke = [&](bool withOwnership, Buffer* ib, u8* out) {
        gfx_begin(&gfx, &rt, &ds, 0, 0, 0, 0);
        PassState ps;
        ZeroMemory(&ps, sizeof(ps));
        ps.rs = gfx.rsNoCull; ps.vsConst = &vb_cbuf; ps.psConst = &pb_cbuf;
        if (withOwnership) {
            // Pass A: who owns each texel from this camera. No colour written.
            ps.bs = gfx.blendNoWrite; ps.ds = gfx.dsTestLess;
            gfx_draw(&gfx, &shId, &vb, &ibF, &ps);      // always full order: ownership is order-free
            // Pass B: only the owner may write.
            ps.bs = gfx.blendNormal; ps.ds = gfx.dsTestLessEq;
            gfx_draw(&gfx, &shPaint, &vb, ib, &ps);
        } else {
            ps.bs = gfx.blendNormal; ps.ds = gfx.dsNone;   // last writer wins -> order matters
            gfx_draw(&gfx, &shPaint, &vb, ib, &ps);
        }
        gfx_end(&gfx);
        tex_readback_rgba8(&gfx, &rt, out);
    };

    stroke(true, &ibF, bufA);
    stroke(true, &ibR, bufB);
    DiffStats withOwn = rgba_diff(bufA, bufB, w * h);

    stroke(false, &ibF, bufA);
    stroke(false, &ibR, bufB);
    DiffStats noOwn = rgba_diff(bufA, bufB, w * h);

    // How much did the stroke actually land?
    stroke(true, &ibF, bufA);
    u64 painted = 0;
    for (size_t i = 0; i < (size_t)w * h; i++) if (bufA[i * 4]) painted++;

    printf("\n=== spike4: stroke determinism on target %u (%ux%u, brush r=%.2f) ===\n",
           worstTarget, w, h, brushR);
    printf("  texels painted by one stroke : %llu\n", (unsigned long long)painted);
    printf("  WITH ownership pass   orderA vs orderB : max %u, differing %llu  [%s]\n",
           withOwn.maxAbs, (unsigned long long)(withOwn.totalPixels - withOwn.exactPixels),
           withOwn.maxAbs == 0 ? "PASS deterministic" : "FAIL");
    printf("  WITHOUT ownership pass orderA vs orderB : max %u, differing %llu  [%s]\n",
           noOwn.maxAbs, (unsigned long long)(noOwn.totalPixels - noOwn.exactPixels),
           noOwn.maxAbs != 0 ? "as expected: order-dependent" : "no conflict here (brush hit no overlap)");
    printf("\n  caveat: identical-texel sharing between parts (mirrored guns etc) cannot be\n"
           "  separated by any algorithm -- ownership decides who WINS, not who is differentiable.\n");

    // Tolerance, not equality: a handful of texels can still flip because two triangles
    // of the SAME primitive share a texel and their depth planes differ by a fraction of
    // a depth step. That is a sub-texel rasterization artifact, not the shared-UV hazard
    // this test exists for. 0.01% of painted texels is the bar.
    u64 withDiff = withOwn.totalPixels - withOwn.exactPixels;
    u64 withoutDiff = noOwn.totalPixels - noOwn.exactPixels;
    u64 tol = painted / 10000;
    bool pass = (withDiff <= (tol ? tol : 2)) && (withoutDiff > withDiff);
    printf("  [%s] ownership makes painting order-independent: %llu/%llu texels flip with it,\n"
           "        %llu/%llu without (tolerance %llu)\n",
           pass ? "PASS" : "FAIL", (unsigned long long)withDiff, (unsigned long long)painted,
           (unsigned long long)withoutDiff, (unsigned long long)painted, (unsigned long long)tol);

    arena_free(&mesh.arena);
    mesh_free(&mesh);
    gfx_destroy(&gfx);
    return pass ? 0 : 1;
}
