// Win32 window + input, no framework. Deliberately tiny: the app's only UI is a
// nuklear panel over a D3D11 viewport, so what we need is a window, mouse state for
// orbiting/panning/painting, keyboard text (including CJK typed through an IME), and
// a few keys.
#ifndef TS_WINDOW_H
#define TS_WINDOW_H

#include "../core/ts_core.h"

// Keyboard actions the UI layer needs, in our own vocabulary so this header does not
// drag nuklear's enums into the window layer. The backend maps these 1:1.
// These are *press edges* (one per WM_KEYDOWN, Windows autorepeat re-fires them), not
// held states: vendored nuklear has no NK_KEYSTATE_BASED_INPUT, so nk_input_key()
// counts every call as a click and a held state would repeat at frame rate.
// TS_KEY_HOME/TS_KEY_END were dropped: Home/End always map to a line- or
// document-level action below, so a bare HOME/END edge would be dead code.
enum {
    TS_KEY_BACKSPACE, TS_KEY_DELETE, TS_KEY_LEFT, TS_KEY_RIGHT, TS_KEY_UP, TS_KEY_DOWN,
    TS_KEY_LINE_START, TS_KEY_LINE_END, TS_KEY_TEXT_START,
    TS_KEY_TEXT_END, TS_KEY_WORD_LEFT, TS_KEY_WORD_RIGHT, TS_KEY_SELECT_ALL,
    TS_KEY_COPY, TS_KEY_CUT, TS_KEY_PASTE, TS_KEY_UNDO, TS_KEY_REDO, TS_KEY_ENTER,
    TS_KEY_TAB, TS_KEY_COUNT
};

#define TS_CPS_CAP 128      // committed codepoints in flight; must be a power of two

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
    bool keyF;             // F = reframe the camera (the way back from a pan)

    // ---- text input -------------------------------------------------------
    // Codepoints the user committed, from WM_CHAR (which is also how Windows
    // delivers the result of an IME composition to an app that does not own the
    // composition itself). Kept as a queue across frames: nuklear only accepts
    // NK_INPUT_MAX (16) bytes of text per frame, so a long IME commit drains over
    // a few frames instead of losing characters.
    u32   cps[TS_CPS_CAP];
    u32   cpHead, cpTail;             // circular buffer indices (cap is a power of two)
    u32   pendingHigh;                // UTF-16 high surrogate awaiting its pair
    bool  keyEdge[TS_KEY_COUNT];      // one-frame presses, consumed by nkd3d_input
    bool  escEdge;                    // ESC: quit, or defocus the field being typed in
    bool  imeComposing;               // between WM_IME_STARTCOMPOSITION and END
    i32   imeAnchorX, imeAnchorY;     // where to put the candidate window (client px)
    bool  uiTextFocus;                // mirrored from the UI backend each frame
};

bool win_create(WinState* w, const char* title, u32 width, u32 height);
void win_destroy(WinState* w);

// Pumps messages. Returns false once the window was closed.
bool win_poll(WinState* w);

// Clears per-frame deltas/edge flags. Call AFTER handling input for the frame.
void win_end_frame(WinState* w);

// Drains committed codepoints into `out` as UTF-8 and returns the byte count (NUL
// terminated, excluded). Stops at whatever the buffer can hold, so nothing is lost:
// nuklear only accepts NK_INPUT_MAX (16) bytes of text per frame and a long IME
// commit simply keeps draining on the following frames.
int win_take_text_utf8(WinState* w, char* out, int capBytes);

// Native open-file dialog for the paintable formats (.glb/.gltf/.obj -- see
// mesh_load_any; .stl is deliberately absent: no UVs means no paint target).
// Returns false on cancel. The W variant is deliberate: the A variant converts the
// Unicode shell path through the system ANSI code page and mangles CJK into '?'.
// The returned path is UTF-8, the currency of ts_create_file. `titleUtf8` and the two
// filter descriptions are UTF-8 and localised by the caller (the dialog is the first
// thing a Chinese user sees, and an English "Open model" there is a visible lie).
bool win_pick_file_model(HWND owner, char* outPath, size_t cap,
                         const char* titleUtf8, const char* filterDescUtf8, const char* allDescUtf8);

// Generic form of the same dialog for arbitrary ASCII extension patterns
// ("*.png;*.jpg;..."). Descriptions and title are UTF-8 like above.
bool win_pick_file(HWND owner, char* outPath, size_t cap,
                   const char* titleUtf8, const char* filterDescUtf8,
                   const char* filterExtUtf8, const char* allDescUtf8);

// Title bar. Must be the W API: the A version renders a UTF-8 model path through the
// system ANSI code page, so a Chinese model file shows as '?' in the title.
void win_set_title(HWND hwnd, const char* utf8);

// Clipboard through CF_UNICODETEXT (not CF_TEXT: an ACP round trip would destroy CJK).
bool win_clipboard_copy(const char* utf8, int len);
int  win_clipboard_paste(char* utf8Out, int capBytes);   // bytes written (excl. NUL), 0 = nothing

#endif // TS_WINDOW_H
