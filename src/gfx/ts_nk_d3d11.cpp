// NK_IMPLEMENTATION must be set before the first include of nuklear.h in this TU;
// the shared configuration lives in ts_nk_config.h.
#define NK_IMPLEMENTATION

#include "ts_nk_d3d11.h"
#include "../app/ts_window.h"
#include "../app/ts_locale.h"
#include <stdlib.h>

// Matches nk_draw_vertex exactly: position(2f) uv(2f) color(4u8) = 20 bytes.
struct NkVert { f32 x, y, u, v; u8 r, g, b, a; };

struct NkOrtho { M4 m; };

// One source, two pixel shaders. PSMain is the colour path (any RGBA texture a widget
// might show); PSMask is the coverage path used by the font atlas, which is a
// single-channel glyph-coverage map. They produce identical output for the atlas:
// nuklear's RGBA atlas holds (255,255,255,coverage), and a CJK-sized atlas is 8.4 MB
// as R8 instead of 33.5 MB as RGBA8 -- 4x less GPU memory and 4x less upload for the
// same pixels.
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
"float4 PSMain(PIn i) : SV_TARGET { return tex.Sample(samp, i.uv) * i.col; }\n"
"float4 PSMask(PIn i) : SV_TARGET {\n"
"    float cov = tex.Sample(samp, i.uv).r;\n"
"    return float4(i.col.rgb, i.col.a * cov);\n"
"}\n";

static const D3D11_INPUT_ELEMENT_DESC NKLAYOUT[] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 8,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM,     0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
};

// ---------------------------------------------------------------------- font atlas
//
// Latin comes from a hinted system UI face; CJK is merged into the SAME font so one
// atlas serves both scripts (nk_font_config.merge_mode extends the first font's
// config list, and nk_font_find_glyph walks that list, so a codepoint resolves to
// whichever face declared its range).

static const nk_rune kLatinRange[] = { 0x0020, 0x00FF, 0 };

// What a Chinese UI needs: typographic punctuation, kana (they show up in WT asset
// names from time to time), the full ideograph block, and the fullwidth forms. The
// block is deliberately complete: paths, material names and anything the user types
// must resolve, and a codepoint outside every declared range silently becomes '?'.
static const nk_rune kCjkRange[] = {
    0x2010, 0x201F,     // dashes, typographic quotes
    0x2022, 0x2027,     // bullet .. ellipsis
    0x3000, 0x30FF,     // CJK punctuation, hiragana, katakana
    0x31F0, 0x31FF,
    0x4E00, 0x9FFF,     // ideographs (nuklear's own list stops at 9FAF)
    0xFF00, 0xFFEF,     // fullwidth forms
    0
};

// Single-face TrueType first. msyh.ttc/simsun.ttc/mingliub.ttc are TTC *collections*:
// nk_tt wants one sfnt at offset 0 and reports the collection header as a broken font,
// so they are only reached on a machine with nothing else (measured: bake fails).
static const char* kLatinFaces[] = {
    "C:\\Windows\\Fonts\\segoeui.ttf",
    "C:\\Windows\\Fonts\\tahoma.ttf",
    "C:\\Windows\\Fonts\\verdana.ttf",
};
static const char* kCjkFaces[] = {
    "C:\\Windows\\Fonts\\simhei.ttf",       // Heiti: the classic Chinese UI sans
    "C:\\Windows\\Fonts\\simfang.ttf",
    "C:\\Windows\\Fonts\\Deng.ttf",         // DengXian
    "C:\\Windows\\Fonts\\simkai.ttf",
    "C:\\Windows\\Fonts\\NotoSansSC-VF.ttf",
    "C:\\Windows\\Fonts\\msyh.ttc",         // last resort, usually unparseable
    "C:\\Windows\\Fonts\\simsun.ttc",
};

// Codepoints every CJK atlas must answer for, independent of the string table: they
// are the probe set -- if a merged face packed badly, find_glyph returns the *slot*
// next to the requested codepoint, i.e. a plausible wrong hanzi, and this is the only
// way to see it without a human reading the panel.
static const nk_rune kProbeCps[] = {
    0x4E2D, 0x6587, 0x6D82, 0x88C5, 0x5BFC, 0x51FA, 0x8F7D, 0x5177,
    0x6A21, 0x578B, 0x76EE, 0x6807, 0x989C, 0x8272, 0x8FF7, 0x5F69,
    0x8D34, 0x82B1, 0x5BFC, 0x5165, 0xFF08, 0xFF09, 0x3001, 0x3002,
};

