// Win32 window + input, no framework. Deliberately tiny: the app's only UI is a
// nuklear panel over a D3D11 viewport, so what we need is a window, mouse state for
// orbiting/painting, and a few keys.
#ifndef TS_WINDOW_H
#define TS_WINDOW_H

#include "../core/ts_core.h"

struct WinState {
    HWND hwnd;
    u32  w, h;
    bool open;
    bool resized;          // set by WM_SIZE, cleared after the swapchain handles it
    bool mouseInside;
    bool lmb, rmb, mmb;
    bool space, shift, ctrl;
    i32  mx, my;           // client-space pixels
    i32  dx, dy;           // delta since last frame
    i32  wheel;            // accumulated notches
    bool keyC, keyV, keyZ, keyY;   // edge-triggered flags consumed by the app
};

bool win_create(WinState* w, const char* title, u32 width, u32 height);
void win_destroy(WinState* w);

// Pumps messages. Returns false once the window was closed.
bool win_poll(WinState* w);

// Clears per-frame deltas/edge flags. Call AFTER handling input for the frame.
void win_end_frame(WinState* w);

// Native open-file dialog for the paintable formats (.glb/.gltf/.obj -- see
// mesh_load_any; .stl is deliberately absent: no UVs means no paint target).
// Returns false on cancel. The W variant is deliberate: the A variant converts the
// Unicode shell path through the system ANSI code page and mangles CJK into '?'.
// The returned path is UTF-8, the currency of ts_create_file.
bool win_pick_file_model(HWND owner, char* outPath, size_t cap);

#endif // TS_WINDOW_H
