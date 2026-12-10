#include "ts_window.h"
#include <commdlg.h>   // WIN32_LEAN_AND_MEAN strips it from windows.h
#include <imm.h>       // IME context: candidate/composition window placement (-limm32)

static WinState* g_win = 0;

static void win_push_rune(WinState* w, u32 cp) {
    u32 next = (w->cpHead + 1) & (TS_CPS_CAP - 1);
    if (next == w->cpTail) return;          // queue full: drop the newest, never corrupt
    w->cps[w->cpHead] = cp;
    w->cpHead = next;
}

static u32 utf8_len_of(u32 cp) { return cp < 0x80u ? 1u : (cp < 0x800u ? 2u : (cp < 0x10000u ? 3u : 4u)); }

static int utf8_encode(u32 cp, char* out) {
    if (cp < 0x80u) { out[0] = (char)cp; return 1; }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6)); out[1] = (char)(0x80u | (cp & 0x3Fu)); return 2;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12)); out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu)); return 3;
    }
    out[0] = (char)(0xF0u | (cp >> 18)); out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu)); out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

int win_take_text_utf8(WinState* w, char* out, int capBytes) {
    if (!out || capBytes <= 0) return 0;
    out[0] = 0;
    int used = 0;
    while (w->cpTail != w->cpHead) {
        u32 cp = w->cps[w->cpTail];
        int len = (int)utf8_len_of(cp);
        if (used + len >= capBytes) break;          // keep room for the NUL
        utf8_encode(cp, out + used);
        used += len;
        w->cpTail = (w->cpTail + 1) & (TS_CPS_CAP - 1);
    }
    out[used] = 0;
    if (w->cpTail == w->cpHead) { w->cpTail = w->cpHead = 0; }   // drained: rewind
    return used;
}

// Where the IME should draw the in-progress pinyin and the candidate list. A native
// Win32 app that does not own the composition string has to say where its caret is;
// ThunderSkin's caret belongs to nuklear, which does not expose a widget's rect to the
// backend, so the anchor is the point the user clicked to focus the field (recorded by
// the app on the focus transition). Client coordinates, as ImmSetCompositionWindow wants.
static void ime_place(HWND hwnd, WinState* w) {
    if (!w) return;
    HIMC himc = ImmGetContext(hwnd);
    if (!himc) return;
    POINT pt; pt.x = w->imeAnchorX; pt.y = w->imeAnchorY;
    COMPOSITIONFORM cf;
    ZeroMemory(&cf, sizeof(cf));
    cf.dwStyle = CFS_POINT;
    cf.ptCurrentPos = pt;
    ImmSetCompositionWindow(himc, &cf);

    CANDIDATEFORM cd;
    ZeroMemory(&cd, sizeof(cd));
    cd.dwIndex = 0;
    cd.dwStyle = CFS_EXCLUDE;
    cd.ptCurrentPos = pt;
    cd.rcArea.left = pt.x - 4; cd.rcArea.top = pt.y - 20;
    cd.rcArea.right = pt.x + 8; cd.rcArea.bottom = pt.y + 4;
    ImmSetCandidateWindow(himc, &cd);
    ImmReleaseContext(hwnd, himc);
}