// Reads a candidate face if it exists. Absence is normal here, so the file is probed
// before ts_read_file logs an error for it.
static void* read_face(Arena* a, const char* pathUtf8, size_t* outSize) {
    wchar_t wpath[1024];
    *outSize = 0;
    if (ts_to_wide(pathUtf8, wpath, 1024) <= 0) return 0;
    DWORD attr = GetFileAttributesW(wpath);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    return ts_read_file(a, pathUtf8, outSize);
}

// nk_tt_* are nuklear-internal (NK_INTERN == static) but visible in this TU because
// this file is the one that defines NK_IMPLEMENTATION. Querying them directly is what
// lets a face be rejected BEFORE it is committed to the atlas: a font that parses but
// carries no hanzi (a Korean or Latin face) would otherwise bake 21k .notdef boxes and
// report a successful CJK build that prints nothing but boxes.
static bool face_parses(const void* blob, size_t size, bool wantCjk) {
    if (!blob || size < 16) return false;
    struct nk_tt_fontinfo info;
    if (!nk_tt_InitFont(&info, (const unsigned char*)blob, 0)) return false;
    static const nk_rune latinNeed[] = { 'A', 'z', '0' };
    static const nk_rune cjkNeed[] = { 0x4E2D, 0x6587, 0x6D82, 0x88C5, 0x5BFC, 0x51FA };
    const nk_rune* need = wantCjk ? cjkNeed : latinNeed;
    int count = wantCjk ? (int)(sizeof(cjkNeed) / sizeof(cjkNeed[0]))
                        : (int)(sizeof(latinNeed) / sizeof(latinNeed[0]));
    for (int i = 0; i < count; i++) if (!nk_tt_FindGlyphIndex(&info, need[i])) return false;
    return true;
}

static struct nk_font_config face_config(float height, const nk_rune* range, bool merge) {
    struct nk_font_config c = nk_font_config(height);
    c.range = range;
    c.merge_mode = merge ? 1 : 0;
    c.fallback_glyph = '?';
    // Nuklear's default is oversample (3,1). For a 21k-glyph CJK atlas that is fatal:
    // the packer runs into its own 32768 px ceiling, the rects that do not fit are
    // skipped, and the third bake pass then leaves holes in the dense per-range slot
    // array that nk_font_find_glyph() indexes arithmetically -- every glyph after the
    // hole is the NEIGHBOUR of what was asked for, with no error anywhere. Measured on
    // this machine: (3,1) -> 1024x32768 and 13/13 probes misaligned; (1,1) ->
    // 1024x8192, 0 misaligned, 186 ms.
    c.oversample_h = 1;
    c.oversample_v = 1;
    c.pixel_snap = 1;      // only meaningful with oversample (1,1)
    return c;
}

// Bakes into n->atlas. Returns the ALPHA8 pixels (owned by the atlas until clear) or 0.
static const void* bake_atlas(NkD3D11* n, float height,
                              const void* latinBlob, size_t latinSize,
                              const void* cjkBlob, size_t cjkSize,
                              int* outW, int* outH) {
    n->font = 0;
    *outW = *outH = 0;
    // init_default zeroes the struct, which is exactly what a previous
    // nk_font_atlas_clear() left behind (clear frees through the allocators and then
    // zeroes them, so begin() alone would silently do nothing on the retry path).
    nk_font_atlas_init_default(n->atlas);
    nk_font_atlas_begin(n->atlas);

    struct nk_font_config lc = face_config(height, kLatinRange, false);
    if (latinBlob) n->font = nk_font_atlas_add_from_memory(n->atlas, (void*)latinBlob, latinSize, height, &lc);
    else n->font = nk_font_atlas_add_default(n->atlas, height, &lc);
    if (!n->font) return 0;

    if (cjkBlob) {
        struct nk_font_config cc = face_config(height, kCjkRange, true);
        // merge_mode deliberately returns 0: it extends the existing font instead of
        // creating one, so success here is checked by the probes after the bake.
        nk_font_atlas_add_from_memory(n->atlas, (void*)cjkBlob, cjkSize, height, &cc);
    }
    return nk_font_atlas_bake(n->atlas, outW, outH, NK_FONT_ATLAS_ALPHA8);
}

