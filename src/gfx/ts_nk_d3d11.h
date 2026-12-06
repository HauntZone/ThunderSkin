// Nuklear -> D3D11 submit backend.
//
// Nuklear upstream ships no D3D11 renderer (renderer/nuklear_d3d11.h is 404 on both
// master and main), so this is ours. It is deliberately thin: nuklear produces an
// ordered command list of scissored, textured triangle batches; we upload the
// vertex/index data and replay it with one DrawIndexed per command.
//
// The nuklear context/atlas are heap-allocated here and exposed as pointers, so this
// header does not need nuklear's full struct definitions (keeps include cost down and
// avoids dragging the implementation defines into every consumer).
#ifndef TS_NK_D3D11_H
#define TS_NK_D3D11_H

#include "../core/ts_core.h"
#include "../core/ts_m4.h"
#include "ts_d3d.h"
#include "ts_nk_config.h"
#include "../../vendor/nuklear.h"

struct WinState;

struct NkD3D11 {
    Gfx*  gfx;
    struct nk_context*     ctx;
    struct nk_font_atlas*  atlas;
    struct nk_font*        font;
    nk_handle              texHandle;   // .ptr points at fontTex; nuklear echoes it back
    struct nk_draw_null_texture texNull;

    Texture fontTex;        // R8: one coverage byte per texel, not RGBA
    Shader  sh;             // colour path: any texture that is not the font atlas
    Shader  shMask;         // coverage path: the font atlas (samples .r as alpha)
    Buffer  vb, ib;
    u32     vbCap, ibCap;      // in elements
    CBuf    ortho;
    ID3D11SamplerState* samp;
    bool    ready;

    // The app needs to know whether the cursor is over a panel, so that wheel zoom and
    // left-drag painting do not fire while the user is scrolling or dragging a slider.
    // Recorded by nkd3d_mark_panel() from inside build_ui, where nuklear knows its bounds.
    struct nk_rect panel;
    bool           havePanel;
    f32            uiScale;      // 1.0 at 96 DPI; scales rows and panel together

    // Font atlas facts, reported by nkd3d_init and asserted by --selftest.
    bool    cjk;                 // a CJK face is merged in: Chinese labels are drawable
    i32     atlasW, atlasH;
    u32     glyphCount;
    u32     probeMissing;        // required codepoints that fell back to '?'
    u32     probeMisaligned;     // required codepoints that returned SOME OTHER glyph
    f32     fontHeight;
    char    latinFace[128];
    char    cjkFace[128];
    char    fontUsed[256];
};

// Bakes the font atlas and creates the pipeline objects. `fontPixelHeight` should come
// from the window DPI (15 px at 96 DPI). Tries real system TrueType faces first and only
// falls back to nuklear's built-in procedural font, which is a non-hinted bitmap-style
// face that reads as pixelated at any usable size.
//
// `allowCjk` merges a Chinese/Japanese/Korean face into the same atlas (see the note in
// the implementation about why that is not free). When it is false, or when no CJK face
// on this machine can be read, n->cjk stays false and the app must not offer Chinese
// labels: a codepoint with no glyph in nuklear is an invisible blank, not an error.
bool nkd3d_init(NkD3D11* n, Gfx* g, f32 fontPixelHeight, bool allowCjk);
void nkd3d_destroy(NkD3D11* n);

// Call inside the nk_begin/nk_end block of the main panel: records its rect so the app
// can hit-test the cursor on subsequent frames.
void nkd3d_mark_panel(NkD3D11* n);

// True when (x,y) in window pixels is inside a recorded panel.
bool nkd3d_point_in_ui(const NkD3D11* n, i32 x, i32 y);

// Feeds mouse/keyboard state for this frame. Call once per frame before building UI.
// Takes WinState* (not const) because it drains the committed-text queue.
void nkd3d_input(NkD3D11* n, struct WinState* w);

// True while one of the panel's text fields owns the keyboard. The app uses this to
// keep viewport shortcuts (ESC, Ctrl+Z) away from text the user is typing.
bool nkd3d_text_focused(const NkD3D11* n);

// Drops keyboard focus from the focused text field. Must be called inside a
// nk_begin/nk_end block: nk_edit_unfocus() acts on the window being built.
void nkd3d_unfocus_text(NkD3D11* n);

// Replays the nuklear command list into the given render target.
void nkd3d_render(NkD3D11* n, ID3D11RenderTargetView* rtv, u32 w, u32 h);

#endif // TS_NK_D3D11_H