static void key_edge(WinState* w, int k) { if (k >= 0 && k < TS_KEY_COUNT) w->keyEdge[k] = true; }

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (g_win) g_win->open = false;
        PostQuitMessage(0);
        return 0;
    case WM_SIZE:
        if (g_win) {
            g_win->w = LOWORD(lp);
            g_win->h = HIWORD(lp);
            g_win->resized = (g_win->w > 0 && g_win->h > 0);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (g_win) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            i32 nx = (short)LOWORD(lp), ny = (short)HIWORD(lp);
            if (!g_win->mouseInside) { g_win->dx = 0; g_win->dy = 0; g_win->mouseInside = true; }
            else { g_win->dx += nx - g_win->mx; g_win->dy += ny - g_win->my; }
            g_win->mx = nx; g_win->my = ny;
        }
        return 0;
    case WM_MOUSELEAVE:
        if (g_win) g_win->mouseInside = false;
        return 0;
    case WM_LBUTTONDOWN: if (g_win) { g_win->lmb = true; SetCapture(hwnd); } return 0;
    case WM_LBUTTONUP:   if (g_win) { g_win->lmb = false; ReleaseCapture(); } return 0;
    case WM_RBUTTONDOWN: if (g_win) { g_win->rmb = true; SetCapture(hwnd); } return 0;
    case WM_RBUTTONUP:   if (g_win) { g_win->rmb = false; ReleaseCapture(); } return 0;
    case WM_MBUTTONDOWN: if (g_win) { g_win->mmb = true; SetCapture(hwnd); } return 0;
    case WM_MBUTTONUP:   if (g_win) { g_win->mmb = false; ReleaseCapture(); } return 0;
    case WM_MOUSEWHEEL:  if (g_win) { g_win->wheel += GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA; } return 0;
    case WM_CHAR: {
        // wp is one UTF-16 code unit. Ideographs outside the BMP (rare hanzi, emoji)
        // arrive as a surrogate pair in two WM_CHAR messages, so the high half waits.
        // Control codes (< 0x20, plus DEL) are shortcuts, never text: Ctrl+A/C/V/X/Z/Y
        // all land here as 0x01..0x1A and must not be inserted into a field.
        if (!g_win) break;
        u32 u = (u32)(wp & 0xFFFF);
        if (u >= 0xD800 && u <= 0xDBFF) { g_win->pendingHigh = u; return 0; }
        u32 cp = u;
        if (u >= 0xDC00 && u <= 0xDFFF) {
            if (g_win->pendingHigh) {
                cp = 0x10000u + ((g_win->pendingHigh - 0xD800u) << 10) + (u - 0xDC00u);
                g_win->pendingHigh = 0;
            } else cp = 0xFFFD;
        } else g_win->pendingHigh = 0;
        if (cp < 0x20 || cp == 0x7F) return 0;
        win_push_rune(g_win, cp);
        return 0;
    }
    case WM_IME_STARTCOMPOSITION:
        if (g_win) g_win->imeComposing = true;
        ime_place(hwnd, g_win);
        break;                       // -> DefWindowProcW: the IME still draws composition
    case WM_IME_COMPOSITION:
        // Only the position is ours to decide. Reading GCS_RESULTSTR here and also
        // taking the WM_CHAR that Windows posts for the same commit would insert every
        // character twice, so the result string is deliberately left to the default path.
        if (g_win) ime_place(hwnd, g_win);
        break;
    case WM_IME_ENDCOMPOSITION:
        if (g_win) g_win->imeComposing = false;
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (g_win) {
            bool c = g_win->ctrl;
            switch (wp) {
                case VK_SPACE:  g_win->space = true; break;
                case VK_SHIFT:  g_win->shift = true; break;
                case VK_CONTROL:g_win->ctrl = true; break;
                case 'C': g_win->keyC = true; if (c) key_edge(g_win, TS_KEY_COPY); break;
                case 'V': g_win->keyV = true; if (c) key_edge(g_win, TS_KEY_PASTE); break;
                case 'Z': g_win->keyZ = true; if (c) key_edge(g_win, TS_KEY_UNDO); break;
                case 'Y': g_win->keyY = true; if (c) key_edge(g_win, TS_KEY_REDO); break;
                case 'F': g_win->keyF = true; break;   // reframe; no Ctrl+F binding exists
                case 'A': if (c) key_edge(g_win, TS_KEY_SELECT_ALL); break;
                case 'X': if (c) key_edge(g_win, TS_KEY_CUT); break;
                case VK_BACK:   key_edge(g_win, TS_KEY_BACKSPACE); break;
                case VK_DELETE: key_edge(g_win, TS_KEY_DELETE); break;
                case VK_LEFT:   key_edge(g_win, c ? TS_KEY_WORD_LEFT : TS_KEY_LEFT); break;
                case VK_RIGHT:  key_edge(g_win, c ? TS_KEY_WORD_RIGHT : TS_KEY_RIGHT); break;
                case VK_UP:     key_edge(g_win, TS_KEY_UP); break;
                case VK_DOWN:   key_edge(g_win, TS_KEY_DOWN); break;
                case VK_HOME:   key_edge(g_win, c ? TS_KEY_TEXT_START : TS_KEY_LINE_START); break;
                case VK_END:    key_edge(g_win, c ? TS_KEY_TEXT_END : TS_KEY_LINE_END); break;
                case VK_RETURN: key_edge(g_win, TS_KEY_ENTER); break;
                case VK_TAB:    key_edge(g_win, TS_KEY_TAB); break;
                case VK_ESCAPE:
                    g_win->escEdge = true;
                    // ESC inside a composition belongs to the IME (it cancels the pinyin),
                    // and ESC in a text field means "done typing". Only an unfocused
                    // viewport may quit: quitting because a Chinese user pressed ESC to
                    // dismiss a candidate list is not a feature.
                    if (!g_win->imeComposing && !g_win->uiTextFocus) PostMessage(hwnd, WM_CLOSE, 0, 0);
                    break;
            }
        }
        return 0;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (g_win) {
            switch (wp) {
                case VK_SPACE: g_win->space = false; break;
                case VK_SHIFT: g_win->shift = false; break;
                case VK_CONTROL: g_win->ctrl = false; break;
            }
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { SetCursor(LoadCursor(0, IDC_ARROW)); return TRUE; }
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool win_create(WinState* w, const char* title, u32 width, u32 height) {
    ZeroMemory(w, sizeof(*w));
    g_win = w;
    w->w = width; w->h = height;

    // Per-monitor DPI awareness: without it Windows scales the client area and the
    // pixel coordinates we hand to the GPU disagree with what the user clicks.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    wchar_t wtitle[256];
    if (ts_to_wide(title, wtitle, 256) <= 0) return false;

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(0);
    wc.hCursor = LoadCursor(0, IDC_ARROW);
    wc.hbrBackground = 0;
    wc.lpszClassName = L"ThunderSkinWnd";
    static ATOM atom = RegisterClassExW(&wc);
    if (!atom) { ts_log(TS_LOG_ERROR, "RegisterClassEx failed gle=%lu", GetLastError()); return false; }

    // Adjust so the CLIENT area is width x height (the window frame would shrink it).
    RECT r = { 0, 0, (LONG)width, (LONG)height };
    AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);

    w->hwnd = CreateWindowExW(0, wc.lpszClassName, wtitle,
                              WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                              CW_USEDEFAULT, CW_USEDEFAULT,
                              r.right - r.left, r.bottom - r.top,
                              0, 0, wc.hInstance, 0);
    if (!w->hwnd) { ts_log(TS_LOG_ERROR, "CreateWindow failed gle=%lu", GetLastError()); return false; }
    w->open = true;
    return true;
}

