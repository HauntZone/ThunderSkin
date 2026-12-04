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

    Texture fontTex;
    Shader  sh;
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
    char           fontUsed[192];
};

// Bakes the font atlas and creates the pipeline objects. `fontPixelHeight` should come
// from the window DPI (15 px at 96 DPI). Tries real system TrueType faces first and only
// falls back to nuklear's built-in procedural font, which is a non-hinted bitmap-style
// face that reads as pixelated at any usable size.
bool nkd3d_init(NkD3D11* n, Gfx* g, f32 fontPixelHeight);
void nkd3d_destroy(NkD3D11* n);

// Call inside the nk_begin/nk_end block of the main panel: records its rect so the app
// can hit-test the cursor on subsequent frames.
void nkd3d_mark_panel(NkD3D11* n);

// True when (x,y) in window pixels is inside a recorded panel.
bool nkd3d_point_in_ui(const NkD3D11* n, i32 x, i32 y);

// Feeds mouse/keyboard state for this frame. Call once per frame before building UI.
void nkd3d_input(NkD3D11* n, const struct WinState* w);

// Replays the nuklear command list into the given render target.
void nkd3d_render(NkD3D11* n, ID3D11RenderTargetView* rtv, u32 w, u32 h);

#endif // TS_NK_D3D11_H
