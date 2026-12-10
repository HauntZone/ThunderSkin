// M0 spike 1 -- does the UV-space paint pass cover the atlas it should?
//
// Why this is first: the GLB's UV triangles have *mixed* winding (measured
// 44,733 CW vs 13,770 CCW on the body map). If the paint pass culls back faces,
// roughly a quarter of the atlas is silently never painted -- a failure mode that
// is invisible in the viewport (you just see "some spots take paint, others
// don't") and would poison every later feature. So we rasterize the whole map
// into a texture with culling off and on, and compare against an independent
// CPU rasterizer that counts covered texels directly.
//
// Pass condition:
//   cpuStrict <= gpuNoCull <= cpuLoose      (rasterizers agree)
//   gpuCull   <  gpuNoCull                  (confirms mixed winding => must disable culling)
//
// Run: build/spike1.exe [path.glb]

#include "../src/core/ts_core.h"
#include "../src/gfx/ts_d3d.h"
#include "../src/model/ts_mesh.h"
#include <math.h>

static const char* SHADER_UV =
"struct VIn { float3 pos : POSITION; float2 uv : TEXCOORD0; };\n"
"struct PIn { float4 clip : SV_POSITION; float3 pos : TEXCOORD0; float2 uv : TEXCOORD1; };\n"
"PIn VSMain(VIn i) {\n"
"    PIn o;\n"
"    // u -> NDC x, v -> NDC y with a flip so v=0 is row 0 (top), matching the\n"
"    // row order of DDS/TGA. z is constant because this test has no depth.\n"
"    o.clip = float4(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0, 0.5, 1.0);\n"
"    o.pos = i.pos; o.uv = i.uv;\n"
"    return o;\n"
"}\n"
"float4 PSMain(PIn i) : SV_TARGET { return float4(1, 1, 1, 1); }\n";

// ------------------------------------------------------------- CPU rasterizer

struct RasterStats {
    u64 strict;   // pixel center inside all three edges
    u64 loose;    // pixel center within 1 texel of every edge (dilated triangle)
};

static void raster_count(const Corner* corners, u32 triCount, u32 w, u32 h, u8* mark, RasterStats* out) {
    out->strict = 0; out->loose = 0;
    for (u32 t = 0; t < triCount; t++) {
        const Corner* c = corners + t * 3;
        f32 x[3], y[3];
        for (int i = 0; i < 3; i++) { x[i] = c[i].uv.x * (f32)w; y[i] = c[i].uv.y * (f32)h; }

        f32 area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
        if (fabsf(area) < 1e-8f) continue;
        // normalize so that all edge functions are >= 0 inside, regardless of winding
        f32 sign = area < 0 ? -1.0f : 1.0f;

        i32 minx = (i32)floorf(fminf(fminf(x[0], x[1]), x[2]));
        i32 maxx = (i32)ceilf(fmaxf(fmaxf(x[0], x[1]), x[2]));
        i32 miny = (i32)floorf(fminf(fminf(y[0], y[1]), y[2]));
        i32 maxy = (i32)ceilf(fmaxf(fmaxf(y[0], y[1]), y[2]));
        if (minx < 0) minx = 0;
        if (miny < 0) miny = 0;
        if (maxx > (i32)w - 1) maxx = (i32)w - 1;
        if (maxy > (i32)h - 1) maxy = (i32)h - 1;

        // edge lengths, for converting edge-function value -> texel distance
        f32 elen[3];
        for (int i = 0; i < 3; i++) {
            int a = i, b = (i + 1) % 3;
            elen[i] = sqrtf((x[b] - x[a]) * (x[b] - x[a]) + (y[b] - y[a]) * (y[b] - y[a]));
        }

        for (i32 py = miny; py <= maxy; py++) {
            for (i32 px = minx; px <= maxx; px++) {
                f32 pxc = (f32)px + 0.5f, pyc = (f32)py + 0.5f;
                bool strict = true, loose = true;
                for (int i = 0; i < 3; i++) {
                    int a = i, b = (i + 1) % 3;
                    // e = 2 * signed area of the sub-triangle, so the texel distance
                    // from the pixel center to edge i is e / |edge_i|.
                    f32 e = sign * ((x[b] - x[a]) * (pyc - y[a]) - (y[b] - y[a]) * (pxc - x[a]));
                    if (e < 0.0f) strict = false;
                    if (e < -elen[i]) loose = false;
                    if (!strict && !loose) break;
                }
                if (!strict && !loose) continue;
                size_t idx = (size_t)py * w + px;
                if (strict && !(mark[idx] & 1)) { mark[idx] |= 1; out->strict++; }
                if (loose && !(mark[idx] & 2))  { mark[idx] |= 2; out->loose++; }
            }
        }
    }
}