// Classifies every codepoint the UI must be able to print.
//   missing    -> fell through to the '?' fallback: not covered by any baked range
//   misaligned -> answered, but with a DIFFERENT codepoint: the atlas is corrupt
static void probe_atlas(NkD3D11* n, u32* missing, u32* misaligned) {
    *missing = *misaligned = 0;
    if (!n->font) return;
    u32 cps[512];
    int count = ts_locale_codepoints(cps, (int)(sizeof(cps) / sizeof(cps[0])));
    for (int i = 0; i < count; i++) {
        u32 cp = cps[i];
        const struct nk_font_glyph* g = nk_font_find_glyph(n->font, cp);
        if (!g || g == n->font->fallback) { if (cp != n->font->fallback_codepoint) (*missing)++; }
        else if (g->codepoint != cp) (*misaligned)++;
    }
    for (nk_rune cp : kProbeCps) {
        const struct nk_font_glyph* g = nk_font_find_glyph(n->font, cp);
        if (!g || g == n->font->fallback) (*missing)++;
        else if (g->codepoint != cp) (*misaligned)++;
    }
}

// ------------------------------------------------------------------------ clipboard
static void nk_clip_copy(nk_handle, const char* text, int len) {
    win_clipboard_copy(text, len);
}

static void nk_clip_paste(nk_handle, struct nk_text_edit* edit) {
    char buf[2048];
    int bytes = win_clipboard_paste(buf, (int)sizeof(buf));
    if (bytes > 0) nk_textedit_paste(edit, buf, bytes);
}

