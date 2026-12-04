// NK_IMPLEMENTATION must be set before the first include of nuklear.h in this TU;
// the shared configuration lives in ts_nk_config.h.
#define NK_IMPLEMENTATION

#include "ts_nk_d3d11.h"
#include "../app/ts_window.h"
#include <stdlib.h>

// Matches nk_draw_vertex exactly: position(2f) uv(2f) color(4u8) = 20 bytes.
struct NkVert { f32 x, y, u, v; u8 r, g, b, a; };

struct NkOrtho { M4 m; };

static const char* NK_SHADER =
"cbuffer Ortho : register(b0) { float4x4 ortho; };\n"
"struct VIn { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
"struct PIn { float4 clip : SV_POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
"PIn VSMain(VIn i) {\n"
"    PIn o;\n"
"    o.clip = mul(float4(i.pos.x, i.pos.y, 0.0, 1.0), ortho);\n"
"    o.uv = i.uv; o.col = i.col;\n"
"    return o;\n"
"}\n"
"Texture2D tex : register(t0);\n"
"SamplerState samp : register(s0);\n"
"float4 PSMain(PIn i) : SV_TARGET { return tex.Sample(samp, i.uv) * i.col; }\n";

static const D3D11_INPUT_ELEMENT_DESC NKLAYOUT[] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 8,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM,     0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
};

bool nkd3d_init(NkD3D11* n, Gfx* g, f32 fontPixelHeight) {
    ZeroMemory(n, sizeof(*n));
    n->gfx = g;
    n->ctx = (struct nk_context*)malloc(sizeof(struct nk_context));
    n->atlas = (struct nk_font_atlas*)malloc(sizeof(struct nk_font_atlas));
    if (!n->ctx || !n->atlas) return false;

    // Real TrueType first. Nuklear's built-in face is a procedural bitmap-style font with
    // no hinting or anti-aliasing, which is what made the panel read as pixelated.
    // Candidates are ordered so a plain .ttf wins; .ttc collections may fail in
    // stb_truetype, and that is fine because they are only needed for CJK labels.
    static const char* kFonts[] = {
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\tahoma.ttf",
        "C:\\Windows\\Fonts\\verdana.ttf",
        "C:\\Windows\\Fonts\\msyh.ttc",      // carries CJK glyphs if it loads
    };

    nk_font_atlas_init_default(n->atlas);
    nk_font_atlas_begin(n->atlas);
    n->font = 0;
    for (int i = 0; i < (int)(sizeof(kFonts) / sizeof(kFonts[0])) && !n->font; i++) {
        if (GetFileAttributesA(kFonts[i]) == INVALID_FILE_ATTRIBUTES) continue;
        n->font = nk_font_atlas_add_from_file(n->atlas, kFonts[i], fontPixelHeight, 0);
        if (n->font) snprintf(n->fontUsed, sizeof(n->fontUsed), "%s @ %.0fpx", kFonts[i], fontPixelHeight);
    }
    if (!n->font) {
        n->font = nk_font_atlas_add_default(n->atlas, fontPixelHeight, 0);
        snprintf(n->fontUsed, sizeof(n->fontUsed), "nuklear built-in (no system TTF loaded)");
        ts_log(TS_LOG_WARN, "no system TrueType face loaded; UI will look pixelated");
    }
    n->uiScale = fontPixelHeight / 15.0f;

    int fw = 0, fh = 0;
    const void* pixels = nk_font_atlas_bake(n->atlas, &fw, &fh, NK_FONT_ATLAS_RGBA32);
    if (!pixels) { ts_log(TS_LOG_ERROR, "nuklear font bake failed"); return false; }
    if (!tex_create_rgba8(g, &n->fontTex, (u32)fw, (u32)fh, false, false, false,
                          (const u8*)pixels, (u32)fw * 4)) return false;
    n->texHandle.ptr = &n->fontTex;          // nuklear echoes this back per draw command
    nk_font_atlas_end(n->atlas, n->texHandle, &n->texNull);
    nk_init_default(n->ctx, &n->font->handle);

    n->sh = shader_compile(g, NK_SHADER, "VSMain", "PSMain", NKLAYOUT, 3);
    if (!n->sh.ps) { ts_log(TS_LOG_ERROR, "nuklear shader failed"); return false; }

    NkOrtho o; ZeroMemory(&o, sizeof(o));
    n->ortho = cbuf_create(g, &o, sizeof(o));

    D3D11_SAMPLER_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    g->dev->CreateSamplerState(&sd, &n->samp);

    n->ready = true;
    ts_log(TS_LOG_INFO, "nuklear backend ready: font %s, atlas %dx%d, ui scale %.2f", n->fontUsed, fw, fh, n->uiScale);
    return true;
}

