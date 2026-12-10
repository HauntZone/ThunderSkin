// M0 spike 2 -- colour byte fidelity, and whether anything silently gamma-converts.
//
// The whole non-destructive story depends on one property: a texel we never touched
// must come out of the pipeline byte-identical to the input file. If any stage does an
// implicit sRGB<->linear conversion, every export is "modified", diffs are meaningless,
// and re-exporting a downloaded skin changes its colours.
//
// This is a real risk on this target: D3D11 applies gamma correction automatically for
// *_UNORM_SRGB resources on sample and on write. The plan is to keep the entire paint
// chain in *encoded byte space* (plain UNORM), so a brush colour is the byte value the
// user picked. This spike proves that choice holds, and measures what would happen if
// we used the SRGB formats instead.
//
// Run: build/spike2.exe [path.glb]

#include "../src/core/ts_core.h"
#include "../src/gfx/ts_d3d.h"
#include "../src/model/ts_mesh.h"
#include "../src/tex/ts_encode.h"
#include "../vendor/stb_image.h"   // implementation lives in src/tex/ts_stb.cpp

// Fullscreen triangle from SV_VertexID: no vertex buffer needed.
static const char* SHADER_BLIT =
"struct PIn { float4 clip : SV_POSITION; float2 uv : TEXCOORD0; };\n"
"PIn VSMain(uint id : SV_VertexID) {\n"
"    PIn o;\n"
"    float2 uv = float2(float((id << 1) & 2), float(id & 2));\n"
"    // D3D maps NDC y=+1 to row 0, so the same flip the paint shader uses is needed\n"
"    // here or the blit comes out vertically inverted. Kept identical on purpose:\n"
"    // blit and paint must agree on which texture row is row 0.\n"
"    o.clip = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);\n"
"    o.uv = uv;\n"
"    return o;\n"
"}\n"
"Texture2D tex : register(t0);\n"
"SamplerState samp : register(s0);\n"
"float4 PSMain(PIn i) : SV_TARGET { return tex.Sample(samp, i.uv); }\n";

// The spike draws directly on the context: the paint-pass API in ts_d3d is built
// around vertex buffers with an input layout, which a vertex-ID-only blit does not have.
static void blit(Gfx* g, ID3D11ShaderResourceView* srv, Texture* rt, const Shader* sh) {
    g->ctx->OMSetRenderTargets(1, &rt->rtv, 0);
    float clear[4] = { 0, 0, 0, 0 };
    g->ctx->ClearRenderTargetView(rt->rtv, clear);
    D3D11_VIEWPORT vp;
    ZeroMemory(&vp, sizeof(vp));
    vp.Width = (float)rt->w; vp.Height = (float)rt->h; vp.MaxDepth = 1.0f;
    g->ctx->RSSetViewports(1, &vp);
    g->ctx->RSSetState(g->rsNoCull);
    g->ctx->IASetInputLayout(0);
    g->ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g->ctx->VSSetShader(sh->vs, 0, 0);
    g->ctx->PSSetShader(sh->ps, 0, 0);
    g->ctx->PSSetShaderResources(0, 1, &srv);
    g->ctx->PSSetSamplers(0, 1, &g->samplerPoint);
    g->ctx->OMSetBlendState(g->blendNormal, 0, 0xffffffff);
    g->ctx->OMSetDepthStencilState(g->dsNone, 0);
    g->ctx->Draw(3, 0);
    ID3D11ShaderResourceView* null0 = 0;
    g->ctx->PSSetShaderResources(0, 1, &null0);   // avoid a live-bound-as-read hazard
    ID3D11RenderTargetView* nullRt = 0;
    g->ctx->OMSetRenderTargets(1, &nullRt, 0);
    g->ctx->Flush();
}

// Compares assuming the readback is vertically inverted. If direct comparison fails
// but this one is exact, the bug is the row-0 convention, not the pipeline.
static DiffStats rgba_diff_flipped(const u8* src, const u8* got, u32 w, u32 h) {
    u32 maxAbs = 0; f64 mean = 0; u64 exact = 0;
    for (u32 y = 0; y < h; y++) {
        const u8* a = src + ((size_t)y * w) * 4;
        const u8* b = got + ((size_t)(h - 1 - y) * w) * 4;
        for (u32 x = 0; x < w; x++) {
            const u8* pa = a + x * 4; const u8* pb = b + x * 4;
            bool e = true;
            for (int c = 0; c < 4; c++) {
                i32 d = (i32)pa[c] - (i32)pb[c];
                if (d) e = false;
                u32 ad = (u32)(d < 0 ? -d : d);
                if (ad > maxAbs) maxAbs = ad;
                mean += ad;
            }
            if (e) exact++;
        }
    }
    DiffStats s; s.maxAbs = maxAbs; s.meanAbs = mean / ((f64)w * h * 4); s.exactPixels = exact;
    s.totalPixels = (u64)w * h; s.psnr = 0;
    return s;
}