// ---------------------------------------------------------------------------- init
bool nkd3d_init(NkD3D11* n, Gfx* g, f32 fontPixelHeight, bool allowCjk) {
    ZeroMemory(n, sizeof(*n));
    n->gfx = g;
    n->fontHeight = fontPixelHeight;
    n->ctx = (struct nk_context*)malloc(sizeof(struct nk_context));
    n->atlas = (struct nk_font_atlas*)malloc(sizeof(struct nk_font_atlas));
    if (!n->ctx || !n->atlas) return false;

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);

    // Two faces at once (10-20 MB each). The atlas copies what it needs into its own
    // permanent allocator, so this arena is released as soon as the bake is done.
    Arena a;
    arena_init(&a, 96u << 20);

    // Real TrueType first. Nuklear's built-in face is a procedural bitmap-style font with
    // no hinting or anti-aliasing, which is what made the panel read as pixelated.
    // Latin comes from a hinted UI face; CJK is merged into the same atlas. A face is
    // only committed after nk_tt can parse it AND it answers for the glyphs we need --
    // a Korean or Latin font would otherwise bake 21k .notdef boxes and report success.
    const void* latinBlob = 0; size_t latinSize = 0;
    for (int i = 0; i < (int)(sizeof(kLatinFaces) / sizeof(kLatinFaces[0])) && !latinBlob; i++) {
        size_t sz = 0;
        void* blob = read_face(&a, kLatinFaces[i], &sz);
        if (blob && face_parses(blob, sz, false)) {
            latinBlob = blob; latinSize = sz;
            snprintf(n->latinFace, sizeof(n->latinFace), "%s", kLatinFaces[i]);
        } else if (blob) {
            ts_log(TS_LOG_WARN, "skipping face %s (nk_tt cannot read it)", kLatinFaces[i]);
        }
    }

    const void* cjkBlob = 0; size_t cjkSize = 0;
    if (allowCjk) {
        for (int i = 0; i < (int)(sizeof(kCjkFaces) / sizeof(kCjkFaces[0])) && !cjkBlob; i++) {
            size_t sz = 0;
            void* blob = read_face(&a, kCjkFaces[i], &sz);
            if (blob && face_parses(blob, sz, true)) {
                cjkBlob = blob; cjkSize = sz;
                snprintf(n->cjkFace, sizeof(n->cjkFace), "%s", kCjkFaces[i]);
            }
        }
    }

    const void* pixels = 0;
    int aw = 0, ah = 0;
    double bakeMs = 0;
    for (int attempt = 0; attempt < 2; attempt++) {
        bool useCjk = cjkBlob != 0 && attempt == 0;
        QueryPerformanceCounter(&t0);
        pixels = bake_atlas(n, fontPixelHeight, latinBlob, latinSize,
                            useCjk ? cjkBlob : 0, useCjk ? cjkSize : 0, &aw, &ah);
        QueryPerformanceCounter(&t1);
        bakeMs = 1000.0 * (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
        if (!pixels) {
            if (!useCjk) break;
            ts_log(TS_LOG_WARN, "CJK bake failed (%s): rebaking Latin only", n->cjkFace);
            nk_font_atlas_clear(n->atlas);
            cjkBlob = 0; n->cjkFace[0] = 0;
            continue;
        }
        probe_atlas(n, &n->probeMissing, &n->probeMisaligned);
        if (!useCjk) { n->cjk = false; break; }
        // ah == 32768 is the packer's own ceiling: hitting it means rects were dropped.
        if (n->probeMisaligned == 0 && ah < 32768) { n->cjk = true; break; }
        ts_log(TS_LOG_ERROR,
               "CJK atlas unusable (%s -> %dx%d, %u misaligned glyph probe(s)): rebaking Latin only. "
               "Chinese labels would print the neighbouring glyph, which is worse than printing none.",
               n->cjkFace, aw, ah, n->probeMisaligned);
        nk_font_atlas_clear(n->atlas);
        pixels = 0; cjkBlob = 0; n->cjkFace[0] = 0; n->cjk = false;
    }
    if (!pixels) {
        ts_log(TS_LOG_ERROR, "nuklear font bake failed");
        arena_free(&a);
        return false;
    }
    arena_free(&a);                    // the atlas owns copies of both blobs now

    n->atlasW = aw; n->atlasH = ah;
    if (!tex_create_r8(g, &n->fontTex, (u32)aw, (u32)ah, (const u8*)pixels, (u32)aw)) {
        ts_log(TS_LOG_ERROR, "font atlas upload failed (%dx%d R8)", aw, ah);
        return false;
    }
    n->texHandle.ptr = &n->fontTex;          // nuklear echoes this back per draw command
    nk_font_atlas_end(n->atlas, n->texHandle, &n->texNull);
    nk_init_default(n->ctx, &n->font->handle);
    n->glyphCount = (u32)n->atlas->glyph_count;
    n->uiScale = fontPixelHeight / 15.0f;

    // Clipboard hooks: without them Ctrl+C/V in a text field is a silent no-op, and
    // pasting a Chinese export path is the cheapest way to get one into the field.
    n->ctx->clip.userdata = nk_handle_ptr(n);
    n->ctx->clip.copy = nk_clip_copy;
    n->ctx->clip.paste = nk_clip_paste;

    n->sh = shader_compile(g, NK_SHADER, "VSMain", "PSMain", NKLAYOUT, 3);
    if (!n->sh.ps) { ts_log(TS_LOG_ERROR, "nuklear shader failed"); return false; }
    n->shMask = shader_compile(g, NK_SHADER, "VSMain", "PSMask", NKLAYOUT, 3);
    if (!n->shMask.ps) { ts_log(TS_LOG_ERROR, "nuklear mask shader failed"); return false; }

    NkOrtho o; ZeroMemory(&o, sizeof(o));
    n->ortho = cbuf_create(g, &o, sizeof(o));

    D3D11_SAMPLER_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    g->dev->CreateSamplerState(&sd, &n->samp);

    n->ready = true;
    if (!latinBlob)
        snprintf(n->fontUsed, sizeof(n->fontUsed), "nuklear built-in%s @ %.0fpx",
                 n->cjk ? " + merged CJK face" : "", fontPixelHeight);
    else
        snprintf(n->fontUsed, sizeof(n->fontUsed), "%s + %s @ %.0fpx",
                 n->latinFace, n->cjk ? n->cjkFace : "no CJK face", fontPixelHeight);
    ts_log(latinBlob ? TS_LOG_INFO : TS_LOG_WARN,
           "nuklear backend ready: font %s, atlas %dx%d R8 (%u glyphs, %.0f ms), "
           "CJK %s (probes: %u missing, %u misaligned), ui scale %.2f",
           n->fontUsed, aw, ah, n->glyphCount, bakeMs,
           n->cjk ? "on" : "off", n->probeMissing, n->probeMisaligned, n->uiScale);
    if (!latinBlob) ts_log(TS_LOG_WARN, "no system TrueType face loaded; UI will look pixelated");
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
    shader_destroy(n->gfx, &n->shMask);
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

// TS_KEY_* -> NK_KEY_*, same order as the enum in ts_window.h.
static const enum nk_keys kKeyMap[TS_KEY_COUNT] = {
    NK_KEY_BACKSPACE, NK_KEY_DEL, NK_KEY_LEFT, NK_KEY_RIGHT, NK_KEY_UP, NK_KEY_DOWN,
    NK_KEY_TEXT_LINE_START, NK_KEY_TEXT_LINE_END, NK_KEY_TEXT_START, NK_KEY_TEXT_END,
    NK_KEY_TEXT_WORD_LEFT, NK_KEY_TEXT_WORD_RIGHT, NK_KEY_TEXT_SELECT_ALL,
    NK_KEY_COPY, NK_KEY_CUT, NK_KEY_PASTE, NK_KEY_TEXT_UNDO, NK_KEY_TEXT_REDO,
    NK_KEY_ENTER, NK_KEY_TAB,
};

void nkd3d_input(NkD3D11* n, WinState* w) {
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

    // Modifiers are held state; everything below is a one-frame press edge.
    nk_input_key(c, NK_KEY_SHIFT, w->shift ? 1 : 0);
    nk_input_key(c, NK_KEY_CTRL, w->ctrl ? 1 : 0);

    // Committed text: plain typing arrives through WM_CHAR, and so does the result of a
    // Chinese IME composition (Windows posts the committed string as WM_CHAR for apps
    // that do not own the composition themselves -- see WM_IME_COMPOSITION in
    // ts_window.cpp, which positions the candidate window but deliberately does NOT
    // read GCS_RESULTSTR, because taking both would insert every character twice).
    // Nuklear accepts at most NK_INPUT_MAX (16) bytes per frame; win_take_text_utf8
    // stops at that boundary and leaves the rest of the commit queued for the next
    // frame instead of dropping it.
    char txt[NK_INPUT_MAX];
    int bytes = win_take_text_utf8(w, txt, (int)sizeof(txt));
    for (int off = 0; off < bytes; ) {
        u32 cp = 0;
        int adv = ts_utf8_next(txt + off, &cp);
        if (adv <= 0) break;
        nk_input_unicode(c, cp);
        off += adv;
    }

    for (int i = 0; i < TS_KEY_COUNT; i++)
        nk_input_key(c, kKeyMap[i], w->keyEdge[i] ? 1 : 0);
    nk_input_end(c);
}

// ctx->text_edit is in nuklear's "only touch this if you know what you are doing"
// section, but it is the only way to learn whether a text field owns the keyboard:
// this version exposes no focus flag in nk_widget_states, and nk_edit_buffer() itself
// decides focus through exactly this struct.
bool nkd3d_text_focused(const NkD3D11* n) {
    return n->ctx && n->ctx->text_edit.active != 0;
}

void nkd3d_unfocus_text(NkD3D11* n) {
    if (n->ctx) nk_edit_unfocus(n->ctx);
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
        // The atlas handle comes back as texHandle (or as the null texture, which lives
        // inside the atlas); everything else is a colour texture.
        bool mask = (t == &n->fontTex);
        ID3D11ShaderResourceView* srv = t ? t->srv : n->fontTex.srv;
        g->ctx->PSSetShader(mask ? n->shMask.ps : n->sh.ps, 0, 0);
        g->ctx->PSSetShaderResources(0, 1, &srv);
        g->ctx->DrawIndexed(cmd->elem_count, ioff, 0);
        ioff += cmd->elem_count;
    }

    ID3D11ShaderResourceView* null0 = 0;
    g->ctx->PSSetShaderResources(0, 1, &null0);
    nk_buffer_free(&cmds); nk_buffer_free(&verts); nk_buffer_free(&idx);
    nk_clear(n->ctx);
}
