// probe_cull -- settles the D3D winding convention EMPIRICALLY for the beauty pass.
//
// probe_winding measured that 129,824/129,839 V-12D triangles wind CCW around their
// stored normals (the glTF spec convention: front face = the side the normal points
// out of). The beauty pass renders with rsCull = CULL_BACK over a rasterizer desc that
// was ZeroMemory'd, i.e. FrontCounterClockwise = FALSE, which under D3D defaults makes
// CLOCKWISE-on-screen the front face. If that is true, every spec-wound face is culled
// from its own outside and the model renders inside-out -- looking at the wing from
// above shows the far/bottom skin, while two-sided BVH picking still hits the top:
// paint lands on the invisible outside and the user sees the mark "inside".
//
// This probe draws two triangles with the EXACT beauty-pass states (rsCull + dsTestLess
// + the same lookAt/perspective math as cam_update):
//   left  = CCW seen from the eye, geometric normal toward the eye (glTF-spec front)
//   right = CW  seen from the eye, geometric normal away from the eye
// and reads back which side produced pixels. Run with rsNoCull as the control.
//
// Run: build/probe_cull.exe        (headless, no window, offscreen 128x128 target)

#include "../src/core/ts_core.h"
#include "../src/core/ts_m4.h"
#include "../src/gfx/ts_d3d.h"
#include <stdio.h>

struct CVert { f32 pos[3]; };

static const char* SH =
    "cbuffer CB : register(b0) { float4x4 viewProj; };\n"
    "struct VIn { float3 pos : POSITION; };\n"
    "struct PIn { float4 clip : SV_POSITION; };\n"
    "PIn VSMain(VIn i) { PIn o; o.clip = mul(float4(i.pos, 1.0), viewProj); return o; }\n"
    "float4 PSMain(PIn i) : SV_TARGET {\n"
    "    return i.clip.x < 64.0 ? float4(1, 0, 0, 1) : float4(0, 1, 0, 1);\n"
    "}\n";

static const D3D11_INPUT_ELEMENT_DESC LAYOUT[] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
};

int main() {
    Gfx g;
    if (!gfx_create(&g, false, -1)) { printf("gfx_create FAILED\n"); return 2; }
    gfx_report(&g);

    Texture rt;
    if (!tex_create_rgba8(&g, &rt, 128, 128, false, true, false, 0, 0)) { printf("rt FAILED\n"); return 2; }
    DepthTarget ds;
    if (!depth_create(&g, &ds, 128, 128)) { printf("ds FAILED\n"); return 2; }

    // Same camera math as cam_update: RH lookAt + perspective, viewProj = view * proj.
    Vec3 eye = v3(0, 0, 5);
    M4 view = m4lookAt(eye, v3(0, 0, 0), v3(0, 1, 0));
    M4 proj = m4perspective(0.8f, 1.0f, 0.05f, 40.0f);
    M4 vp = m4mul(view, proj);
    CBuf cb = cbuf_create_immutable(&g, &vp, sizeof(vp));

    // Left triangle: CCW seen from +z (cross(b-a, c-a) = +z, toward the eye) = glTF front.
    // Right triangle: reversed winding (normal -z, away from the eye).
    CVert verts[6] = {
        { { -1.6f, -0.5f, 0.0f } }, { { -0.6f, -0.5f, 0.0f } }, { { -1.1f, 0.5f, 0.0f } },
        { {  0.6f, -0.5f, 0.0f } }, { {  1.1f,  0.5f, 0.0f } }, { {  1.6f, -0.5f, 0.0f } },
    };
    Buffer vb = buf_create(&g, verts, sizeof(verts), sizeof(CVert), 6, false);
    Shader sh = shader_compile(&g, SH, "VSMain", "PSMain", LAYOUT, 1);
    if (!sh.ps) { printf("shader FAILED\n"); return 2; }

    for (int mode = 0; mode < 2; mode++) {
        const bool cull = (mode == 0);
        g.ctx->OMSetRenderTargets(1, &rt.rtv, ds.dsv);
        const float bg[4] = { 0, 0, 0, 0 };
        g.ctx->ClearRenderTargetView(rt.rtv, bg);
        g.ctx->ClearDepthStencilView(ds.dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
        D3D11_VIEWPORT vp2; ZeroMemory(&vp2, sizeof(vp2));
        vp2.Width = 128; vp2.Height = 128; vp2.MaxDepth = 1.0f;
        g.ctx->RSSetViewports(1, &vp2);
        D3D11_RECT full = { 0, 0, 128, 128 };
        g.ctx->RSSetScissorRects(1, &full);

        PassState ps; ZeroMemory(&ps, sizeof(ps));
        ps.rs = cull ? g.rsCull : g.rsNoCull;   // EXACT beauty-pass rasterizer state
        ps.bs = g.blendNormal;
        ps.ds = g.dsTestLess;                   // EXACT beauty-pass depth state
        ps.vsConst = &cb;
        gfx_draw(&g, &sh, &vb, 0, &ps);
        gfx_end(&g);

        static u8 px[128 * 128 * 4];
        if (!tex_readback_rgba8(&g, &rt, px)) { printf("readback FAILED\n"); return 2; }
        u32 red = 0, green = 0;
        for (int y = 0; y < 128; y++)
            for (int x = 0; x < 128; x++) {
                const u8* p = px + ((size_t)y * 128 + x) * 4;
                if (p[0] > 128 && p[1] < 64) red++;
                else if (p[1] > 128 && p[0] < 64) green++;
            }
        printf("%-8s : left CCW-toward-eye (glTF-spec front) = %5u px | right CW-away (spec back) = %5u px\n",
               cull ? "rsCull" : "rsNoCull", red, green);
    }

    printf("\nverdict: if under rsCull the LEFT (spec-front) triangle is 0 px while the RIGHT\n"
           "survives, the beauty pass culls every spec-wound face from its own outside and the\n"
           "model renders inside-out: paint lands on the picked near face but the user is\n"
           "looking at the far face -- 'clicked outside, painted inside'.\n");
    return 0;
}