int main(int argc, char** argv) {
    const char* path = (argc > 1) ? argv[1] : "samples/122_三_机.glb";

    Gfx gfx;
    if (!gfx_create(&gfx, false)) return 2;
    gfx_report(&gfx);

    MeshDB mesh;
    if (!mesh_load_glb(&mesh, path)) return 2;
    if (mesh.targetCount == 0) { ts_log(TS_LOG_ERROR, "no targets"); return 2; }

    u32 best = 0;
    for (u32 i = 1; i < mesh.targetCount; i++) if (mesh.targets[i].res > mesh.targets[best].res) best = i;
    TargetInfo* ti = &mesh.targets[best];
    u32 w = ti->res, h = ti->h;

    int sw = 0, sh = 0, sc = 0;
    stbi_uc* src = stbi_load_from_memory(ti->imgMem, (int)ti->imgSize, &sw, &sh, &sc, 4);
    if (!src) { ts_log(TS_LOG_ERROR, "decoding embedded image for target %u failed", best); return 2; }
    ts_log(TS_LOG_INFO, "target %u = %ux%u, source decoded %dx%d ch=%d", best, w, h, sw, sh, sc);

    Shader blitSh = shader_compile(&gfx, SHADER_BLIT, "VSMain", "PSMain", 0, 0);
    if (!blitSh.ps) { ts_log(TS_LOG_ERROR, "blit shader failed"); return 2; }

    Texture rt;
    if (!tex_create_rgba8(&gfx, &rt, w, h, false, true, false, 0, 0)) return 2;
    u8* readbuf = (u8*)arena_push(&mesh.arena, (size_t)w * h * 4);

    printf("\n=== spike2: byte fidelity through the GPU chain (%ux%u) ===\n", w, h);

    // --- case A: plain UNORM in, plain UNORM out. Expect zero difference.
    Texture tA;
    if (!tex_create_rgba8(&gfx, &tA, w, h, false, false, false, (const u8*)src, w * 4)) return 2;
    blit(&gfx, tA.srv, &rt, &blitSh);
    tex_readback_rgba8(&gfx, &rt, readbuf);
    DiffStats dA = rgba_diff((const u8*)src, readbuf, w * h);
    printf("  A) UNORM -> RT -> readback : max %u, mean %.4f, exact %.2f%%   [%s]\n",
           dA.maxAbs, dA.meanAbs, 100.0 * dA.exactPixels / dA.totalPixels,
           dA.maxAbs == 0 ? "PASS" : "FAIL");
    if (dA.maxAbs != 0) {
        DiffStats af = rgba_diff_flipped((const u8*)src, readbuf, w, h);
        printf("     ^ flipped-row compare: max %u, exact %.2f%%  %s\n", af.maxAbs,
               100.0 * af.exactPixels / af.totalPixels,
               af.maxAbs == 0 ? "=> row-0 convention is inverted, pipeline itself is clean"
                              : "=> not a simple flip: real conversion happening");
    }

    // --- case B: same, but uploaded as an SRGB resource. Sampling will linearise.
    Texture tB;
    if (!tex_create_rgba8(&gfx, &tB, w, h, true, false, false, (const u8*)src, w * 4)) return 2;
    blit(&gfx, tB.srv, &rt, &blitSh);
    tex_readback_rgba8(&gfx, &rt, readbuf);
    DiffStats dB = rgba_diff((const u8*)src, readbuf, w * h);
    printf("  B) SRGB src -> UNORM RT    : max %u, mean %.3f, exact %.2f%%   (this is the trap: silently shifted)\n",
           dB.maxAbs, dB.meanAbs, 100.0 * dB.exactPixels / dB.totalPixels);

    // --- case C: UNORM src -> SRGB RT. Writes get encoded, so readback differs again.
    Texture rtC;
    if (!tex_create_rgba8(&gfx, &rtC, w, h, true, true, false, 0, 0)) return 2;
    blit(&gfx, tA.srv, &rtC, &blitSh);
    tex_readback_rgba8(&gfx, &rtC, readbuf);
    DiffStats dC = rgba_diff((const u8*)src, readbuf, w * h);
    printf("  C) UNORM src -> SRGB RT    : max %u, mean %.3f, exact %.2f%%\n",
           dC.maxAbs, dC.meanAbs, 100.0 * dC.exactPixels / dC.totalPixels);

    // --- case D: CPU round trip (no GPU at all) as the control.
    DiffStats dD = rgba_diff((const u8*)src, (const u8*)src, w * h);
    printf("  D) control (no GPU)        : max %u   [%s]\n", dD.maxAbs, dD.maxAbs == 0 ? "PASS" : "FAIL");

    bool ok = (dA.maxAbs == 0);
    printf("\n  [%s] paint chain can stay in encoded byte space\n", ok ? "PASS" : "FAIL");
    if (!ok) printf("  -> investigate before writing any paint code: non-destructive export is impossible otherwise\n");
    printf("  note: B/C show that _SRGB formats must NOT be used for paint targets.\n");

    tex_destroy(&gfx, &rtC);
    tex_destroy(&gfx, &tB);
    tex_destroy(&gfx, &tA);
    tex_destroy(&gfx, &rt);
    shader_destroy(&gfx, &blitSh);
    stbi_image_free(src);
    mesh_free(&mesh);
    gfx_destroy(&gfx);
    return ok ? 0 : 1;
}