void nkd3d_destroy(NkD3D11* n) {
    if (!n->ready) return;
    nk_free(n->ctx);
    nk_font_atlas_clear(n->atlas);
    free(n->ctx); free(n->atlas);
    n->ctx = 0; n->atlas = 0;
    tex_destroy(n->gfx, &n->fontTex);
    shader_destroy(n->gfx, &n->sh);
    buf_destroy(n->gfx, &n->vb);
    buf_destroy(n->gfx, &n->ib);
    cbuf_destroy(n->gfx, &n->ortho);
    if (n->samp) n->samp->Release();
    n->ready = false;
}

void nkd3d_mark_panel(NkD3D11* n) {
    if (!n->ctx) return;
    n->panel = nk_window_get_bounds(n->ctx);
    n->havePanel = true;
}

bool nkd3d_point_in_ui(const NkD3D11* n, i32 x, i32 y) {
    if (!n->havePanel) return false;
    f32 fx = (f32)x, fy = (f32)y;
    return fx >= n->panel.x && fx < n->panel.x + n->panel.w &&
           fy >= n->panel.y && fy < n->panel.y + n->panel.h;
}

void nkd3d_input(NkD3D11* n, const WinState* w) {
    struct nk_context* c = n->ctx;
    nk_input_begin(c);
    nk_input_motion(c, w->mx, w->my);
    nk_input_button(c, NK_BUTTON_LEFT, w->mx, w->my, w->lmb ? 1 : 0);
    nk_input_button(c, NK_BUTTON_RIGHT, w->mx, w->my, w->rmb ? 1 : 0);
    nk_input_button(c, NK_BUTTON_MIDDLE, w->mx, w->my, w->mmb ? 1 : 0);
    // Nuklear scrolls the *active* window (see nuklear.h: scroll_has_scrolling =
    // (window == ctx->active)), not the window under the cursor. Once the panel has been
    // clicked it stays active forever, so feeding every wheel event to nuklear made the
    // sidebar scroll while the user was zooming the model. Only hand the scroll over when
    // the cursor is actually inside a panel.
    if (nkd3d_point_in_ui(n, w->mx, w->my))
        nk_input_scroll(c, nk_vec2(0, (f32)w->wheel));
    nk_input_key(c, NK_KEY_SHIFT, w->shift ? 1 : 0);
    nk_input_key(c, NK_KEY_CTRL, w->ctrl ? 1 : 0);
    nk_input_key(c, NK_KEY_DEL, w->keyC ? 1 : 0);
    nk_input_end(c);
}