void win_destroy(WinState* w) {
    if (w->hwnd) { DestroyWindow(w->hwnd); w->hwnd = 0; }
    g_win = 0;
}

bool win_poll(WinState* w) {
    MSG msg;
    while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) { w->open = false; return false; }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return w->open;
}

void win_end_frame(WinState* w) {
    w->dx = w->dy = 0;
    w->wheel = 0;
    w->resized = false;
    w->keyC = w->keyV = w->keyZ = w->keyY = w->keyF = false;
    w->escEdge = false;
    for (int i = 0; i < TS_KEY_COUNT; i++) w->keyEdge[i] = false;
    // The codepoint queue is NOT cleared here: nuklear accepts at most NK_INPUT_MAX
    // (16) bytes of text per frame, so a long IME commit is still draining.
}

void win_set_title(HWND hwnd, const char* utf8) {
    wchar_t wt[1024];
    if (!hwnd || ts_to_wide(utf8, wt, 1024) <= 0) return;
    SetWindowTextW(hwnd, wt);
}

bool win_pick_file(HWND owner, char* outPath, size_t cap,
                   const char* titleUtf8, const char* filterDescUtf8,
                   const char* filterExtUtf8, const char* allDescUtf8) {
    // W-version dialog on purpose: the A-version converts the Unicode shell path through
    // the system ANSI code page, and characters the ACP cannot represent arrive as '?'
    // (measured: a CJK model folder produced 'D:\Downloads\?_M4A4_...' + CreateFileA
    // gle=123). The app's path currency is UTF-8, matching ts_create_file.
    wchar_t wbuf[512];
    ZeroMemory(wbuf, sizeof(wbuf));

    // OPENFILENAME wants "description\0pattern\0description\0pattern\0\0". The patterns
    // are ASCII extensions; only the descriptions are localised.
    wchar_t wtitle[256], wdesc[256], wall[256], wext[256];
    ts_to_wide(titleUtf8 ? titleUtf8 : "Open", wtitle, 256);
    ts_to_wide(filterDescUtf8 ? filterDescUtf8 : "Files", wdesc, 256);
    ts_to_wide(allDescUtf8 ? allDescUtf8 : "All files", wall, 256);
    ts_to_wide(filterExtUtf8 ? filterExtUtf8 : "*.*", wext, 256);
    wchar_t wfilter[640];
    wchar_t* f = wfilter;
    auto put = [&](const wchar_t* s) { while (*s) *f++ = *s++; *f++ = 0; };
    put(wdesc);  put(wext);
    put(wall);   put(L"*.*");
    *f = 0;      // the double NUL that ends the filter block

    OPENFILENAMEW of;
    ZeroMemory(&of, sizeof(of));
    of.lStructSize = sizeof(of);
    of.hwndOwner = owner;
    of.lpstrFilter = wfilter;
    of.lpstrFile = wbuf;
    of.nMaxFile = (DWORD)(sizeof(wbuf) / sizeof(wbuf[0]));
    of.lpstrInitialDir = L"samples";
    of.lpstrTitle = wtitle;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_HIDEREADONLY
               | OFN_NOCHANGEDIR;   // the process cwd must not move: exports and the
                                    // log file are cwd-relative
    if (!GetOpenFileNameW(&of)) {
        // A silent false here is indistinguishable from "the button does nothing" --
        // which is exactly what it looked like. Cancel is normal (CDERR 0); anything
        // else is a dialog failure and must name itself in the log.
        DWORD cde = CommDlgExtendedError();
        if (cde) ts_log(TS_LOG_ERROR, "file dialog failed (CommDlgExtendedError=%lu)", cde);
        else ts_log(TS_LOG_INFO, "file dialog cancelled");
        return false;
    }
    wchar_t wfull[1024];
    DWORD n = GetFullPathNameW(wbuf, 1024, wfull, 0);
    if (!n || n >= 1024) {
        ts_log(TS_LOG_ERROR, "picked path too long to canonicalize");
        return false;
    }
    if (ts_from_wide(wfull, outPath, (int)cap) <= 0) {
        ts_log(TS_LOG_ERROR, "picked path does not fit %u UTF-8 bytes", (u32)cap);
        return false;
    }
    return true;
}

