#include "ts_window.h"
#include <commdlg.h>   // WIN32_LEAN_AND_MEAN strips it from windows.h

static WinState* g_win = 0;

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
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (g_win) {
            switch (wp) {
                case VK_SPACE:  g_win->space = true; break;
                case VK_SHIFT:  g_win->shift = true; break;
                case VK_CONTROL:g_win->ctrl = true; break;
                case 'C': g_win->keyC = true; break;
                case 'V': g_win->keyV = true; break;
                case 'Z': g_win->keyZ = true; break;
                case 'Y': g_win->keyY = true; break;
                case VK_ESCAPE: PostMessage(hwnd, WM_CLOSE, 0, 0); break;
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
    int n = MultiByteToWideChar(CP_UTF8, 0, title, -1, wtitle, 255);
    if (n <= 0) return false;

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
    w->keyC = w->keyV = w->keyZ = w->keyY = false;
}

bool win_pick_file_model(HWND owner, char* outPath, size_t cap) {
    // W-version dialog on purpose: the A-version converts the Unicode shell path through
    // the system ANSI code page, and characters the ACP cannot represent arrive as '?'
    // (measured: a CJK model folder produced 'D:\Downloads\?_M4A4_...' + CreateFileA
    // gle=123). The app's path currency is UTF-8, matching ts_create_file.
    wchar_t wbuf[512];
    ZeroMemory(wbuf, sizeof(wbuf));
    OPENFILENAMEW of;
    ZeroMemory(&of, sizeof(of));
    of.lStructSize = sizeof(of);
    of.hwndOwner = owner;
    of.lpstrFilter = L"Paintable models (*.glb;*.gltf;*.obj)\0*.glb;*.gltf;*.obj\0All files\0*.*\0";
    of.lpstrFile = wbuf;
    of.nMaxFile = (DWORD)(sizeof(wbuf) / sizeof(wbuf[0]));
    of.lpstrInitialDir = L"samples";
    of.lpstrTitle = L"Open model (.glb/.gltf/.obj)";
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
    int m = WideCharToMultiByte(CP_UTF8, 0, wfull, -1, outPath, (int)cap, 0, 0);
    if (m <= 0) {
        ts_log(TS_LOG_ERROR, "picked path does not fit %u UTF-8 bytes", (u32)cap);
        return false;
    }
    return true;
}