// Count of distinct texels touched at all (strict or dilated-only).
static u64 mark_total(const u8* mark, size_t n) {
    u64 c = 0;
    for (size_t i = 0; i < n; i++) if (mark[i]) c++;
    return c;
}

// ------------------------------------------------------------------ GPU path

static u64 gpu_covered(Gfx* g, u32 w, u32 h, const Buffer* vb, const Buffer* ib,
                       const Shader* sh, bool cull, Texture* rt, u8* readbuf) {
    gfx_begin(g, rt, 0, 0, 0, 0, 0);
    gfx_draw_triangles(g, vb, ib, sh, cull, false, false);
    gfx_end(g);
    if (!tex_readback_rgba8(g, rt, readbuf)) return 0;
    return tex_count_covered(readbuf, w, h, 0);
}

int main(int argc, char** argv) {
    const char* path = (argc > 1) ? argv[1] : "samples/122_三_机.glb";

    Gfx gfx;
    if (!gfx_create(&gfx, false)) { ts_log(TS_LOG_ERROR, "no D3D11 device"); return 2; }
    gfx_report(&gfx);

    MeshDB mesh;
    if (!mesh_load_glb(&mesh, path)) { ts_log(TS_LOG_ERROR, "load failed"); return 2; }
    mesh_report(&mesh);

    if (mesh.targetCount == 0) { ts_log(TS_LOG_ERROR, "no paint targets found"); return 2; }

    // Pick the biggest target (the 2048^2 body map on the sample model).
    u32 best = 0;
    for (u32 i = 1; i < mesh.targetCount; i++) if (mesh.targets[i].res > mesh.targets[best].res) best = i;
    TargetInfo* ti = &mesh.targets[best];
    u32 w = ti->res, h = ti->h;
    ts_log(TS_LOG_INFO, "--- testing target %u: %ux%u, %u triangles", best, w, h, ti->triCount);

    // Interleave (pos, uv) for just this target's corners.
    struct UVVert { f32 p[3]; f32 uv[2]; };
    u32 nC = ti->triCount * 3;
    UVVert* verts = (UVVert*)arena_push(&mesh.arena, sizeof(UVVert) * nC);
    for (u32 i = 0; i < nC; i++) {
        const Corner& c = mesh.corners[ti->cornerStart + i];
        verts[i].p[0] = c.pos.x; verts[i].p[1] = c.pos.y; verts[i].p[2] = c.pos.z;
        verts[i].uv[0] = c.uv.x; verts[i].uv[1] = c.uv.y;
    }
    Buffer vb = buf_create(&gfx, verts, sizeof(UVVert) * nC, sizeof(UVVert), nC, false);
    Buffer ib; ZeroMemory(&ib, sizeof(ib));   // non-indexed: corners already in triangle order

    D3D11_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD",   0, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    Shader sh = shader_compile(&gfx, SHADER_UV, "VSMain", "PSMain", layout, 2);
    if (!sh.ps) { ts_log(TS_LOG_ERROR, "shader compile failed"); return 2; }

    Texture rt;
    if (!tex_create_rgba8(&gfx, &rt, w, h, false, true, false, 0, 0)) return 2;
    u8* readbuf = (u8*)arena_push(&mesh.arena, (size_t)w * h * 4);

    u64 gpuNoCull = gpu_covered(&gfx, w, h, &vb, &ib, &sh, false, &rt, readbuf);
    u64 gpuCull   = gpu_covered(&gfx, w, h, &vb, &ib, &sh, true,  &rt, readbuf);

    // CPU oracle over the same corner list.
    u8* mark = (u8*)arena_push(&mesh.arena, (size_t)w * h);
    ZeroMemory(mark, (size_t)w * h);
    RasterStats rs;
    raster_count(mesh.corners + ti->cornerStart, ti->triCount, w, h, mark, &rs);
    u64 cpuAny = mark_total(mark, (size_t)w * h);

    size_t total = (size_t)w * h;
    printf("\n=== spike1: atlas coverage on target %u (%ux%u) ===\n", best, w, h);
    printf("  triangles                 : %u\n", ti->triCount);
    printf("  CPU strict (centers)      : %llu  (%.2f%%)\n", (unsigned long long)rs.strict, 100.0 * rs.strict / total);
    printf("  CPU dilated union         : %llu  (%.2f%%)\n", (unsigned long long)cpuAny,   100.0 * cpuAny / total);
    printf("  GPU cull OFF              : %llu  (%.2f%%)\n", (unsigned long long)gpuNoCull, 100.0 * gpuNoCull / total);
    printf("  GPU cull ON               : %llu  (%.2f%%)\n", (unsigned long long)gpuCull,   100.0 * gpuCull / total);
    printf("  lost to culling           : %.1f%%\n", gpuNoCull ? 100.0 * (1.0 - (f64)gpuCull / gpuNoCull) : 0.0);

    // The hardware applies the top-left fill rule, so it legitimately covers slightly FEWER
    // boundary texels than a CPU test that counts "center inside all three edges". Compare
    // with a tolerance and require the GPU result to sit inside the dilated envelope.
    f64 agree = rs.strict ? (f64)gpuNoCull / (f64)rs.strict : 0.0;
    bool bracket = (agree > 0.995) && (gpuNoCull <= cpuAny);
    bool mixed   = gpuNoCull > 0 && gpuCull < gpuNoCull;
    printf("\n  [%.4f agreement] rasterizer match (cpu centers vs gpu top-left)\n", agree);
    printf("  [%s] GPU rasterizer is trustworthy\n", bracket ? "PASS" : "FAIL");
    printf("  [%s] mixed UV winding -> paint pass MUST disable culling (%.1f%% would be lost)\n",
           mixed ? "PASS" : "WARN", gpuNoCull ? 100.0 * (1.0 - (f64)gpuCull / gpuNoCull) : 0.0);

    // Separate question: is the *geometry* consistently oriented? If yes, the beauty pass
    // (positions -> camera, not UV) can cull back faces normally.
    u64 faceFwd = 0, faceBack = 0, faceFlat = 0;
    for (u32 t = 0; t < ti->triCount; t++) {
        const Corner* c = mesh.corners + ti->cornerStart + t * 3;
        Vec3 fn = v3cross(v3sub(c[1].pos, c[0].pos), v3sub(c[2].pos, c[0].pos));
        Vec3 vn = v3((c[0].nrm.x + c[1].nrm.x + c[2].nrm.x) / 3.0f,
                     (c[0].nrm.y + c[1].nrm.y + c[2].nrm.y) / 3.0f,
                     (c[0].nrm.z + c[1].nrm.z + c[2].nrm.z) / 3.0f);
        f32 d = v3dot(fn, vn);
        if (d > 1e-7f) faceFwd++; else if (d < -1e-7f) faceBack++; else faceFlat++;
    }
    printf("  [%s] geometry winding vs vertex normals: %llu forward / %llu back / %llu flat\n",
           faceBack == 0 ? "PASS" : "WARN", (unsigned long long)faceFwd,
           (unsigned long long)faceBack, (unsigned long long)faceFlat);
    printf("        (forward-dominant means the UV winding is inverted relative to the mesh,\n"
           "         which is exactly why the paint pass cannot cull)\n");

    tex_destroy(&gfx, &rt);
    shader_destroy(&gfx, &sh);
    buf_destroy(&gfx, &vb);
    mesh_free(&mesh);
    gfx_destroy(&gfx);
    return bracket ? 0 : 1;
}