void nkd3d_render(NkD3D11* n, ID3D11RenderTargetView* rtv, u32 w, u32 h) {
    Gfx* g = n->gfx;
    struct nk_buffer cmds, verts, idx;
    nk_buffer_init_default(&cmds);
    nk_buffer_init_default(&verts);
    nk_buffer_init_default(&idx);

    static const struct nk_draw_vertex_layout_element layout[] = {
        { NK_VERTEX_POSITION, NK_FORMAT_FLOAT,        NK_OFFSETOF(NkVert, x) },
        { NK_VERTEX_TEXCOORD, NK_FORMAT_FLOAT,        NK_OFFSETOF(NkVert, u) },
        { NK_VERTEX_COLOR,    NK_FORMAT_R8G8B8A8,     NK_OFFSETOF(NkVert, r) },
        { NK_VERTEX_LAYOUT_END },
    };
    struct nk_convert_config cfg;
    ZeroMemory(&cfg, sizeof(cfg));
    cfg.shape_AA = NK_ANTI_ALIASING_ON;
    cfg.line_AA = NK_ANTI_ALIASING_ON;
    cfg.circle_segment_count = 22;
    cfg.arc_segment_count = 22;
    cfg.global_alpha = 1.0f;
    cfg.vertex_layout = layout;
    cfg.vertex_size = sizeof(NkVert);
    cfg.vertex_alignment = NK_ALIGNOF(NkVert);
    cfg.null = n->texNull;

    if (nk_convert(n->ctx, &cmds, &verts, &idx, &cfg) != NK_CONVERT_SUCCESS) {
        nk_buffer_free(&cmds); nk_buffer_free(&verts); nk_buffer_free(&idx);
        return;
    }

    // Upload (growing the buffers if this frame is bigger than any before).
    u32 nv = (u32)(verts.needed / sizeof(NkVert));
    u32 ni = (u32)(idx.needed / sizeof(nk_draw_index));
    if (nv > n->vbCap) {
        buf_destroy(g, &n->vb);
        n->vb = buf_create(g, verts.memory.ptr, (u32)verts.needed, sizeof(NkVert), nv, false, true);
        n->vbCap = nv;
    } else if (verts.needed) {
        D3D11_MAPPED_SUBRESOURCE mp;
        if (SUCCEEDED(g->ctx->Map(n->vb.buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) {
            memcpy(mp.pData, verts.memory.ptr, verts.needed);
            g->ctx->Unmap(n->vb.buf, 0);
        }
    }
    if (ni > n->ibCap) {
        buf_destroy(g, &n->ib);
        n->ib = buf_create(g, idx.memory.ptr, (u32)idx.needed, sizeof(nk_draw_index), ni, true, true);
        n->ibCap = ni;
    } else if (idx.needed) {
        D3D11_MAPPED_SUBRESOURCE mp;
        if (SUCCEEDED(g->ctx->Map(n->ib.buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) {
            memcpy(mp.pData, idx.memory.ptr, idx.needed);
            g->ctx->Unmap(n->ib.buf, 0);
        }
    }

    // Orthographic projection mapping pixel space to NDC.
    // Row-major (mul(v, M)): the translation lives in ROW 3 (m[12..14]), not in m[3]/m[7]
    // -- those are column 3 and feed w, which turns the divide into garbage. This was
    // invisible until D3DCOMPILE_PACK_MATRIX_ROW_MAJOR was set, because the transposed
    // read accidentally put the translation in the right place.
    NkOrtho o;
    ZeroMemory(&o, sizeof(o));
    o.m.m[0] = 2.0f / (f32)w;
    o.m.m[5] = -2.0f / (f32)h;
    o.m.m[10] = 0.5f;
    o.m.m[12] = -1.0f;
    o.m.m[13] = 1.0f;
    o.m.m[15] = 1.0f;
    cbuf_update(g, &n->ortho, &o, sizeof(o));

    g->ctx->OMSetRenderTargets(1, &rtv, 0);
    D3D11_VIEWPORT vp;
    ZeroMemory(&vp, sizeof(vp));
    vp.Width = (f32)w; vp.Height = (f32)h; vp.MaxDepth = 1.0f;
    g->ctx->RSSetViewports(1, &vp);

    UINT off = 0;
    g->ctx->IASetInputLayout(n->sh.layout);
    g->ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g->ctx->IASetVertexBuffers(0, 1, &n->vb.buf, &n->vb.stride, &off);
    g->ctx->IASetIndexBuffer(n->ib.buf, sizeof(nk_draw_index) == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT, 0);
    g->ctx->VSSetShader(n->sh.vs, 0, 0);
    g->ctx->PSSetShader(n->sh.ps, 0, 0);
    g->ctx->VSSetConstantBuffers(0, 1, &n->ortho.buf);
    g->ctx->PSSetSamplers(0, 1, &n->samp);
    g->ctx->RSSetState(g->rsNoCullScissor);
    g->ctx->OMSetBlendState(g->blendAlpha, 0, 0xffffffff);
    g->ctx->OMSetDepthStencilState(g->dsNone, 0);

    const struct nk_draw_command* cmd = 0;
    u32 ioff = 0;
    nk_draw_foreach(cmd, n->ctx, &cmds) {
        if (!cmd->elem_count) { continue; }
        D3D11_RECT r;
        r.left = (LONG)cmd->clip_rect.x;
        r.top = (LONG)cmd->clip_rect.y;
        r.right = (LONG)(cmd->clip_rect.x + cmd->clip_rect.w);
        r.bottom = (LONG)(cmd->clip_rect.y + cmd->clip_rect.h);
        if (r.right <= r.left || r.bottom <= r.top) { ioff += cmd->elem_count; continue; }
        g->ctx->RSSetScissorRects(1, &r);
        Texture* t = (Texture*)cmd->texture.ptr;
        ID3D11ShaderResourceView* srv = t ? t->srv : n->fontTex.srv;
        g->ctx->PSSetShaderResources(0, 1, &srv);
        g->ctx->DrawIndexed(cmd->elem_count, ioff, 0);
        ioff += cmd->elem_count;
    }

    ID3D11ShaderResourceView* null0 = 0;
    g->ctx->PSSetShaderResources(0, 1, &null0);
    nk_buffer_free(&cmds); nk_buffer_free(&verts); nk_buffer_free(&idx);
    nk_clear(n->ctx);
}