bool win_pick_file_model(HWND owner, char* outPath, size_t cap,
                         const char* titleUtf8, const char* filterDescUtf8, const char* allDescUtf8) {
    return win_pick_file(owner, outPath, cap, titleUtf8, filterDescUtf8,
                         "*.glb;*.gltf;*.obj", allDescUtf8);
}

// --------------------------------------------------------------------------- clipboard
// CF_UNICODETEXT only. CF_TEXT/CF_OEMTEXT would route Chinese through the ANSI code
// page, which is the same loss the file dialog had -- and pasting a Chinese folder
// path into the export field is exactly what this is for.
bool win_clipboard_copy(const char* utf8, int len) {
    if (!utf8 || len <= 0) return false;
    wchar_t wsrc[2048];
    char z[2048];
    if (len >= (int)sizeof(z)) return false;
    memcpy(z, utf8, (size_t)len);
    z[len] = 0;
    if (ts_to_wide(z, wsrc, 2048) <= 0) return false;
    int bytes = (int)((wcslen(wsrc) + 1) * sizeof(wchar_t));
    if (!OpenClipboard(0)) return false;
    bool ok = false;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, (size_t)bytes);
    if (hg) {
        void* p = GlobalLock(hg);
        if (p) {
            memcpy(p, wsrc, (size_t)bytes);
            GlobalUnlock(hg);
            if (!EmptyClipboard()) { ok = false; }
            else ok = SetClipboardData(CF_UNICODETEXT, hg) != 0;
        }
        if (!ok) GlobalFree(hg);
    }
    CloseClipboard();
    return ok;
}

int win_clipboard_paste(char* utf8Out, int capBytes) {
    if (!utf8Out || capBytes <= 0) return 0;
    utf8Out[0] = 0;
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return 0;
    if (!OpenClipboard(0)) return 0;
    int written = 0;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        wchar_t* w = (wchar_t*)GlobalLock(h);
        if (w) { written = ts_from_wide(w, utf8Out, capBytes) > 0 ? (int)strlen(utf8Out) : 0; GlobalUnlock(h); }
    }
    CloseClipboard();
    return written;
}
