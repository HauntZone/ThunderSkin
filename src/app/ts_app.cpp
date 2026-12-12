// ThunderSkin entry point: windowed app, headless verification, and export.
//
// Modes
//   windowed            left-drag paints, right/middle-drag orbits, wheel zooms, ESC quits
//   --headless          no window; renders into an offscreen target
//   --screenshot f.png  writes the last frame (model + UI) as PNG
//   --export <dir>      writes the skin folder (textures + .blk) and validates it
//   --selftest          scripted paint/undo/export regression, no human in the loop
//
// Headless exists so the render, the paint pipeline and the export validator can be
// checked by machine. Everything the window can show, headless can prove.

#include "../core/ts_core.h"
#include "../core/ts_m4.h"
#include "../gfx/ts_d3d.h"
#include "../gfx/ts_view.h"
#include "../gfx/ts_nk_d3d11.h"
#include "../model/ts_mesh.h"
#include "../paint/ts_paint.h"
#include "../tex/ts_encode.h"
#include "../wt/ts_wt.h"
#include "../app/ts_window.h"
#include "../app/ts_locale.h"

#include "../../vendor/stb_image_write.h"   // implementation in src/tex/ts_stbw.cpp
#include "../../vendor/stb_image.h"          // implementation in src/tex/ts_stb.cpp
#include <stdio.h>
#include <stdlib.h>
#include <direct.h>
#include <shellapi.h>   // CommandLineToArgvW (WIN32_LEAN_AND_MEAN strips it)

static void usage() {
    printf(
        "ThunderSkin -- War Thunder livery tool (D3D11, C++)\n"
        "\n"
        "usage: thunderskin.exe [options]\n"
        "  --load <file>           model to open: .glb/.gltf/.obj (default samples/122_三_机.glb).\n"
    "                          .stl is refused: no UVs/materials means no paint target.\n"
        "  --headless              no window\n"
        "  --frames <n>            frames to render headless (default 1)\n"
        "  --screenshot <f.png>    write the last frame as PNG\n"
        "  --export <dir>          write the skin folder (textures + .blk) and validate\n"
        "  --fmt <dds|dds32|tga>   exported texture format (default dds = DXT5)\n"
        "  --vehicle <id>          vehicle internal id, i.e. the .blk base name\n"
        "  --template <dir>        a game-generated UserSkins template folder to take\n"
        "                          the from: patterns from (strongly recommended)\n"
        "  --aircraft              validate with aircraft rules (alpha mask, 8192)\n"
        "  --lang <zh|en>          UI language (default: the system UI language)\n"
        "  --no-cjk-font           do not merge a Chinese face into the UI font atlas\n"
        "                          (saves ~190 ms and an 8 MB atlas; turns Chinese\n"
        "                          labels off)\n"
        "  --selftest              scripted paint / undo / export regression, exit code 0 = pass\n"
        "  --paint-demo            stroke across the model, then screenshot (visual proof)\n"
        "  --log-input             log each wheel decision (overUI, dist, panelScrollY) and\n"
        "                          every character the text fields receive\n"
        "  --width <px> --height <px>\n"
        "  --adapter <n>           DXGI adapter index (default: most VRAM)\n"
        "  --ui-scroll <px>        force the sidebar scroll offset (screenshot aid)\n"
        "  --brush-mode <0|1|2>    initial brush mode: colour / mask / decal stamp; the\n"
        "                          decal tip UI only shows in mode 2 (screenshot aid)\n"
        "  --dist <u> --yaw <r> --pitch <r> --pan-x <px> --pan-y <px>\n"
        "                          camera framing; the pan is in screen pixels and is\n"
        "                          applied before the first cam_update (screenshot aid)\n"
        "  --no-vsync --no-ui\n"
        "\n"
        "in window: LEFT drag paints, RIGHT drag orbits, MMB or Shift+RMB drag pans the\n"
        "view, wheel zooms, F reframes, Ctrl+Z undo, ESC quit\n"
        "the sidebar owns the cursor: over it the wheel scrolls the panel and does not zoom,\n"
        "and dragging a slider never paints on the model\n"
        "text fields: click to focus, type or use an IME (Chinese input works through the\n"
        "system input method; Ctrl+C/X/V copy/cut/paste, ESC leaves the field)\n");
}

struct Args {
    const char* load = "samples/122_三_机.glb";
    const char* shot = 0;
    const char* exportDir = 0;
    const char* fmt = "dds";
    const char* vehicle = 0;
    const char* tmpl = 0;
    const char* lang = 0;          // NULL = follow the system UI language
    bool aircraft = false;         // validator rules differ per vehicle class
    u32 width = 1280, height = 800;
    u32 frames = 1;
    bool headless = false;
    bool selftest = false;
    bool paintDemo = false;
    bool logInput = false;
    bool noUI = false;
    bool noCjkFont = false;
    bool vsync = true;
    i32 adapter = -1;
    i32 uiScroll = -1;         // >=0: force the panel scroll offset (screenshot aid)
    int brushMode = 0;         // initial brush mode (screenshot aid: tip UI is mode 2)
    int decalRes = 1;          // decal-layer supersample factor 1/2/4
    f32 dist = 0;
    f32 projScale = 1.0f;
    f32 yaw = 0, pitch = 0;
    bool haveYaw = false, havePitch = false;
    i32 panX = 0, panY = 0;   // initial pan in screen pixels (screenshot aid: proves a
                              // panned camera still picks/fills where the eye sees)
};

// The CRT hands main() argv in the system ANSI code page. On a GBK Windows a Chinese
// "--export D:\涂装导出" is therefore NOT the UTF-8 the app uses as its text currency:
// file I/O still works (ts_to_wide falls back to the ACP for invalid UTF-8), but the
// panel decodes UTF-8 and prints '??' for every byte. Rebuilding argv from
// GetCommandLineW() makes the whole process speak UTF-8, which is what the rest of
// this file assumes.
static int argv_to_utf8(int argc, char** argv, char*** out) {
    int n = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!wargv || n <= 0) { *out = argv; return argc; }
    char** a = (char**)malloc(sizeof(char*) * (size_t)(n + 1));
    if (!a) { LocalFree(wargv); *out = argv; return argc; }
    for (int i = 0; i < n; i++) {
        int need = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, 0, 0, 0, 0);
        a[i] = (char*)malloc((size_t)(need > 0 ? need : 1));
        if (!a[i]) { a[i] = (char*)""; continue; }
        if (need > 0) WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, a[i], need, 0, 0);
        else a[i][0] = 0;
    }
    a[n] = 0;
    LocalFree(wargv);
    *out = a;
    return n;
}

static bool parse_args(int argc, char** argv, Args* a) {    for (int i = 1; i < argc; i++) {
        const char* s = argv[i];
        auto need = [&](const char* name) -> const char* {
            if (i + 1 >= argc) { fprintf(stderr, "missing value for %s\n", name); return 0; }
            return argv[++i];
        };
        if (!strcmp(s, "--load")) { a->load = need(s); }
        else if (!strcmp(s, "--screenshot")) { a->shot = need(s); }
        else if (!strcmp(s, "--export")) { a->exportDir = need(s); }
        else if (!strcmp(s, "--fmt")) { a->fmt = need(s); }
        else if (!strcmp(s, "--vehicle")) { a->vehicle = need(s); }
        else if (!strcmp(s, "--template")) { a->tmpl = need(s); }
        else if (!strcmp(s, "--aircraft")) { a->aircraft = true; }
        else if (!strcmp(s, "--lang")) { a->lang = need(s); }
        else if (!strcmp(s, "--no-cjk-font")) { a->noCjkFont = true; }
        else if (!strcmp(s, "--log-input")) { a->logInput = true; }
        else if (!strcmp(s, "--paint-demo")) { a->paintDemo = true; a->headless = true; }
        else if (!strcmp(s, "--selftest")) { a->selftest = true; a->headless = true; }
        else if (!strcmp(s, "--width")) { a->width = (u32)atoi(need(s)); }
        else if (!strcmp(s, "--height")) { a->height = (u32)atoi(need(s)); }
        else if (!strcmp(s, "--frames")) { a->frames = (u32)atoi(need(s)); }
        else if (!strcmp(s, "--adapter")) { a->adapter = atoi(need(s)); }
        else if (!strcmp(s, "--ui-scroll")) { a->uiScroll = atoi(need(s)); }
        else if (!strcmp(s, "--brush-mode")) { a->brushMode = atoi(need(s)); }
        else if (!strcmp(s, "--decal-res")) { a->decalRes = atoi(need(s)); }
        else if (!strcmp(s, "--dist")) { a->dist = (f32)atof(need(s)); }
        else if (!strcmp(s, "--proj-scale")) { a->projScale = (f32)atof(need(s)); }
        else if (!strcmp(s, "--yaw")) { a->yaw = (f32)atof(need(s)); a->haveYaw = true; }
        else if (!strcmp(s, "--pitch")) { a->pitch = (f32)atof(need(s)); a->havePitch = true; }
        else if (!strcmp(s, "--pan-x")) { a->panX = atoi(need(s)); }
        else if (!strcmp(s, "--pan-y")) { a->panY = atoi(need(s)); }
        else if (!strcmp(s, "--headless")) { a->headless = true; }
        else if (!strcmp(s, "--no-ui")) { a->noUI = true; }
        else if (!strcmp(s, "--no-vsync")) { a->vsync = false; }
        else if (!strcmp(s, "--help") || !strcmp(s, "-h")) { usage(); return false; }
        else { fprintf(stderr, "unknown option: %s\n", s); usage(); return false; }
    }
    return true;
}

static bool write_png(const char* path, const u8* rgba, u32 w, u32 h) {
    u8* rgb = (u8*)malloc((size_t)w * h * 3);
    if (!rgb) return false;
    for (size_t i = 0; i < (size_t)w * h; i++) {
        rgb[i * 3 + 0] = rgba[i * 4 + 0];
        rgb[i * 3 + 1] = rgba[i * 4 + 1];
        rgb[i * 3 + 2] = rgba[i * 4 + 2];
    }
    // Encode to memory, then write through ts_write_file: stbi_write_png() uses
    // fopen() with ACP bytes, which mangles CJK screenshot paths (same class of bug
    // as the model path -- see ts_create_file).
    struct PngBuf { u8* d; int n, cap; };
    auto grow = [](void* ctx, void* data, int size) {
        PngBuf* b = (PngBuf*)ctx;
        if (b->n + size > b->cap) {
            int nc = b->cap ? b->cap * 2 : 1 << 20;
            while (nc < b->n + size) nc *= 2;
            u8* nd = (u8*)realloc(b->d, (size_t)nc);
            if (!nd) return;
            b->d = nd; b->cap = nc;
        }
        memcpy(b->d + b->n, data, (size_t)size);
        b->n += size;
    };
    PngBuf pb = { 0, 0, 0 };
    int okEnc = stbi_write_png_to_func(grow, &pb, (int)w, (int)h, 3, rgb, (int)w * 3);
    free(rgb);
    if (!okEnc || !pb.n) { ts_log(TS_LOG_ERROR, "encoding %s failed", path); free(pb.d); return false; }
    bool ok = ts_write_file(path, pb.d, (size_t)pb.n);
    free(pb.d);
    if (!ok) ts_log(TS_LOG_ERROR, "writing %s failed", path);
    return ok;
}

// _mkdir only makes one level, and export paths are nested (out/<vehicle>).
// Font size in device pixels for the current display DPI. GetDeviceCaps is used rather
// than GetDpiForWindow because it needs no _WIN32_WINNT bump and still returns the
// per-monitor value while the process is Per-Monitor DPI aware.
static f32 uiFontPixelHeight(HWND hwnd) {
    HDC dc = GetDC(hwnd);
    int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    ReleaseDC(hwnd, dc);
    if (dpi < 96 || dpi > 480) dpi = 96;
    return 15.0f * (f32)dpi / 96.0f;
}

static void ensure_dir(const char* path) { ts_mkdir_p(path); }

// ---------------------------------------------------------------------------

// Import resample knob for the decal brush tip: 0 = keep the file's native size.
// Downsampling huge sources keeps VRAM and the mip chain sane; upsampling a tiny
// source adds no detail (the honest sharpness ceiling is the file itself) but lets
// the user normalise everything to one working resolution. The knob is the user's,
// not a hidden constant -- "why is my stamp soft" must have a visible answer.
static const u32 TS_DECAL_RES_EDGE[6] = { 0, 256, 512, 1024, 2048, 4096 };
#define TS_DECAL_RES_COUNT 6

struct AppState {
    f32 brushRadius = 0.25f;
    f32 brushHardness = 0.6f;
    f32 brushOpacity = 0.85f;
    f32 brushColor[4] = { 0.75f, 0.12f, 0.10f, 1.0f };
    int brushMode = 0;           // TS_BRUSH_*: colour / camo mask / decal stamp
    int activeTarget = 0;
    int decalShape = 0;
    int decalCustom = -1;      // >=0: place from painter customTex slot instead of decalShape
    int decalRes = 0;          // index into TS_DECAL_RES_EDGE: import resample edge (0 = native)
    int showTargets = 1;
    int showReport = 1;
    char exportDir[256] = "out/skin";
    char fmt[16] = "dds";
    char vehicle[128] = "";
    char tmplDir[256] = "";
    int lastExportOk = -1;
    u32 exportedFiles = 0;
    u32 panelScrollY = 0;      // observed each frame so wheel routing is testable
    int uiScroll = -1;         // >=0 forces the panel scroll offset (diagnostic screenshots)
    HWND hwnd = 0;             // owner for the file dialog (0 in headless)
    char modelPath[512] = "";  // currently loaded model (title bar + panel)
    char pendingModel[512] = "";// set by the UI button, consumed by the frame loop
    char lastLoadMsg[256] = "";// result of the last swap attempt, shown in the panel:
                               // a failed swap keeps the old model on purpose, and a
                               // run.bat-launched window has no console -- without this
                               // line "nothing happened" is literally what the user sees.
    char note[512] = "";       // the most recent thing the panel must say about an action
                               // that otherwise looked like nothing: a refused language
                               // switch, ...
    u32 renameCount = 0;       // game-name foldings from the last export, one row each:
    char renames[4][128] = {}; // a single long line would be clipped by the panel width
    bool aircraft = false;     // vehicle class for the validator: aircraft carry the
                               // alpha-mask and 8192 rules, ground vehicles do not
    bool textFocus = false;    // a text field owns the keyboard this frame
    bool textDefocus = false;  // ESC was pressed while typing: drop focus after nk_begin
    bool langPending = false;  // the language button was pressed; applied after nk_end
    bool resetView = false;    // the "reset view" button: the frame loop owns the Camera,
                               // build_ui only records the request (as with pendingModel)
};

// ---------------------------------------------------------------------------
// Content matching: the pairing key for nameless models.

// A GLB from the community pipeline can carry no image or material names at all
// (the 122 sample: 42 images, 16 materials, zero names), so from: patterns have
// nothing to bite on and a loaded game template matches nothing -- the export
// then either refuses (honest) or, before bug #26's fix, guessed positionally
// (catastrophic). A game template folder does NOT carry the camo-baked diffuse
// our atlases hold: "Create Camouflage Example" dumps the base diffuse under a
// different camo palette (measured: mean RGB distance ~65 in every orientation,
// bug #27), so pixel comparison cannot pair them. What the two DO share is
// STRUCTURE: the same UV island layout, hence the same island edges. The probe
// below is therefore a palette-invariant one: box luminance to 64x64, take the
// gradient magnitude, normalise by its mean. Identity pairs then sit near zero
// and wrong pairs (different island layouts) far above the margin; a featureless
// texture (the camo tile) is refused outright. Aspect must match exactly
// (cross-multiplied), and the distance must beat the runner-up by a margin --
// an ambiguous match is skipped with a warning, never guessed. Targets that DO
// carry names never enter this path: names stay authoritative wherever they exist.
struct ContentProbe {
    u32 w, h;
    bool featureless;
    f32 g[64 * 64];
};

// Accept ceiling and runner-up margin for the mean normalised-gradient distance.
// Measured on the real 122 game template (bug #27): the five identity pairs sit at
// 0.26..0.56 with runner-up margins 0.24..0.62, while every wrong pair and the camo
// tile land at >=0.70 -- MAX cuts above the worst identity, MARGIN below the worst
// identity margin, so both gates have room and an ambiguous case still refuses.
static const f32 TS_CONTENT_MAX = 0.60f;
static const f32 TS_CONTENT_MARGIN = 0.15f;

static void probe_grad(const u8* rgba, u32 w, u32 h, ContentProbe* out) {
    out->w = w; out->h = h;
    f32 lum[64 * 64];
    for (u32 y = 0; y < 64; y++) {
        u32 y0 = y * h / 64, y1 = (y + 1) * h / 64; if (y1 <= y0) y1 = y0 + 1;
        for (u32 x = 0; x < 64; x++) {
            u32 x0 = x * w / 64, x1 = (x + 1) * w / 64; if (x1 <= x0) x1 = x0 + 1;
            f32 acc = 0; u32 n = 0;
            for (u32 yy = y0; yy < y1 && yy < h; yy++)
                for (u32 xx = x0; xx < x1 && xx < w; xx++) {
                    const u8* s = rgba + ((size_t)yy * w + xx) * 4;
                    acc += 0.2126f * s[0] + 0.7152f * s[1] + 0.0722f * s[2]; n++;
                }
            lum[y * 64 + x] = n ? acc / (f32)n : 0.0f;
        }
    }
    f32 mean = 0;
    for (u32 y = 0; y < 64; y++)
        for (u32 x = 0; x < 64; x++) {
            f32 gx = (x + 1 < 64) ? lum[y * 64 + x + 1] - lum[y * 64 + x] : 0.0f;
            f32 gy = (y + 1 < 64) ? lum[(y + 1) * 64 + x] - lum[y * 64 + x] : 0.0f;
            if (gx < 0) gx = -gx;
            if (gy < 0) gy = -gy;
            out->g[y * 64 + x] = gx + gy;
            mean += out->g[y * 64 + x];
        }
    mean /= (f32)(64 * 64);
    out->featureless = mean < 0.75f;      // a flat tile carries no layout to match on
    if (mean > 1e-4f) for (u32 i = 0; i < 64 * 64; i++) out->g[i] /= mean;
}

// The template's texture files arrive through the W-family path (the folder can
// be Chinese), then stb decodes from memory: stbi's own fopen is ACP and would
// silently "find" nothing on a CJK path -- the FindFirstFileA family of trap.
// TGA support in the vendored stb build is deliberate: game templates ship .tga.
static bool probe_decode_file(const char* path, ContentProbe* out) {
    FILE* f = ts_fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > (512 << 20)) { fclose(f); return false; }
    u8* buf = (u8*)malloc((size_t)sz);
    if (!buf) { fclose(f); return false; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    int w = 0, h = 0, ch = 0;
    u8* px = (got == (size_t)sz) ? stbi_load_from_memory(buf, (int)got, &w, &h, &ch, 4) : 0;
    free(buf);
    if (!px || w <= 0 || h <= 0) { if (px) stbi_image_free(px); return false; }
    probe_grad(px, (u32)w, (u32)h, out);
    stbi_image_free(px);
    return true;
}

static bool probe_of_target(Painter* pn, TargetPaint* tp, ContentProbe* out) {
    u8* buf = (u8*)malloc((size_t)tp->w * tp->h * 4);
    if (!buf) return false;
    bool ok = tex_readback_rgba8(pn->gfx, &tp->base, buf);
    if (ok) probe_grad(buf, tp->w, tp->h, out);
    free(buf);
    return ok;
}

static f32 probe_dist(const ContentProbe* a, const ContentProbe* b) {
    f32 s = 0;
    for (u32 i = 0; i < 64 * 64; i++) { f32 d = a->g[i] - b->g[i]; s += d < 0 ? -d : d; }
    return s / (f32)(64 * 64);
}

static bool probe_aspect_same(const ContentProbe* a, u32 w, u32 h) {
    return (u64)a->w * h == (u64)w * a->h;   // exact: 2048x1024 and 1024x512 are the same aspect
}

// DDS header width/height without decoding anything (validation and test locks).
static bool dds_dims(const char* path, u32* w, u32* h) {
    FILE* f = ts_fopen(path, "rb");
    if (!f) return false;
    u8 hd[20]; size_t g = fread(hd, 1, 20, f); fclose(f);
    if (g < 20 || memcmp(hd, "DDS ", 4)) return false;
    *h = (u32)hd[12] | ((u32)hd[13] << 8) | ((u32)hd[14] << 16) | ((u32)hd[15] << 24);
    *w = (u32)hd[16] | ((u32)hd[17] << 8) | ((u32)hd[18] << 16) | ((u32)hd[19] << 24);
    return true;
}

// Runs the export: read every composited target, write it in the chosen format under
// the names the .blk expects, emit the .blk, then validate against the official rules.
// `outReport` (optional) receives the validation result: the file names in the .blk are
// rewritten to the chosen format on a local copy, so a caller that validated the folder
// itself with the original template would compare .tga expectations against .dds files.
static int run_export(Painter* pn, TsTemplate* tmpl, AppState* st, const char* fmt, Arena* scratch,
                      TsReport* outReport = 0) {
    if (!tmpl->loaded || tmpl->ruleCount == 0) {
        ts_log(TS_LOG_ERROR, "export: no template rules");
        st->lastExportOk = 0;
        return 1;
    }

    // A folded name is the difference between "the game cannot load this" and a
    // working skin, and it changes what the user typed -- so it has to be said out
    // loud in the panel, not only in a log file nobody opens. Recorded here rather
    // than in the button handler so the headless --export path reports it too.
    st->renameCount = 0;
    for (u32 i = 0; i < tmpl->renameCount && st->renameCount < 4; i++) {
        snprintf(st->renames[st->renameCount], sizeof(st->renames[0]), "%s", tmpl->renames[i]);
        st->renameCount++;
        ts_log(TS_LOG_WARN, "renamed for the game: %s", tmpl->renames[i]);
    }
    ensure_dir(st->exportDir);

    // The output contract is "exactly one .blk and the textures it references".
    // Re-exporting after a model swap used to leave yesterday's .blk and atlases
    // beside today's -- the validator then (correctly) failed the folder on two
    // .blk files and unreferenced textures, and the GAME would have picked an
    // arbitrary one. Sweep the file types this tool writes before writing ours.
    {
        u32 swept = 0;
        const char* pats[3] = { "*.blk", "*.dds", "*.tga" };
        for (int e = 0; e < 3; e++) {
            char pat[600];
            snprintf(pat, sizeof(pat), "%s/%s", st->exportDir, pats[e]);
            TsFind fd;
            if (!ts_find_first(pat, &fd)) continue;
            do {
                if (fd.isDir) continue;
                char old[600];
                snprintf(old, sizeof(old), "%s/%s", st->exportDir, fd.name);
                wchar_t wold[1024];
                if (ts_to_wide(old, wold, 1024) && DeleteFileW(wold)) swept++;
            } while (ts_find_next(&fd));
            ts_find_close(&fd);
        }
        if (swept) ts_log(TS_LOG_INFO, "export: replaced %u stale file(s) in %s", swept, st->exportDir);
    }

    // The .blk must name the files we actually write, so the extension follows the
    // chosen format, and rules that match no paint target are DROPPED from the copy:
    // a .blk referencing a file that was never written is exactly what the validator
    // (rightly) fails the folder on. The template itself keeps its original names.
    TsTemplate out = *tmpl;
    out.ruleCount = 0;
    const char* ext = !strcmp(fmt, "tga") ? ".tga" : ".dds";

    u32 written = 0, skipped = 0;
    static ContentProbe tprobe[TS_MAX_TARGETS];   // per-run base-texture probes
    static bool thave[TS_MAX_TARGETS];
    for (u32 k = 0; k < TS_MAX_TARGETS; k++) thave[k] = false;
    for (u32 i = 0; i < tmpl->ruleCount; i++) {
        const TsRule& ru = tmpl->rules[i];
        TargetPaint* tp = 0;
        if (tmpl->synthesized) {
            // A synthesised template has exactly one rule per paintable target, in
            // target order, and its names may be folded past recognition (a CJK
            // material name always is) -- index pairing is the only mapping that
            // exists, and by construction it is the right one.
            if (i < pn->tpCount) tp = &pn->tp[i];
        } else {
            // A loaded game template carries the game's INTERNAL texture names in
            // from: ("object_122tm_body_c*"); match the pattern stem as a prefix of
            // the target's texture name (wt_rule_matches). Positional pairing here
            // is forbidden and was measured to be catastrophic: .blk rule order has
            // nothing to do with target order, so the old tp[i] fallback silently
            // wrote the 256x256 headlight atlas into object_122tm_body.dds (and
            // every check still passed, bug #26). No match -> skip and say so.
            for (u32 k = 0; k < pn->tpCount; k++) {
                const char* name = pn->mesh->targets[pn->tp[k].target].mtlName;
                if (wt_rule_matches(ru.from, name)) { tp = &pn->tp[k]; break; }
            }
            // Content fallback for NAMELESS targets (bug #27): the template folder
            // ships the game's own textures, and a target's base atlas is a
            // resampled copy of exactly one of them. Aspect gate + margin keep this
            // a measurement, not a guess.
            if (!tp && tmpl->folder[0]) {
                char rpath[600];
                snprintf(rpath, sizeof(rpath), "%s/%s", tmpl->folder, ru.to);
                ContentProbe rp;
                if (probe_decode_file(rpath, &rp) && !rp.featureless) {
                    f32 best = 1e9f, second = 1e9f; TargetPaint* bt = 0;
                    for (u32 k = 0; k < pn->tpCount && k < TS_MAX_TARGETS; k++) {
                        TargetPaint* tk = &pn->tp[k];
                        if (pn->mesh->targets[tk->target].mtlName[0]) continue;  // names stay authoritative
                        if (!probe_aspect_same(&rp, tk->w, tk->h)) continue;
                        if (!thave[k]) thave[k] = probe_of_target(pn, tk, &tprobe[k]);
                        if (!thave[k] || tprobe[k].featureless) continue;
                        f32 d = probe_dist(&rp, &tprobe[k]);
                        if (d < best) { second = best; best = d; bt = tk; }
                        else if (d < second) second = d;
                    }
                    if (bt && best <= TS_CONTENT_MAX && (second - best) >= TS_CONTENT_MARGIN) {
                        tp = bt;
                        ts_log(TS_LOG_INFO,
                               "export: rule %u (from '%s') matched target %u by texture content (dist %.3f, runner-up %.3f)",
                               i, ru.from, tp->target, best, second);
                    } else if (bt) {
                        ts_log(TS_LOG_WARN,
                               "export: rule %u (from '%s') content match not conclusive (best %.3f on target %u, runner-up %.3f) -- skipped",
                               i, ru.from, best, bt->target, second);
                    }
                }
            }
        }
        if (!tp) {
            skipped++;
            ts_log(TS_LOG_WARN, "export: rule %u (from '%s') matched no paint target -- omitted from the export%s",
                   i, ru.from,
                   tmpl->synthesized ? "" : " (target textures nameless? the .obj of the same model keeps file names)");
            continue;
        }

        TsRule& o = out.rules[out.ruleCount++];
        o = ru;
        char* dot = strrchr(o.to, '.');
        if (dot) *dot = 0;
        strncat(o.to, ext, sizeof(o.to) - strlen(o.to) - 1);

        size_t bytes = (size_t)tp->w * tp->h * 4;
        u8* px = (u8*)arena_push(scratch, bytes, 16);
        if (!px || !painter_readback(pn, tp->target, px)) {
            ts_log(TS_LOG_ERROR, "export: readback failed"); st->lastExportOk = 0; return 1;
        }

        char path[512];
        snprintf(path, sizeof(path), "%s/%s", st->exportDir, o.to);
        if (!wt_write_texture(path, fmt, px, tp->w, tp->h, scratch)) {
            ts_log(TS_LOG_ERROR, "export: write %s failed", path); st->lastExportOk = 0; return 1;
        }
        written++;
    }
    if (!written) {
        ts_log(TS_LOG_ERROR, "export: nothing written -- none of the %u template rule(s) matched a paint target",
               tmpl->ruleCount);
        st->lastExportOk = 0;
        if (outReport) {
            ZeroMemory(outReport, sizeof(*outReport));
            outReport->count = 1;
            outReport->worst = TS_V_ERROR;
            outReport->issues[0].severity = TS_V_ERROR;
            snprintf(outReport->issues[0].msg, sizeof(outReport->issues[0].msg),
                     "nothing written: no template rule matched a paint target");
        }
        return 1;
    }
    if (!wt_template_write(&out, st->exportDir)) { st->lastExportOk = 0; return 1; }

    TsReport rep;
    wt_validate(&rep, st->exportDir, &out, st->aircraft, skipped);
    if (outReport) *outReport = rep;
    st->lastExportOk = (rep.worst == TS_V_ERROR) ? 0 : 1;
    st->exportedFiles = written;
    for (u32 i = 0; i < rep.count; i++)
        ts_log(rep.issues[i].severity, "[%s] %s", wt_severity_name(rep.issues[i].severity), rep.issues[i].msg);
    return rep.worst == TS_V_ERROR ? 1 : 0;
}

// ---------------------------------------------------------------------------

// Camera framing overrides from the command line, applied after every cam_init (startup
// and swap_model alike) so a scripted --yaw/--pan-x view survives a model switch instead
// of silently snapping back to the default framing on the next frame.
// cam_pan runs BEFORE cam_update on purpose: its basis comes from yaw/pitch, so panning a
// camera that has never been through cam_update works. That order is not optional in the
// other direction -- cam_init zeroes eye/view/viewProj and only cam_update fills them. A
// zero viewProj still PICKS fine (cam_ray rebuilds its basis from the scalars) but every
// stamp then rasterizes with a garbage depth remap and writes nothing -- "stroke changed
// 0 texels" with a healthy-looking pick. Measured in the selftest.
static void apply_cam_args(Camera* cam, const Args& a, u32 vpW, u32 vpH) {
    if (a.dist > 0) cam->dist = a.dist;
    if (a.haveYaw) cam->yaw = a.yaw;
    if (a.havePitch) cam->pitch = a.pitch;
    if (a.panX || a.panY) cam_pan(cam, a.panX, a.panY, vpW, vpH);
    cam_update(cam, vpH ? (f32)vpW / (f32)vpH : 1.0f);
}

// ---------------------------------------------------------------------------

// Runtime model switch. The new file is parsed into a SEPARATE MeshDB first, so a bad
// path or a non-GLB file cannot destroy the working model: teardown of the old chain
// (painter -> view -> mesh) only starts after the parse succeeds. Rebuilding the view
// and painter after teardown is OOM-class territory (same GPU calls that already
// succeeded once); if it still fails there is nothing coherent left to show, so log
// and exit rather than run on a half-built pipeline.
// Mirrors the startup wiring on purpose: create view, create painter, then re-hook
// view.tv[i].paintSrv to the painter's composite SRVs -- without that last step
// painting is invisible in the viewport (the bug the startup comment documents).
static bool swap_model(Gfx* gfx, MeshDB* mesh, View* view, Painter* pn, Camera* cam,
                       AppState* st, const Args& a, const char* path, u32 vpW, u32 vpH) {
    MeshDB nm;
    if (!mesh_load_any(&nm, path)) { ts_log(TS_LOG_ERROR, "model load failed: %s", path); return false; }

    painter_destroy(pn);
    view_destroy(view);
    mesh_free(mesh);
    *mesh = nm;

    if (!view_create(view, gfx, mesh) || !painter_init(pn, gfx, mesh) || !painter_build_picking(pn)) {
        ts_log(TS_LOG_ERROR, "cannot rebuild view/painter for %s", path);
        exit(3);
    }
    for (u32 i = 0; i < view->tvCount; i++) {
        for (u32 k = 0; k < pn->tpCount; k++)
            if (pn->tp[k].target == view->tv[i].target) { view->tv[i].paintSrv = pn->tp[k].composite.srv; break; }
    }

    cam_init(cam, mesh);      // reframe: the old camera was fitted to the old bbox
    // apply_cam_args ends in cam_update, which is NOT optional here -- see its comment.
    // The viewport is passed so a scripted --pan-x keeps its 1:1 screen scale.
    apply_cam_args(cam, a, vpW, vpH);

    snprintf(st->modelPath, sizeof(st->modelPath), "%s", path);
    st->activeTarget = 0;
    st->decalCustom = -1;                    // imported decal textures died with the old painter
    st->lastExportOk = -1;                     // old export verdict says nothing about the new model
    mesh_report(mesh);
    ts_log(TS_LOG_INFO, "model switched to %s (paint state and undo history reset)", path);
    return true;
}

// ---------------------------------------------------------------------------

// The UI language is only as good as the font atlas. A codepoint with no glyph in
// nuklear is an invisible blank -- not a box, not an error -- so offering Chinese
// labels the atlas cannot draw would produce a panel that looks broken. This is the
// single place where the backend's answer (n->cjk) and the user's wish (tsLang) are
// reconciled, and it says out loud why Chinese was refused.
static void apply_ui_language(NkD3D11* nk, AppState* st) {
    tsCjkAvailable = (nk && nk->cjk) ? 1 : 0;
    if (tsLang == TS_LANG_ZH && !tsCjkAvailable) {
        tsLang = TS_LANG_EN;
        snprintf(st->note, sizeof(st->note), "%s", TS(NO_CJK_FONT));
        ts_log(TS_LOG_WARN, "Chinese UI requested, but no CJK face was baked into the atlas: staying in English");
    }
}

// ---------------------------------------------------------------------------

static void build_ui(NkD3D11* n, Painter* pn, TsTemplate* tmpl, AppState* st,
                     const char* modelPath, const MeshDB* m, f64 fps, u32 w, u32 h,
                     const M4& viewProj) {
    struct nk_context* c = n->ctx;
    f32 scale = n->uiScale > 0.5f ? n->uiScale : 1.0f;
    // The panel is 700 px tall by design, but never taller than the viewport: on a
    // short window the export section fell off the bottom edge and no amount of
    // scrolling could reach it, because the scroll range is measured against the
    // window's own height.
    f32 panelH = NK_MIN(700.0f * scale, (f32)h - 24.0f);
    if (!nk_begin(c, "ThunderSkin", nk_rect(12, 12, 372 * scale, panelH),
                  NK_WINDOW_BORDER | NK_WINDOW_MOVABLE | NK_WINDOW_TITLE)) return;

    // Record where the panel actually is (it is movable), so the input layer can refuse
    // to zoom or paint when the cursor is over it.
    nkd3d_mark_panel(n);

    // Record the panel's own scroll offset. This is what lets a scripted test assert
    // "wheeling over the model did NOT scroll the sidebar" instead of trusting a human.
    {
        nk_uint sx = 0, sy = 0;
        nk_window_get_scroll(c, &sx, &sy);
        st->panelScrollY = (u32)sy;
        // Diagnostic knob (--ui-scroll <px>): lets a headless screenshot show the part
        // of the panel that is scrolled out of view, which is how the export section got
        // verified without a human clicking. Same role --proj-scale plays for the camera.
        if (st->uiScroll >= 0) nk_window_set_scroll(c, 0, (nk_uint)st->uiScroll);
    }

    // ESC inside a text field means "done typing" (see WndProc): the field is dropped
    // here because nk_edit_unfocus() acts on the window being built, which only exists
    // between nk_begin and nk_end.
    if (st->textDefocus) { nkd3d_unfocus_text(n); st->textDefocus = false; }
    st->textFocus = false;
    auto noteFocus = [&]() { if (nkd3d_text_focused(n)) st->textFocus = true; };

    char line[256];
    nk_layout_row_dynamic(c, (f32)20 * scale, 1);
    nk_label(c, modelPath, NK_TEXT_LEFT);
    // Own layout row (nuklear: one widget per row_dynamic call). The swap itself is
    // deferred to the frame loop via st->pendingModel -- never tear down the painter
    // while nuklear still holds references into it, and never mid-stroke.
    // Two buttons share this row, so it must declare exactly two columns: a widget past
    // the column count gets zero width and disappears without an error.
    nk_layout_row_dynamic(c, (f32)24 * scale, 2);
    if (nk_button_label(c, TS(LOAD_MODEL))) {
        char p[512] = "";
        if (win_pick_file_model(st->hwnd, p, sizeof(p), TS(DLG_MODEL_TITLE),
                                TS(DLG_MODEL_FILTER), TS(DLG_ALL_FILTER)))
            snprintf(st->pendingModel, sizeof(st->pendingModel), "%s", p);
    }
    // The way back from a pan (and from any orbit/zoom). Deferred like the model swap:
    // build_ui never touches the Camera, it only raises the flag the frame loop reads.
    if (nk_button_label(c, TS(VIEW_RESET))) st->resetView = true;
    // Language switch. Offered in the *other* language's words ("切换为 English" while
    // Chinese is active) so the button is always understandable, and it is applied
    // after nk_end so no widget is ever built with a table that changed underneath it.
    nk_layout_row_dynamic(c, (f32)24 * scale, 1);
    if (nk_button_label(c, TS(LANG_SWITCH))) st->langPending = true;
    if (st->lastLoadMsg[0]) {
        nk_layout_row_dynamic(c, (f32)18 * scale, 1);
        nk_label(c, st->lastLoadMsg, NK_TEXT_LEFT);
    }
    if (st->note[0]) {
        nk_layout_row_dynamic(c, (f32)18 * scale, 1);
        nk_label(c, st->note, NK_TEXT_LEFT);
    }
    snprintf(line, sizeof(line), TS(TRI_STAT),
             m->triTotal, m->flatTris, pn->tpCount);
    nk_label(c, line, NK_TEXT_LEFT);
    snprintf(line, sizeof(line), TS(PERF_STAT), fps, w, h,
             (unsigned long long)pn->strokesApplied);
    nk_label(c, line, NK_TEXT_LEFT);
    snprintf(line, sizeof(line), TS(TEMPLATE),
             tmpl->loaded ? tmpl->note : TS(TEMPLATE_NONE));
    nk_label(c, line, NK_TEXT_LEFT);

    nk_layout_row_dynamic(c, (f32)6 * scale, 1); nk_spacing(c, 1);

    // ---- brush
    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    nk_label(c, TS(SEC_BRUSH), NK_TEXT_LEFT);
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, TS(RADIUS), NK_TEXT_LEFT);
    nk_labelf(c, NK_TEXT_LEFT, "%.3f", st->brushRadius);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    nk_slider_float(c, 0.01f, &st->brushRadius, 2.0f, 0.01f);
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, TS(HARDNESS), NK_TEXT_LEFT);
    nk_labelf(c, NK_TEXT_LEFT, "%.2f", st->brushHardness);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    nk_slider_float(c, 0.0f, &st->brushHardness, 1.0f, 0.01f);
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, TS(OPACITY), NK_TEXT_LEFT);
    nk_labelf(c, NK_TEXT_LEFT, "%.2f", st->brushOpacity);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    nk_slider_float(c, 0.05f, &st->brushOpacity, 1.0f, 0.01f);

    nk_layout_row_dynamic(c, (f32)20 * scale, 1);
    nk_label(c, TS(COLOUR), NK_TEXT_LEFT);
    nk_layout_row_dynamic(c, (f32)24 * scale, 1);
    struct nk_colorf col;
    col.r = st->brushColor[0]; col.g = st->brushColor[1]; col.b = st->brushColor[2]; col.a = 1.0f;
    // nk_color_picker takes and returns the colour by value in this nuklear version.
    col = nk_color_picker(c, col, NK_RGBA);
    st->brushColor[0] = col.r; st->brushColor[1] = col.g; st->brushColor[2] = col.b;
    // The two modes are separate because in WT the albedo alpha is the camouflage mask.
    // One widget per row: nuklear gives the second widget in a single-column row no
    // space at all, which is why these were invisible before.
    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    if (nk_option_label(c, TS(MODE_COLOUR), st->brushMode == TS_BRUSH_COLOUR)) st->brushMode = TS_BRUSH_COLOUR;
    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    if (nk_option_label(c, TS(MODE_MASK), st->brushMode == TS_BRUSH_MASK)) st->brushMode = TS_BRUSH_MASK;
    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    if (nk_option_label(c, TS(MODE_DECAL), st->brushMode == TS_BRUSH_DECAL)) st->brushMode = TS_BRUSH_DECAL;

    // PS-style layer stack of the ACTIVE paint target: strokes land in the active
    // layer, the composite folds the stack bottom-up, so hide/opacity edits are live.
    // One widget per column of its row (nuklear zeroes any extra widget in a row).
    {
        TargetPaint* lt = (pn->activeTarget >= 0 && (u32)pn->activeTarget < pn->tpCount)
                              ? &pn->tp[pn->activeTarget] : 0;
        if (lt) {
            nk_layout_row_dynamic(c, (f32)18 * scale, 1);
            nk_label(c, TS(SEC_LAYERS), NK_TEXT_LEFT);
            for (u32 i = 0; i < lt->layerCount; i++) {
                char nm[40], sel[48];
                snprintf(nm, sizeof(nm), TS(LAYER_NAME), (int)i + 1);
                snprintf(sel, sizeof(sel), ((int)i == lt->activeLayer) ? "* %s" : "   %s", nm);
                nk_layout_row_dynamic(c, (f32)22 * scale, 2);
                if (nk_button_label(c, sel)) painter_layer_set_active(pn, lt->target, (i32)i);
                if (nk_button_label(c, lt->layerVisible[i] ? TS(LAYER_SHOW) : TS(LAYER_HIDE)))
                    painter_layer_set_visible(pn, lt->target, (i32)i, !lt->layerVisible[i]);
            }
            nk_layout_row_dynamic(c, (f32)22 * scale, 2);
            if (nk_button_label(c, TS(LAYER_ADD))) painter_layer_add(pn, lt->target);
            if (nk_button_label(c, TS(LAYER_DEL))) painter_layer_delete(pn, lt->target, lt->activeLayer);
            nk_layout_row_dynamic(c, (f32)18 * scale, 1);
            nk_label(c, TS(LAYER_OPACITY), NK_TEXT_LEFT);
            nk_layout_row_dynamic(c, (f32)22 * scale, 1);
            f32 lop = lt->layerOpacity[lt->activeLayer];
            if (nk_slider_float(c, 0.0f, &lop, 1.0f, 0.05f))
                painter_layer_set_opacity(pn, lt->target, lt->activeLayer, lop);
        }
    }

    // Decal-brush tip selection lives directly under the mode option that enables it:
    // picking a tip is part of choosing the brush, not a separate panel chapter.
    if (st->brushMode == TS_BRUSH_DECAL) {
        nk_layout_row_dynamic(c, (f32)20 * scale, 1);
        // A model swap destroys the painter (and with it the imported textures), so a
        // stale slot must not survive into stamping: it would silently select no texture.
        if (st->decalCustom >= (i32)pn->customCount) st->decalCustom = -1;
        snprintf(line, sizeof(line), TS(DECAL_SHAPE),
                 st->decalCustom >= 0 ? pn->customName[st->decalCustom] : ts_shape_name(st->decalShape));
        if (nk_combo_begin_label(c, line, nk_vec2(320 * scale, 220 * scale))) {
            nk_layout_row_dynamic(c, (f32)20 * scale, 1);
            for (int s = 0; s < TS_SHAPE_COUNT; s++) {
                char nm[48]; snprintf(nm, sizeof(nm), "%s", ts_shape_name(s));
                if (nk_button_label(c, nm)) { st->decalShape = s; st->decalCustom = -1; }
            }
            for (u32 s = 0; s < pn->customCount; s++) {
                char nm[72]; snprintf(nm, sizeof(nm), "* %s", pn->customName[s]);
                if (nk_button_label(c, nm)) { st->decalCustom = (i32)s; st->decalShape = -1; }
            }
            nk_combo_end(c);
        }
        nk_layout_row_dynamic(c, (f32)20 * scale, 2);
        nk_label(c, TS(DECAL_RES), NK_TEXT_LEFT);
        snprintf(line, sizeof(line), st->decalRes ? "%u" : TS(DECAL_RES_NATIVE),
                 TS_DECAL_RES_EDGE[st->decalRes]);
        if (nk_button_label(c, line)) st->decalRes = (st->decalRes + 1) % TS_DECAL_RES_COUNT;
        nk_layout_row_dynamic(c, (f32)20 * scale, 2);
        nk_label(c, TS(DECAL_LAYER_RES), NK_TEXT_LEFT);
        snprintf(line, sizeof(line), "%ux", pn->decalResK);
        if (nk_button_label(c, line)) {
            // Supersampling the decal/composite layers gives stamps K times more texels
            // to land on: the fix for pixel-starved upscaled stamps. Rebuilding the
            // layers drops existing decal stamps and the undo history; paint survives.
            painter_set_decal_res(pn, pn->decalResK == 1 ? 2 : (pn->decalResK == 2 ? 4 : 1));
            snprintf(st->note, sizeof(st->note), "%s", TS(DECAL_RES_NOTE));
        }
        nk_layout_row_dynamic(c, (f32)20 * scale, 1);
        if (nk_button_label(c, TS(DECAL_IMPORT))) {
            char path[512];
            if (win_pick_file(st->hwnd, path, sizeof(path), TS(DLG_DECAL_TITLE), TS(DLG_DECAL_FILTER),
                              "*.png;*.jpg;*.jpeg;*.tga;*.bmp", TS(DLG_ALL_FILTER))) {
                i32 slot = painter_import_decal_tex(pn, path, TS_DECAL_RES_EDGE[st->decalRes]);
                if (slot >= 0) { st->decalCustom = slot; st->decalShape = -1; }
                else snprintf(st->note, sizeof(st->note), "%s", path);   // panel must say why nothing happened
            }
        }
    }

    // ---- targets
    nk_layout_row_dynamic(c, (f32)6 * scale, 1); nk_spacing(c, 1);
    // The checkbox had no row of its own and inherited the 6px spacing row above it, so
    // its label was clipped and the first button overlapped it (seen in a screenshot).
    nk_layout_row_dynamic(c, (f32)24 * scale, 1);
    nk_checkbox_label(c, TS(SHOW_TARGETS), &st->showTargets);
    if (st->showTargets) {
        for (u32 k = 0; k < pn->tpCount; k++) {
            nk_layout_row_dynamic(c, (f32)22 * scale, 1);
            const TargetInfo* ti = &m->targets[pn->tp[k].target];
            // Do not print a prims-per-target field: that number is not tracked here, and
            // a hardcoded 0 reads as a real measurement.
            snprintf(line, sizeof(line), TS(TARGET_ROW),
                     (i32)k == pn->activeTarget ? ">" : " ", pn->tp[k].target, ti->res, ti->h,
                     ti->triCount);
            if (nk_button_label(c, line)) { painter_set_active_target(pn, pn->tp[k].target); st->activeTarget = (int)k; }
        }
    }

    // ---- camouflage
    nk_layout_row_dynamic(c, (f32)6 * scale, 1); nk_spacing(c, 1);
    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    nk_label(c, TS(SEC_CAMO), NK_TEXT_LEFT);
    i32 at = pn->activeTarget >= 0 ? pn->tp[pn->activeTarget].target : 0;
    CamoParams& cp = pn->camo[at];

    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    int vis = cp.visible ? 1 : 0;
    nk_checkbox_label(c, TS(ENABLED), &vis);
    if (vis != (cp.visible ? 1 : 0)) { cp.visible = vis != 0; painter_regen_camo(pn, (u32)at, viewProj); }

    // One slider per row. Regeneration is driven only by an actual change: calling
    // painter_regen_camo unconditionally re-rendered a 2048^2 atlas every frame.
    bool camoDirty = false;
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, TS(CAMO_SCALE), NK_TEXT_LEFT);
    nk_labelf(c, NK_TEXT_LEFT, "%.2f", cp.scale);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    { float v = cp.scale; if (nk_slider_float(c, 0.2f, &v, 8.0f, 0.05f)) { cp.scale = v; camoDirty = true; } }
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, TS(CAMO_FEATHER), NK_TEXT_LEFT);
    nk_labelf(c, NK_TEXT_LEFT, "%.2f", cp.feather);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    { float v = cp.feather; if (nk_slider_float(c, 0.0f, &v, 0.6f, 0.01f)) { cp.feather = v; camoDirty = true; } }
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, TS(CAMO_SEED), NK_TEXT_LEFT);
    nk_labelf(c, NK_TEXT_LEFT, "%.1f", cp.seed);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    { float v = cp.seed; if (nk_slider_float(c, 0.0f, &v, 50.0f, 0.1f)) { cp.seed = v; camoDirty = true; } }

    for (int i = 0; i < cp.colorCount; i++) {
        nk_layout_row_dynamic(c, (f32)20 * scale, 1);
        snprintf(line, sizeof(line), TS(CAMO_COLOUR), i + 1);
        nk_label(c, line, NK_TEXT_LEFT);
        nk_layout_row_dynamic(c, (f32)26 * scale, 1);
        struct nk_colorf cc;
        cc.r = cp.color[i][0]; cc.g = cp.color[i][1]; cc.b = cp.color[i][2]; cc.a = 1.0f;
        struct nk_colorf before = cc;
        cc = nk_color_picker(c, cc, NK_RGB);
        if (cc.r != before.r || cc.g != before.g || cc.b != before.b) {
            cp.color[i][0] = cc.r; cp.color[i][1] = cc.g; cp.color[i][2] = cc.b;
            camoDirty = true;
        }
    }
    if (camoDirty) painter_regen_camo(pn, (u32)at, viewProj);

    // ---- export
    nk_layout_row_dynamic(c, (f32)6 * scale, 1); nk_spacing(c, 1);
    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    nk_label(c, TS(SEC_EXPORT), NK_TEXT_LEFT);
    // Every field gets a label row of its own. Four bare edit boxes in a row are not
    // self-describing, and a Chinese user pasting a path into the wrong one exports a
    // skin nobody can find.
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    nk_label(c, TS(EXPORT_DIR), NK_TEXT_LEFT);
    nk_layout_row_dynamic(c, (f32)20 * scale, 1);
    nk_edit_string_zero_terminated(c, NK_EDIT_FIELD, st->exportDir, sizeof(st->exportDir), nk_filter_default);
    noteFocus();
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    nk_label(c, TS(TMPL_DIR), NK_TEXT_LEFT);
    nk_layout_row_dynamic(c, (f32)20 * scale, 1);
    nk_edit_string_zero_terminated(c, NK_EDIT_FIELD, st->tmplDir, sizeof(st->tmplDir), nk_filter_default);
    noteFocus();
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, TS(EXPORT_FORMAT), NK_TEXT_LEFT);
    nk_label(c, TS(VEHICLE_ID), NK_TEXT_LEFT);
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_edit_string_zero_terminated(c, NK_EDIT_FIELD, st->fmt, sizeof(st->fmt), nk_filter_default);
    noteFocus();
    nk_edit_string_zero_terminated(c, NK_EDIT_FIELD, st->vehicle, sizeof(st->vehicle), nk_filter_default);
    noteFocus();
    // Vehicle class only changes the VALIDATOR rules (aircraft: alpha must stay
    // mostly white and 8192 sides are allowed); the .blk mechanics are identical
    // for every class, and the from: names come from the template either way.
    nk_layout_row_dynamic(c, (f32)20 * scale, 1);
    st->aircraft = nk_check_label(c, TS(AIRCRAFT_CHK), st->aircraft) != 0;
    nk_layout_row_dynamic(c, (f32)22 * scale, 2);
    if (nk_button_label(c, TS(LOAD_TEMPLATE))) {
        if (st->tmplDir[0]) {
            wt_template_load(tmpl, st->tmplDir);
            // On failure the TEMPLATE line just falls back to "none (synthesise on
            // export)", which reads as "the button did nothing". The note line carries
            // the reason (no .blk found / unreadable) -- same rule as lastLoadMsg.
            if (!tmpl->loaded) snprintf(st->note, sizeof(st->note), "%s", tmpl->note);
        }
    }
    if (nk_button_label(c, TS(DO_EXPORT))) {
        if (!tmpl->loaded) {
            const char* names[TS_MAX_TARGETS]; u32 nn = 0;
            for (u32 k = 0; k < m->targetCount && k < TS_MAX_TARGETS; k++)
                if (m->targets[k].triCount) names[nn++] = m->targets[k].mtlName;
            const char* vid = st->vehicle[0] ? st->vehicle : "skin";
            wt_template_synthesize(tmpl, vid, names, nn);
        } else if (st->vehicle[0]) {
            wt_set_vehicle_id(tmpl, st->vehicle);
        }
        run_export(pn, tmpl, st, st->fmt, &pn->scratch);
    }
    if (st->lastExportOk >= 0) {
        nk_layout_row_dynamic(c, (f32)18 * scale, 1);
        snprintf(line, sizeof(line), TS(EXPORT_RESULT),
                 st->lastExportOk ? TS(V_OK) : TS(V_FAILED), st->exportedFiles, st->exportDir);
        nk_label(c, line, NK_TEXT_LEFT);
    }
    if (st->renameCount) {
        nk_layout_row_dynamic(c, (f32)18 * scale, 1);
        nk_label(c, TS(RENAMED), NK_TEXT_LEFT);
        for (u32 i = 0; i < st->renameCount; i++) {
            nk_layout_row_dynamic(c, (f32)18 * scale, 1);
            nk_label(c, st->renames[i], NK_TEXT_LEFT);
        }
    }
    // One row per label: the panel clips text instead of wrapping it, so a hint that is
    // too long for the panel width is a hint the user never reads.
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    nk_label(c, TS(HINT_MOUSE), NK_TEXT_LEFT);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    nk_label(c, TS(HINT_PAN), NK_TEXT_LEFT);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    nk_label(c, TS(HINT_KEYS), NK_TEXT_LEFT);
    nk_end(c);
}

// ---------------------------------------------------------------------------

int main(int argc, char** argv) {
    // Line-buffer stdout even when redirected to a file, so an external test can read
    // decisions while the app is still running instead of only after it exits.
    setvbuf(stdout, NULL, _IOLBF, 0);
    // UTF-8 console output: otherwise a Chinese label or path printed to a console
    // goes through the OEM code page and arrives as mojibake. thunderskin.log is
    // UTF-8 bytes either way.
    SetConsoleOutputCP(CP_UTF8);
    // The log file is UTF-8 (the app's text currency). Windows Notepad reads UTF-8
    // fine; an ANSI-only editor would need a BOM, which would then have to be
    // stripped on every append, so the bytes stay plain.
    ts_lang_detect();
    char** argvU = argv;
    int argcU = argv_to_utf8(argc, argv, &argvU);
    Args a;
    if (!parse_args(argcU, argvU, &a)) return 1;
    if (a.lang) {
        if (!strcmp(a.lang, "zh") || !strcmp(a.lang, "zh-CN") || !strcmp(a.lang, "zh-Hans")) tsLang = TS_LANG_ZH;
        else if (!strcmp(a.lang, "en")) tsLang = TS_LANG_EN;
        else { fprintf(stderr, "unknown --lang '%s' (expected zh or en)\n", a.lang); return 1; }
    }

    Gfx gfx;
    if (!gfx_create(&gfx, false, a.adapter)) return 2;
    gfx_report(&gfx);

    MeshDB mesh;
    if (!mesh_load_any(&mesh, a.load)) { gfx_destroy(&gfx); return 2; }
    mesh_report(&mesh);

    View view;
    if (!view_create(&view, &gfx, &mesh)) { mesh_free(&mesh); gfx_destroy(&gfx); return 2; }

    Painter pn;
    bool pnOk = painter_init(&pn, &gfx, &mesh);
    if (pnOk) painter_set_decal_res(&pn, (u32)(a.decalRes > 0 ? a.decalRes : 1));
    if (!pnOk || !painter_build_picking(&pn)) {
        ts_log(TS_LOG_ERROR, "painter failed to initialise");
        view_destroy(&view); mesh_free(&mesh); gfx_destroy(&gfx); return 2;
    }
    // The viewport must sample the composited textures, not the imported copies,
    // otherwise painting would be invisible in the window.
    for (u32 i = 0; i < view.tvCount && i < pn.tpCount; i++) {
        for (u32 k = 0; k < pn.tpCount; k++) {
            if (pn.tp[k].target == view.tv[i].target) { view.tv[i].paintSrv = pn.tp[k].composite.srv; break; }
        }
    }

    TsTemplate tmpl; ZeroMemory(&tmpl, sizeof(tmpl));
    if (a.tmpl) wt_template_load(&tmpl, a.tmpl);

    AppState st;
    st.uiScroll = a.uiScroll;
    st.brushMode = (a.brushMode >= 0 && a.brushMode <= 2) ? a.brushMode : 0;
    snprintf(st.modelPath, sizeof(st.modelPath), "%s", a.load);
    snprintf(st.exportDir, sizeof(st.exportDir), "%s", a.exportDir ? a.exportDir : "out/skin");
    snprintf(st.fmt, sizeof(st.fmt), "%s", a.fmt);
    st.aircraft = a.aircraft;
    if (a.vehicle) snprintf(st.vehicle, sizeof(st.vehicle), "%s", a.vehicle);
    if (a.tmpl) snprintf(st.tmplDir, sizeof(st.tmplDir), "%s", a.tmpl);

    Camera cam;
    cam_init(&cam, &mesh);
    apply_cam_args(&cam, a, a.width, a.height);

    // ------------------------------------------------------------ selftest
    if (a.selftest) {
        int fails = 0;
        ts_log(TS_LOG_INFO, "--- selftest: paint / undo / export ---");
        ensure_dir("out");   // decal-tip fixture and export folders land here
        if (pn.tpCount == 0) { ts_log(TS_LOG_ERROR, "no paint targets"); return 1; }

        // Pick FIRST, then bind the test to the target the ray actually hit. Reading
        // pn.tp[0] while the stroke lands on another atlas is exactly how this test
        // reported "stroke changed 0 texels" for a pipeline that was working.
        //
        // The anchor is the LARGEST atlas, not blindly the screen centre. V-12D's body
        // happened to fill the centre; on the 122 the centre ray lands on the gun
        // barrel (a 1024x512 strip) and the +-offset picks that follow leave it, so a
        // probe against the centre's target measured a layer the stroke never touched.
        // Scanning near the centre for a hit on the biggest target keeps every lock on
        // the surface its assertion is about (the AGENTS.md false-0 lesson).
        u32 big = 0;
        for (u32 i = 1; i < pn.tpCount; i++)
            if ((u64)pn.tp[i].w * pn.tp[i].h > (u64)pn.tp[big].w * pn.tp[big].h) big = i;
        Ray r;
        Hit h;
        bool picked = false;
        i32 ax = a.width / 2, ay = a.height / 2;
        f32 aspA = (f32)a.width / (f32)a.height;
        const i32 sr[6] = { 0, 60, 120, 200, 280, 360 };
        for (int ri = 0; ri < 6 && !picked; ri++) {
            i32 nray = ri ? 12 : 1;
            for (int k = 0; k < nray && !picked; k++) {
                f32 ang = 6.2831853f * (f32)k / (f32)nray + ri * 0.35f;
                i32 px = ax + (i32)(sr[ri] * cosf(ang));
                i32 py = ay + (i32)(sr[ri] * sinf(ang));
                if (px < 0 || py < 0 || px >= (i32)a.width || py >= (i32)a.height) continue;
                Ray rr; Hit hh;
                cam_ray(&cam, aspA, px, py, a.width, a.height, &rr);
                if (painter_pick(&pn, rr, &hh) && hh.target == (i32)pn.tp[big].target) {
                    h = hh; ax = px; ay = py; picked = true;
                }
            }
        }
        ts_log(picked ? TS_LOG_INFO : TS_LOG_ERROR,
               "anchor pick on largest target %u: %s at (%d,%d) (tri %u)",
               pn.tp[big].target, picked ? "hit" : "MISS", ax, ay, h.tri);
        if (!picked) {
            cam_ray(&cam, aspA, a.width / 2, a.height / 2, a.width, a.height, &r);
            picked = painter_pick(&pn, r, &h);
            if (!picked) fails++;
        }

        TargetPaint* tpp = nullptr;
        for (u32 i = 0; i < pn.tpCount; i++) if (pn.tp[i].target == (u32)h.target) { tpp = &pn.tp[i]; break; }
        if (!tpp) tpp = &pn.tp[0];
        TargetPaint& tp = *tpp;
        // res*res everywhere was a square-atlas assumption: the 122 ships 1024x512,
        // 1024x256, 512x256, 1024x128 and 64x256 atlases. Buffers are sized for the
        // LARGEST target; every probe indexes (uv * w, uv * h) with stride w.
        u32 res = tp.w, resH = tp.h;
        size_t bytes = (size_t)res * resH * 4;
        size_t bigBytes = (size_t)pn.tp[big].w * pn.tp[big].h * 4;
        if (bigBytes < bytes) bigBytes = bytes;
        u8* before = (u8*)malloc(bigBytes);
        u8* after = (u8*)malloc(bigBytes);
        painter_readback(&pn, tp.target, before);

        if (picked) {
            pn.brush.radius = 0.6f; pn.brush.hardness = 0.9f; pn.brush.opacity = 1.0f;
            pn.brush.color[0] = 1.0f; pn.brush.color[1] = 0.0f; pn.brush.color[2] = 0.0f;
            pn.brush.mode = TS_BRUSH_COLOUR;
            if (!painter_stroke_begin(&pn, h)) fails++;
            // Move along the surface by re-picking a fan of rays near the anchor.
            for (int i = 0; i < 24; i++) {
                Hit h2;
                cam_ray(&cam, 1.0f, ax + i * 3, ay, a.width, a.height, &r);
                if (painter_pick(&pn, r, &h2)) painter_stroke_move(&pn, cam.viewProj, h2);
            }
            painter_stroke_end(&pn);
            painter_readback(&pn, tp.target, after);

            // Layer-level probe: is the paint layer itself empty, or is the composite
            // ignoring it? These two failures need different fixes.
            {
                u8* lay = (u8*)malloc(bytes);
                if (tex_readback_rgba8(&gfx, &tp.layer[0], lay)) {
                    u64 nz = 0;
                    for (size_t i = 0; i < (size_t)res * resH; i++) if (lay[i * 4 + 3]) nz++;
                    ts_log(nz ? TS_LOG_INFO : TS_LOG_ERROR, "paint LAYER has %llu texel(s) with alpha>0",
                           (unsigned long long)nz);
                }
                free(lay);
            }

            u64 changed = 0;
            for (size_t i = 0; i < (size_t)res * resH; i++)
                if (memcmp(before + i * 4, after + i * 4, 4)) changed++;
            ts_log(changed > 100 ? TS_LOG_INFO : TS_LOG_ERROR,
                   "stroke changed %llu texel(s) of %u (%.2f%%)", (unsigned long long)changed, res * resH,
                   100.0 * changed / ((double)res * resH));
            if (changed <= 100) fails++;

            // What-you-click-is-what-you-see lock (bug #15): render one frame from this same
            // camera and sample the pixel the stroke was aimed at. Under back-face culling
            // the picked near face was culled, so this pixel showed the far-side interior
            // while the stroke wrote millions of texels nobody could see. Texel-level
            // assertions alone cannot catch that class of bug.
            {
                Texture off;
                if (tex_create_fmt(&gfx, &off, a.width, a.height, DXGI_FORMAT_R8G8B8A8_UNORM, true, false)) {
                    view_render(&view, &cam, off.rtv, off.w, off.h);
                    gfx_end(&gfx);
                    u8* shot = (u8*)malloc((size_t)off.w * off.h * 4);
                    if (shot && tex_readback_rgba8(&gfx, &off, shot)) {
                        const u8* p = shot + ((size_t)ay * off.w + ax) * 4;
                        bool redSeen = p[0] > 90 && p[1] < 60 && p[2] < 60;
                        ts_log(redSeen ? TS_LOG_INFO : TS_LOG_ERROR,
                               "stroke visible at the picked pixel: rgb(%u,%u,%u)%s",
                               p[0], p[1], p[2],
                               redSeen ? "" : " -- beauty shows a different face than picking hits");
                        if (!redSeen) fails++;
                    }
                    free(shot);
                    tex_destroy(&gfx, &off);
                }
            }

            // Undo must restore byte-exactly -- that is the non-destructive promise.
            painter_undo(&pn);
            painter_readback(&pn, tp.target, after);
            u64 diffAfterUndo = 0;
            for (size_t i = 0; i < (size_t)res * resH; i++)
                if (memcmp(before + i * 4, after + i * 4, 4)) diffAfterUndo++;
            ts_log(diffAfterUndo == 0 ? TS_LOG_INFO : TS_LOG_ERROR,
                   "undo: %s (%llu texel(s) still differ)",
                   diffAfterUndo == 0 ? "byte-exact restore" : "FAILED",
                   (unsigned long long)diffAfterUndo);
            if (diffAfterUndo) fails++;
        }

        // Stroke-continuity lock (the "brush breaks into dashes" fix). The sample model's
        // centre row is paintable for roughly +-72 px around centre; jump to the far edge of
        // that band in ONE move (a gap a whole frame wide) and demand:
        //   density: stamps >= len/(0.33*radius) -- the dead-interpolation bug
        //     (u32-truncating ts_max on a float step) stamped exactly 1 per move
        //     regardless of len, and this assertion was red for it,
        //   placement: both endpoint UVs actually hold paint (per-hit uv/tri give the
        //     stamp its scissor rect; a stale rect or ownership cache shows up as an
        //     empty endpoint).
        if (picked) {
            pn.brush.mode = TS_BRUSH_COLOUR;
            pn.brush.radius = 0.6f; pn.brush.hardness = 0.9f; pn.brush.opacity = 1.0f;
            pn.brush.color[0] = 1.0f; pn.brush.color[1] = 0.0f; pn.brush.color[2] = 0.0f;
            Hit h2; ZeroMemory(&h2, sizeof(h2));
            u32 offPx = 0;
            u64 stampsBefore = 0, stamps = 0;
            // Longest reliable jump first, and it must stay ON the anchor target: a jump
            // onto another atlas writes a layer this probe does not read (measured on the
            // 122, where barrel-centre offsets leave the gun strip).
            for (u32 px = 72; px >= 12 && !offPx; px -= 6) {
                Hit hc;
                cam_ray(&cam, 1.0f, ax + (int)px, ay, a.width, a.height, &r);
                if (painter_pick(&pn, r, &hc) && hc.target == h.target) { offPx = px; h2 = hc; }
            }
            if (!offPx) {
                ts_log(TS_LOG_WARN, "continuity: no reachable second pick near centre, skipped");
            } else {
                f32 len = v3len(v3sub(h2.world, h.world));
                u32 need = (u32)(len / (pn.brush.radius * 0.33f));
                stampsBefore = pn.strokesApplied;
                if (!painter_stroke_begin(&pn, h)) fails++;
                // stroke_begin alone does not stamp -- the window loop lands the first dab
                // with an explicit move onto the same hit ("dab lands on button-down").
                // Without it, the interpolated chord to h2 can miss the begin island when
                // the two hits are far apart in UV.
                painter_stroke_move(&pn, cam.viewProj, h);
                painter_stroke_move(&pn, cam.viewProj, h2);
                stamps = pn.strokesApplied - stampsBefore;
                painter_stroke_end(&pn);
                ts_log(stamps >= need ? TS_LOG_INFO : TS_LOG_ERROR,
                       "continuity: jump %.2f world (%u px) needs >=%u stamps at 0.33r, got %llu%s",
                       len, offPx, need, (unsigned long long)stamps,
                       stamps >= need ? "" : " -- interpolation dead, line is dotted");
                if (stamps < need) fails++;
                {
                    // Placement probe: the first stamp lands on h and the last on h2 --
                    // their own UVs (genuine per-hit uv/tri, so the scissor rect must sit
                    // where the stamp actually rasterises). A stale scissor or a broken
                    // ownership cache shows up here as an empty endpoint. The chord
                    // MIDPOINT is deliberately not probed: on a far jump the chord cuts
                    // through air and its UV is meaningless.
                    u8* lay = (u8*)malloc(bytes);
                    if (tex_readback_rgba8(&gfx, &tp.layer[0], lay)) {
                        int ends = 0;
                        const Vec2 ev[2] = { h.uv, h2.uv };
                        bool ep[2] = { false, false };
                        for (int e = 0; e < 2; e++) {
                            i32 cx = (i32)(ev[e].x * (f32)res), cy = (i32)(ev[e].y * (f32)resH);
                            bool painted = false;
                            for (i32 dy = -8; dy <= 8 && !painted; dy++)
                                for (i32 dx = -8; dx <= 8 && !painted; dx++) {
                                    i32 x = cx + dx, y = cy + dy;
                                    if (x < 0 || y < 0 || x >= (i32)res || y >= (i32)resH) continue;
                                    if (lay[((size_t)y * res + x) * 4 + 3]) painted = true;
                                }
                            ep[e] = painted;
                            ends += painted ? 1 : 0;
                        }
                        ts_log(ends == 2 ? TS_LOG_INFO : TS_LOG_ERROR,
                               "continuity: stroke endpoints %d/2 painted (begin=%d end=%d at uv %.3f,%.3f / %.3f,%.3f)%s",
                               ends, ep[0] ? 1 : 0, ep[1] ? 1 : 0,
                               ev[0].x, ev[0].y, ev[1].x, ev[1].y,
                               ends == 2 ? "" : " -- stamps land off the trail");
                        if (ends != 2) fails++;
                    }
                    free(lay);
                }
                painter_undo(&pn);
            }

            // Stamp-cap lock: a tiny brush over a long single move must keep the 0.33r
            // spacing instead of silently capping into a dotted line. Only meaningful
            // when a distant surface actually exists across the span.
            {
                u32 farPx = 0; Hit hf; ZeroMemory(&hf, sizeof(hf));
                for (u32 px = 60; px <= 380; px += 10) {
                    Hit h2;
                    cam_ray(&cam, 1.0f, ax + (int)px, ay, a.width, a.height, &r);
                    if (painter_pick(&pn, r, &h2)) { farPx = px; hf = h2; }
                }
                if (farPx) {
                    f32 span = v3len(v3sub(hf.world, h.world));
                    // r=0.01 -> step 0.0033: a ~3 world span across the model demands
                    // ~900 stamps, past the old 512 cap that silently widened spacing.
                    f32 need = span / (0.01f * 0.33f);
                    pn.brush.radius = 0.01f;
                    stampsBefore = pn.strokesApplied;
                    if (!painter_stroke_begin(&pn, h)) fails++;
                    painter_stroke_move(&pn, cam.viewProj, hf);
                    painter_stroke_end(&pn);
                    stamps = pn.strokesApplied - stampsBefore;
                    pn.brush.radius = 0.6f;
                    if (need > 512.0f) {
                        ts_log(stamps >= (u64)need / 2 ? TS_LOG_INFO : TS_LOG_ERROR,
                               "stamp cap: span %.2f wants ~%u stamps at r=0.01, got %llu%s",
                               span, (unsigned)need, (unsigned long long)stamps,
                               stamps >= (u64)need / 2 ? "" : " -- dotted at long jumps");
                        if (stamps < (u64)need / 2) fails++;
                    } else {
                        ts_log(TS_LOG_INFO, "stamp cap: model span %.2f < cap threshold, skipped", span);
                    }
                    painter_undo(&pn);
                } else {
                    ts_log(TS_LOG_INFO, "stamp cap: no distant pick across the span, skipped");
                }
            }
        }

        // Live-preview lock (the "落笔没效果，抬笔才出现 report): stamps must reach
        // the COMPOSITE -- what the viewport samples -- before stroke_end. Read back
        // the composite right after painter_stroke_live: if it still equals the
        // pre-stroke bytes, the drag would be invisible until release.
        if (picked) {
            pn.brush.mode = TS_BRUSH_COLOUR;
            pn.brush.radius = 0.6f; pn.brush.hardness = 0.9f; pn.brush.opacity = 1.0f;
            pn.brush.color[0] = 1.0f; pn.brush.color[1] = 0.0f; pn.brush.color[2] = 0.0f;
            bool okLive = false;
            if (painter_stroke_begin(&pn, h)) {
                painter_stroke_move(&pn, cam.viewProj, h);
                painter_stroke_live(&pn);
                painter_readback(&pn, tp.target, after);
                u64 dLive = 0;
                for (size_t i = 0; i < (size_t)res * resH; i++)
                    if (memcmp(before + i * 4, after + i * 4, 4)) dLive++;
                okLive = dLive > 100;
                ts_log(okLive ? TS_LOG_INFO : TS_LOG_ERROR,
                       "live preview: %llu composite texel(s) changed BEFORE stroke_end%s",
                       (unsigned long long)dLive, okLive ? "" : " -- drag would look dead until release");
                painter_stroke_end(&pn);
                painter_undo(&pn);
            }
            if (!okLive) fails++;
        }

        // PS-style layer stack lock: strokes land in the ACTIVE layer and the composite
        // folds the stack, so (a) a new top layer covers what is below, (b) hiding it
        // brings the lower layer back WITHOUT touching its bytes, (c) deleting it
        // removes its contribution and clears undo (snapshots name layer slots).
        // Painted at an OFFSET hit: the later decal pixel test owns the screen centre.
        if (picked) {
            Hit hL; ZeroMemory(&hL, sizeof(hL));
            for (u32 px = 30; px <= 90 && !hL.hit; px += 6) {
                Hit hc;
                cam_ray(&cam, 1.0f, ax + (int)px, ay, a.width, a.height, &r);
                if (painter_pick(&pn, r, &hc) && hc.target == h.target) hL = hc;
            }
            if (!hL.hit) {
                ts_log(TS_LOG_WARN, "layers: no offset pick for the layer test, skipped");
            } else {
                pn.brush.mode = TS_BRUSH_COLOUR;
                pn.brush.radius = 0.6f; pn.brush.hardness = 0.9f; pn.brush.opacity = 1.0f;
                i32 lx = (i32)(hL.uv.x * (f32)res), ly = (i32)(hL.uv.y * (f32)resH);
                size_t loff = ((size_t)ly * res + lx) * 4;
                bool okRed = false, okBlueTop = false, okHide = false, okDel = false;
                pn.brush.color[0] = 1.0f; pn.brush.color[1] = 0.0f; pn.brush.color[2] = 0.0f;
                painter_layer_set_active(&pn, tp.target, 0);
                if (painter_stroke_begin(&pn, hL)) { painter_stroke_move(&pn, cam.viewProj, hL); painter_stroke_end(&pn); }
                if (painter_readback(&pn, tp.target, after)) okRed = after[loff] > 90 && after[loff + 2] < 60;
                i32 li = painter_layer_add(&pn, tp.target);
                pn.brush.color[0] = 0.0f; pn.brush.color[1] = 0.0f; pn.brush.color[2] = 1.0f;
                if (li == 1 && painter_stroke_begin(&pn, hL)) { painter_stroke_move(&pn, cam.viewProj, hL); painter_stroke_end(&pn); }
                if (painter_readback(&pn, tp.target, after)) okBlueTop = after[loff + 2] > 90 && after[loff] < 60;
                painter_layer_set_visible(&pn, tp.target, 1, false);
                if (painter_readback(&pn, tp.target, after)) okHide = after[loff] > 90 && after[loff + 2] < 60;
                painter_layer_set_visible(&pn, tp.target, 1, true);
                painter_layer_delete(&pn, tp.target, 1);
                if (painter_readback(&pn, tp.target, after))
                    okDel = after[loff] > 90 && after[loff + 2] < 60 && tp.layerCount == 1 && !painter_undo(&pn);
                ts_log(okRed && li == 1 && okBlueTop && okHide && okDel ? TS_LOG_INFO : TS_LOG_ERROR,
                       "layers: red=%d add=%d blue-on-top=%d hide-restores-below=%d delete+history-clear=%d",
                       okRed ? 1 : 0, li, okBlueTop ? 1 : 0, okHide ? 1 : 0, okDel ? 1 : 0);
                if (!(okRed && li == 1 && okBlueTop && okHide && okDel)) fails++;
            }
        }

        // Camo generator.
        pn.camo[tp.target].visible = true;
        painter_regen_camo(&pn, tp.target, cam.viewProj);
        painter_readback(&pn, tp.target, after);
        u64 camoChanged = 0;
        for (size_t i = 0; i < (size_t)res * resH; i++) if (memcmp(before + i * 4, after + i * 4, 4)) camoChanged++;
        ts_log(camoChanged > 1000 ? TS_LOG_INFO : TS_LOG_WARN, "camo layer changed %llu texel(s)",
               (unsigned long long)camoChanged);
        pn.camo[tp.target].visible = false;
        painter_regen_camo(&pn, tp.target, cam.viewProj);

        // Decal brush: the placement paradigm is gone -- the tip follows the stroke, so
        // "where does it land" is answered by the cursor. Stroke with the built-in
        // circle tip, prove the decal layer filled and the stamp is on screen, prove
        // undo restores the layer byte-exactly, then repeat with an imported magenta
        // image through the real import path.
        if (picked) {
            u8* db = (u8*)malloc(bytes);
            u8* da = (u8*)malloc(bytes);
            tex_readback_rgba8(&gfx, &tp.layer[tp.activeLayer], db);
            pn.brush.mode = TS_BRUSH_DECAL;
            pn.brush.decalShape = 0; pn.brush.decalSlot = -1;
            pn.brush.radius = 0.6f; pn.brush.hardness = 0.9f; pn.brush.opacity = 1.0f;
            Hit hW; ZeroMemory(&hW, sizeof(hW));
            i32 box = 0, boy = 0; bool wingPick = false;
            // Camera-independent spot: scan a coarse grid for a hit ON THE ANCHOR TARGET
            // (the probe reads that target's layer). V-12D's fixed wing offsets happened
            // to work because the airframe fills those rays; on the tank the centre is
            // turret/gun/track territory, so search +-260 px around the centre instead.
            // Use the TRUE aspect: picks at aspect 1.0 disagree with the rendered pixels
            // off centre, and the pixel lock then samples background.
            f32 asp = (f32)a.width / (f32)a.height;
            const i32 offs[7] = { 0, 60, -60, 130, -130, 200, -200 };
            for (int a2 = 0; a2 < 7 && !wingPick; a2++)
                for (int b2 = 0; b2 < 7 && !wingPick; b2++) {
                    i32 sx = a.width / 2 + offs[a2], sy = a.height / 2 + offs[b2] / 2;
                    if (sx < 0 || sy < 0 || sx >= (i32)a.width || sy >= (i32)a.height) continue;
                    Ray rw; Hit hc;
                    cam_ray(&cam, asp, sx, sy, a.width, a.height, &rw);
                    if (painter_pick(&pn, rw, &hc) && hc.target == h.target) {
                        hW = hc; wingPick = true; box = offs[a2]; boy = offs[b2] / 2;
                    }
                }
            if (!wingPick || !painter_stroke_begin(&pn, hW)) fails++;
            for (int i = 0; i < 12; i++) {
                Hit h2;
                cam_ray(&cam, asp, a.width / 2 + box + i * 4, a.height / 2 + boy, a.width, a.height, &r);
                if (painter_pick(&pn, r, &h2)) painter_stroke_move(&pn, cam.viewProj, h2);
            }
            painter_stroke_end(&pn);
            u64 dnz = 0;
            if (tex_readback_rgba8(&gfx, &tp.layer[tp.activeLayer], da)) {
                for (size_t i = 0; i < (size_t)res * resH; i++) if (da[i * 4 + 3]) dnz++;
                ts_log(dnz > 500 ? TS_LOG_INFO : TS_LOG_ERROR,
                       "decal-brush stroke wrote %llu decal texel(s)", (unsigned long long)dnz);
                if (dnz <= 500) fails++;
            }
            Texture off2;
            if (tex_create_fmt(&gfx, &off2, a.width, a.height, DXGI_FORMAT_R8G8B8A8_UNORM, true, false)) {
                view_render(&view, &cam, off2.rtv, off2.w, off2.h);
                gfx_end(&gfx);
                u8* shot = (u8*)malloc((size_t)off2.w * off2.h * 4);
                if (shot && tex_readback_rgba8(&gfx, &off2, shot)) {
                    // Forensic picture: --selftest --screenshot x.png yields this frame,
                    // so a human can see what the pixel lock proved.
                    if (a.shot) write_png(a.shot, shot, off2.w, off2.h);
                    // Sample the BEGIN dab (the scan hit -- guaranteed stamped), not the
                    // frame centre: the decal block stamps where the scan hit.
                    const u8* p = shot + ((size_t)(off2.h / 2 + boy) * off2.w + off2.w / 2 + box) * 4;
                    bool whiteSeen = p[0] > 110 && p[1] > 110 && p[2] > 100;
                    ts_log(whiteSeen ? TS_LOG_INFO : TS_LOG_ERROR,
                           "decal stamp visible at the brushed pixel: rgb(%u,%u,%u) at +%d,%d%s",
                           p[0], p[1], p[2], box, boy,
                           whiteSeen ? "" : " -- decal layer never reaches the screen");
                    if (!whiteSeen) fails++;
                }
                free(shot);
                tex_destroy(&gfx, &off2);
            }
            painter_undo(&pn);
            u64 ddiff = 0;
            if (tex_readback_rgba8(&gfx, &tp.layer[tp.activeLayer], da)) {
                for (size_t i = 0; i < (size_t)res * resH; i++)
                    if (memcmp(db + i * 4, da + i * 4, 4)) ddiff++;
                ts_log(ddiff == 0 ? TS_LOG_INFO : TS_LOG_ERROR,
                       "decal undo: %s (%llu texel(s) still differ)",
                       ddiff == 0 ? "byte-exact restore" : "FAILED", (unsigned long long)ddiff);
                if (ddiff) fails++;
            }
            {
                u8* mg = (u8*)malloc(64 * 64 * 4);
                for (int i = 0; i < 64 * 64; i++) {
                    mg[i * 4] = 255; mg[i * 4 + 1] = 0; mg[i * 4 + 2] = 255; mg[i * 4 + 3] = 255;
                }
                bool wrote = write_png("out/selftest_decal.png", mg, 64, 64);
                free(mg);
                i32 slot = wrote ? painter_import_decal_tex(&pn, "out/selftest_decal.png", 0) : -1;
                ts_log(slot >= 0 ? TS_LOG_INFO : TS_LOG_ERROR, "custom decal tip import: slot %d", slot);
                if (slot < 0) fails++;
                else {
                    pn.brush.decalShape = -1; pn.brush.decalSlot = slot;
                    if (!painter_stroke_begin(&pn, h)) fails++;
                    painter_stroke_move(&pn, cam.viewProj, h);   // first dab, as on button-down
                    for (int i = 0; i < 6; i++) {
                        Hit h2;
                        cam_ray(&cam, 1.0f, ax + i * 4, ay, a.width, a.height, &r);
                        if (painter_pick(&pn, r, &h2)) painter_stroke_move(&pn, cam.viewProj, h2);
                    }
                    painter_stroke_end(&pn);
                    u64 mag = 0;
                    if (tex_readback_rgba8(&gfx, &tp.layer[tp.activeLayer], da))
                        for (size_t i = 0; i < (size_t)res * resH; i++)
                            if (da[i * 4 + 3] && da[i * 4] > 180 && da[i * 4 + 2] > 180 && da[i * 4 + 1] < 120) mag++;
                    ts_log(mag > 100 ? TS_LOG_INFO : TS_LOG_ERROR,
                           "custom tip stamped %llu magenta texel(s)", (unsigned long long)mag);
                    if (mag <= 100) fails++;
                    painter_undo(&pn);
                }
            }
            // Supersampled decal layer (K=2): stamps rasterise at 2x atlas density, and
            // the export-sized readback must box-downsample back to atlas resolution.
            // Compared as a readback diff: the airframe's own grey parts would contaminate
            // any absolute "white pixel" count.
            painter_set_decal_res(&pn, 2);
            pn.brush.decalShape = 0; pn.brush.decalSlot = -1;
            u8* rb = (u8*)malloc(bytes);
            u64 wht = 0;
            if (rb && painter_readback(&pn, tp.target, rb)) {
                if (painter_stroke_begin(&pn, h)) {
                    painter_stroke_move(&pn, cam.viewProj, h);
                    painter_stroke_end(&pn);
                }
                if (painter_readback(&pn, tp.target, da)) {
                    for (size_t i = 0; i < (size_t)res * resH; i++)
                        if (memcmp(rb + i * 4, da + i * 4, 4)) wht++;
                    ts_log(wht > 50 ? TS_LOG_INFO : TS_LOG_ERROR,
                           "K=2 decal readback (downsampled to atlas) changed %llu texel(s)",
                           (unsigned long long)wht);
                    if (wht <= 50) fails++;
                }
                if (a.shot) {
                    Texture off3;
                    // set_decal_res recreated every composite: the view's paintSrv hooks
                    // dangle until re-hooked (the window loop does this per frame; the
                    // headless path has to do it itself or view_render samples freed SRVs).
                    for (u32 i = 0; i < view.tvCount; i++)
                        for (u32 k = 0; k < pn.tpCount; k++)
                            if (pn.tp[k].target == view.tv[i].target) { view.tv[i].paintSrv = pn.tp[k].composite.srv; break; }
                    if (tex_create_fmt(&gfx, &off3, a.width, a.height, DXGI_FORMAT_R8G8B8A8_UNORM, true, false)) {
                        view_render(&view, &cam, off3.rtv, off3.w, off3.h);
                        gfx_end(&gfx);
                        u8* sh3 = (u8*)malloc((size_t)off3.w * off3.h * 4);
                        if (sh3 && tex_readback_rgba8(&gfx, &off3, sh3))
                            write_png("out/selftest_decal_k2.png", sh3, off3.w, off3.h);
                        free(sh3);
                        tex_destroy(&gfx, &off3);
                    }
                }
            }
            free(rb);
            painter_set_decal_res(&pn, 1);
            for (u32 i = 0; i < view.tvCount; i++)
                for (u32 k = 0; k < pn.tpCount; k++)
                    if (pn.tp[k].target == view.tv[i].target) { view.tv[i].paintSrv = pn.tp[k].composite.srv; break; }
            pn.brush.mode = TS_BRUSH_COLOUR;
            pn.brush.decalShape = 0; pn.brush.decalSlot = -1;
            free(db); free(da);
        }

        // Export + validate, with a synthesised template (the honest no-template case).
        const char* names[TS_MAX_TARGETS]; u32 nn = 0;
        for (u32 k = 0; k < mesh.targetCount && k < TS_MAX_TARGETS; k++)
            if (mesh.targets[k].triCount) names[nn++] = mesh.targets[k].mtlName;
        TsTemplate t2; ZeroMemory(&t2, sizeof(t2));
        wt_template_synthesize(&t2, "selftest_skin", names, nn);
        snprintf(st.exportDir, sizeof(st.exportDir), "out/selftest_skin");
        snprintf(st.fmt, sizeof(st.fmt), "dds");
        int eok = run_export(&pn, &t2, &st, "dds", &pn.scratch);
        ts_log(eok == 0 ? TS_LOG_INFO : TS_LOG_WARN, "export+validate exit %d (warn-only is expected without a game template)", eok);

        // ---- model swap (the UI "load model" path). Swapping to the SAME file proves
        // the teardown/rebuild cycle -- parse, painter/view/mesh destruction, re-hook of
        // paintSrv, camera reframe -- which is what could break. A second sample GLB is
        // not needed for that, and one does not exist in samples/.
        {
            bool swapped = swap_model(&gfx, &mesh, &view, &pn, &cam, &st, a, "samples/122_三_机.glb",
                                      a.width, a.height);
            ts_log(swapped ? TS_LOG_INFO : TS_LOG_ERROR, "swap_model: %s", swapped ? "ok" : "FAILED");
            if (!swapped) fails++;

            Ray r2; Hit h2;
            cam_ray(&cam, 1.0f, a.width / 2, a.height / 2, a.width, a.height, &r2);
            bool picked2 = swapped && painter_pick(&pn, r2, &h2);
            ts_log(picked2 ? TS_LOG_INFO : TS_LOG_ERROR, "after swap: pick at centre %s",
                   picked2 ? "hit" : "MISS");
            if (swapped && !picked2) fails++;

            if (picked2) {
                TargetPaint* tp2 = 0;
                for (u32 i = 0; i < pn.tpCount; i++) if (pn.tp[i].target == (u32)h2.target) { tp2 = &pn.tp[i]; break; }
                if (!tp2) { ts_log(TS_LOG_ERROR, "after swap: picked target has no TargetPaint"); fails++; }
                else {
                    size_t bytes2 = (size_t)tp2->w * tp2->h * 4;
                    u8* pb = (u8*)malloc(bytes2); u8* pa = (u8*)malloc(bytes2);
                    painter_readback(&pn, tp2->target, pb);
                    pn.brush.radius = 0.6f; pn.brush.hardness = 0.9f; pn.brush.opacity = 1.0f;
                    pn.brush.color[0] = 0.1f; pn.brush.color[1] = 0.4f; pn.brush.color[2] = 1.0f;
                    pn.brush.mode = TS_BRUSH_COLOUR;
                    bool sb = painter_stroke_begin(&pn, h2);
                    u32 moves = 0, picks = 0;
                    for (int i = 0; i < 12; i++) {
                        Ray rx; Hit hx;
                        cam_ray(&cam, 1.0f, a.width / 2 + i * 3, a.height / 2, a.width, a.height, &rx);
                        if (painter_pick(&pn, rx, &hx)) { picks++; if (painter_stroke_move(&pn, cam.viewProj, hx)) moves++; }
                    }
                    painter_stroke_end(&pn);
                    ts_log(TS_LOG_INFO, "after swap: stroke plumbing begin=%d picks=%u moves=%u stamps=%llu",
                           sb ? 1 : 0, picks, moves, (unsigned long long)pn.strokesApplied);
                    painter_readback(&pn, tp2->target, pa);
                    u64 ch = 0;
                    for (size_t i = 0; i < bytes2 / 4; i++) if (memcmp(pb + i * 4, pa + i * 4, 4)) ch++;
                    ts_log(ch > 100 ? TS_LOG_INFO : TS_LOG_ERROR,
                           "after swap: stroke changed %llu texel(s) on target %u",
                           (unsigned long long)ch, tp2->target);
                    if (ch <= 100) fails++;
                    free(pb); free(pa);
                }
            }

            // A bad path must be REJECTED without destroying the working pipeline:
            // swap_model parses into a separate MeshDB before tearing anything down.
            bool bad = swap_model(&gfx, &mesh, &view, &pn, &cam, &st, a, "samples/does-not-exist.glb",
                                  a.width, a.height);
            Ray r3; Hit h3;
            cam_ray(&cam, 1.0f, a.width / 2, a.height / 2, a.width, a.height, &r3);
            bool stillOk = !bad && painter_pick(&pn, r3, &h3);
            ts_log(stillOk ? TS_LOG_INFO : TS_LOG_ERROR,
                   "swap_model(bad path): %s, pipeline %s",
                   bad ? "WRONGLY SUCCEEDED" : "rejected", stillOk ? "still works" : "BROKEN");
            if (!stillOk) fails++;
        }

        // ---- UI text: the font atlas and the encodings the panel runs on. Both
        // failure modes are silent -- a codepoint with no glyph draws nothing, and a
        // badly packed CJK atlas answers with the NEIGHBOURING glyph, which looks
        // perfectly fine until someone reads the panel. So: measure, don't eyeball.
        {
            NkD3D11 nk2;
            bool uiOk = nkd3d_init(&nk2, &gfx, 15.0f, true);
            ts_log(uiOk ? TS_LOG_INFO : TS_LOG_ERROR, "ui: nkd3d_init %s", uiOk ? "ok" : "FAILED");
            if (!uiOk) fails++;
            if (uiOk) {
                u32 cps[512];
                int count = ts_locale_codepoints(cps, (int)(sizeof(cps) / sizeof(cps[0])));
                int misaligned = 0, missing = 0;
                for (int i = 0; i < count; i++) {
                    const struct nk_font_glyph* g = nk_font_find_glyph(nk2.font, cps[i]);
                    if (!g || g == nk2.font->fallback) missing++;
                    else if (g->codepoint != cps[i]) misaligned++;
                }
                ts_log(misaligned == 0 ? TS_LOG_INFO : TS_LOG_ERROR,
                       "ui cjk: atlas %dx%d R8, %u glyphs, face '%s', %d locale codepoints: %d misaligned, %d missing",
                       nk2.atlasW, nk2.atlasH, nk2.glyphCount, nk2.cjkFace[0] ? nk2.cjkFace : "(none)",
                       count, misaligned, missing);
                if (misaligned) fails++;
                if (!nk2.cjk || missing)
                    ts_log(TS_LOG_WARN, "ui cjk: Chinese labels unavailable on this machine (%s)",
                           nk2.cjk ? "some codepoints have no glyph" : "no CJK face found");
                nkd3d_destroy(&nk2);
            }

            // UTF-8 <-> UTF-16 round trip, including a codepoint that needs a
            // surrogate pair: this is the path every user-typed path and every
            // clipboard string goes through.
            {
                const char* src = "涂装导出\U000204B7";      // CJK + an ext-B ideograph
                wchar_t wbuf[64]; char back[128];
                int wn = ts_to_wide(src, wbuf, 64);
                int bn = ts_from_wide(wbuf, back, 128);
                u32 cp = 0; int adv = 0; const char* p = back;
                int seen = 0;
                while (*p) { adv = ts_utf8_next(p, &cp); if (adv <= 0) break; p += adv; seen++; }
                bool ok = wn > 0 && bn > 0 && !strcmp(src, back) && seen == 5;
                ts_log(ok ? TS_LOG_INFO : TS_LOG_ERROR,
                       "utf round trip: %d UTF-16 units, %d UTF-8 bytes, %d codepoints decoded",
                       wn - 1, bn - 1, seen);
                if (!ok) fails++;
            }
        }

        // ---- Chinese export folder + game-name folding. The validator enumerates the
        // folder it is checking, and the A-family FindFirstFile finds NOTHING on a CJK
        // path -- which reads as "no .blk in the output folder" at best and as a clean
        // run at worst. Separately: a Chinese material name cannot be a legal WT file
        // name, so the synthesiser must fold it and say so.
        {
            TsTemplate t3; ZeroMemory(&t3, sizeof(t3));
            const char* cjkNames[3] = { "车身_迷彩", "body_涂装", "body_迷彩" };
            wt_template_synthesize(&t3, "122_三_机_中文", cjkNames, 3);
            auto legal = [](const char* s) {
                for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
                    char c = (char)*p;
                    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.'))
                        return false;
                }
                return true;
            };
            bool allLegal = legal(t3.vehicleId);
            for (u32 i = 0; i < t3.ruleCount; i++) {
                allLegal = allLegal && legal(t3.rules[i].to);
                for (u32 k = 0; k < i; k++)
                    if (!strcmp(t3.rules[k].to, t3.rules[i].to)) { allLegal = false; }   // collision
            }
            ts_log(allLegal && t3.renameCount >= 3 ? TS_LOG_INFO : TS_LOG_ERROR,
                   "name folding: vehicle '%s', %u rename(s), rules [%s / %s / %s]",
                   t3.vehicleId, t3.renameCount,
                   t3.ruleCount > 0 ? t3.rules[0].to : "-",
                   t3.ruleCount > 1 ? t3.rules[1].to : "-",
                   t3.ruleCount > 2 ? t3.rules[2].to : "-");
            if (!allLegal || t3.renameCount < 3) fails++;

            char cjkDir[256];
            snprintf(cjkDir, sizeof(cjkDir), "out/selftest_%s", "中文");
            char savedDir[256]; snprintf(savedDir, sizeof(savedDir), "%s", st.exportDir);
            snprintf(st.exportDir, sizeof(st.exportDir), "%s", cjkDir);
            st.lastExportOk = -1;
            TsReport rep2; ZeroMemory(&rep2, sizeof(rep2));
            int rc = run_export(&pn, &t3, &st, "dds", &pn.scratch, &rep2);
            bool blind = false;
            for (u32 i = 0; i < rep2.count; i++) {
                const char* m2 = rep2.issues[i].msg;
                if (strstr(m2, "no .blk") || strstr(m2, "is missing from the folder") ||
                    strstr(m2, "not referenced by the .blk")) blind = true;
            }
            // Every rule must have been seen by the scan: a folder the enumeration
            // cannot read produces exactly the "nothing to complain about" result that
            // would otherwise be reported as success.
            bool allSeen = rc == 0 && !blind;
            ts_log(allSeen ? TS_LOG_INFO : TS_LOG_ERROR,
                   "cjk export folder: run_export rc=%d in '%s', validator reported %u issue(s)%s",
                   rc, cjkDir, rep2.count, blind ? " -- the folder scan could not see its own output" : "");
            for (u32 i = 0; i < rep2.count; i++)
                ts_log(TS_LOG_INFO, "  validator[%u] [%s] %s", i,
                       wt_severity_name(rep2.issues[i].severity), rep2.issues[i].msg);
            if (!allSeen) fails++;
            snprintf(st.exportDir, sizeof(st.exportDir), "%s", savedDir);
        }

        // ---- game template round trip (bugs #25/#26). Both failures were SILENT:
        // the parser appended a duplicate of the template's first rule (the align-1
        // block copies landed exactly on the text terminator and ate it, so file and
        // copies concatenated into one string the scanner walked twice), and
        // run_export paired unmatched rules positionally -- a real 6-rule template
        // exported the 256^2 headlight atlas as object_122tm_body with the validator
        // all green and exit 0.
        TsTemplate tt; ZeroMemory(&tt, sizeof(tt));
        {
            ensure_dir("out/selftest_tmpl");
            // Mirrors the real game template's shape exactly: CRLF, blank lines,
            // "replace_tex{" with no space, and NO trailing newline. The duplication
            // fires on every template, but the lock reproduces the measured trigger.
            static const char blkFixture[] =
                "name:t=\"user\"\r\n"
                "\r\n"
                "replace_tex{\r\n"
                "  from:t=\"ussr_camo_green*\"\r\n"
                "  to:t=\"ussr_camo_green.tga\"\r\n"
                "}\r\n"
                "\r\n"
                "set_tex{\r\n"
                "  from:t=\"object_122tm_body_c*\"\r\n"
                "  to:t=\"object_122tm_body.tga\"\r\n"
                "  param:t=\"camo_skin_tex\"\r\n"
                "}\r\n"
                "set_tex{\r\n"
                "  from:t=\"object_122tm_gun_c*\"\r\n"
                "  to:t=\"object_122tm_gun.tga\"\r\n"
                "  param:t=\"camo_skin_tex\"\r\n"
                "}";   // no trailing newline, like the real file
            FILE* bf = ts_fopen("out/selftest_tmpl/cn_object_122tm.blk", "wb");
            if (bf) { fwrite(blkFixture, 1, sizeof(blkFixture) - 1, bf); fclose(bf); }
            bool ld = bf != 0 && wt_template_load(&tt, "out/selftest_tmpl");
            bool exact = ld && !tt.synthesized && tt.ruleCount == 3 &&
                         strcmp(tt.vehicleId, "cn_object_122tm") == 0 &&
                         tt.rules[0].kind == TS_TK_REPLACE && !tt.rules[0].camoSkinTex &&
                         !strcmp(tt.rules[0].from, "ussr_camo_green*") &&
                         !strcmp(tt.rules[0].to, "ussr_camo_green.tga") &&
                         tt.rules[1].kind == TS_TK_SET && tt.rules[1].camoSkinTex &&
                         !strcmp(tt.rules[1].from, "object_122tm_body_c*") &&
                         tt.rules[2].kind == TS_TK_SET && tt.rules[2].camoSkinTex &&
                         !strcmp(tt.rules[2].from, "object_122tm_gun_c*") &&
                         !strcmp(tt.rules[2].to, "object_122tm_gun.tga");
            ts_log(exact ? TS_LOG_INFO : TS_LOG_ERROR,
                   "template parse: %u rule(s), vehicle '%s', last from '%s' -- expected exactly 3 in order, no duplicated tail",
                   tt.ruleCount, tt.vehicleId,
                   tt.ruleCount ? tt.rules[tt.ruleCount - 1].from : "-");
            if (!exact) fails++;
        }
        {
            // The matcher's decision table, including the two ways substring logic
            // gets it wrong: a 39-char name never fits inside a 20-char pattern, and
            // "ussr_camo_green*" is a substring of EVERY "..._c_ussr_camo_green"
            // name -- the camo rule stealing the body target.
            struct MatchCase { const char* from; const char* name; bool want; };
            static const MatchCase mc[] = {
                { "object_122tm_body_c*", "object_122tm_body_c_ussr_camo_green.jpg", true },
                { "object_122tm_body_c*", "textures/object_122tm_body_c_ussr_camo_green.jpg", true },
                { "ussr_camo_green*", "object_122tm_body_c_ussr_camo_green.jpg", false },
                { "ussr_camo_green*", "ussr_camo_green.tga", true },
                { "object_122tm_gun_c*", "object_122tm_body_c_ussr_camo_green.jpg", false },
                { "mg_dshkm_mount_object_122tm_c*", "mg_dshkm_c.jpg", false },
                { "OBJECT_122TM_BODY_C*", "object_122tm_body_c_x.jpg", true },
                { "*", "object_122tm_body_c_ussr_camo_green.jpg", false },
                { "object_122tm_body_c*", "", false },
            };
            int bad = 0;
            for (u32 q = 0; q < sizeof(mc) / sizeof(mc[0]); q++)
                if (wt_rule_matches(mc[q].from, mc[q].name) != mc[q].want) bad++;
            ts_log(!bad ? TS_LOG_INFO : TS_LOG_ERROR, "template match: %d/%u case(s) wrong",
                   bad, (u32)(sizeof(mc) / sizeof(mc[0])));
            if (bad) fails++;
        }
        if (tt.loaded) {
            // Nameless model (this GLB: 42 images, 16 materials, zero names) + loaded
            // game template = NOTHING may be written. The old code exported tp[0..2]
            // under the template's names here: rc=0, validator green, skin wrong.
            char savedDir2[256]; snprintf(savedDir2, sizeof(savedDir2), "%s", st.exportDir);
            snprintf(st.exportDir, sizeof(st.exportDir), "out/selftest_tmpl_nameless");
            ensure_dir(st.exportDir);
            st.lastExportOk = -1;
            TsReport rep3; ZeroMemory(&rep3, sizeof(rep3));
            int rc3 = run_export(&pn, &tt, &st, "dds", &pn.scratch, &rep3);
            u32 nFiles = 0;
            char fpat[600]; snprintf(fpat, sizeof(fpat), "%s/*.*", st.exportDir);
            TsFind fd3;
            if (ts_find_first(fpat, &fd3)) {
                do { if (!fd3.isDir) nFiles++; } while (ts_find_next(&fd3));
                ts_find_close(&fd3);
            }
            bool honest = rc3 == 1 && nFiles == 0 && st.lastExportOk == 0;
            ts_log(honest ? TS_LOG_INFO : TS_LOG_ERROR,
                   "template on nameless model: rc=%d, %u file(s) in the folder, lastExportOk=%d -- must refuse, not guess",
                   rc3, nFiles, st.lastExportOk);
            if (!honest) fails++;
            snprintf(st.exportDir, sizeof(st.exportDir), "%s", savedDir2);
        }
        {
            // ---- content matching lock (bug #27): a nameless GLB plus a template
            // whose folder carries RECOLOURED, RESAMPLED copies of some targets' base
            // textures -- exactly the relation the real game template has (same UV
            // island layout, different camo palette) -- must pair every rule onto its
            // own target. A noise texture (rich gradients, no layout) and a flat tile
            // (no gradients at all) must both be refused.
            ensure_dir("out/selftest_tmpl_content");
            const u32 pick[4] = { 0, 2, 4, 5 };
            struct CExp { u32 target; u32 side; };
            CExp cexp[4]; u32 nC = 0;
            char blk[4096];
            int bo = snprintf(blk, sizeof(blk), "name:t=\"user\"\r\n");
            for (u32 q = 0; q < 4 && nC < 4; q++) {
                TargetPaint* tk = 0;
                for (u32 k = 0; k < pn.tpCount; k++) if (pn.tp[k].target == pick[q]) tk = &pn.tp[k];
                if (!tk) continue;
                u8* bb = (u8*)malloc((size_t)tk->w * tk->h * 4);
                if (!bb || !tex_readback_rgba8(&gfx, &tk->base, bb)) { free(bb); continue; }
                u32 k2 = (pick[q] == 4 || pick[q] == 5) ? 2 : 1;   // resample invariance on the 2:1 pair
                u32 W = tk->w * k2, H = tk->h * k2;
                u8* up = (u8*)malloc((size_t)W * H * 4);
                if (!up) { free(bb); continue; }
                for (u32 y = 0; y < H; y++)
                    for (u32 x = 0; x < W; x++) {
                        const u8* s = bb + ((size_t)(y / k2) * tk->w + (x / k2)) * 4;
                        u8* d = up + ((size_t)y * W + x) * 4;
                        // palette inversion: luminance edges survive, RGB distance dies
                        d[0] = (u8)(255 - s[0]); d[1] = (u8)(255 - s[1]); d[2] = (u8)(255 - s[2]); d[3] = 255;
                    }
                char fn[64]; snprintf(fn, sizeof(fn), "content_probe_%u.tga", pick[q]);
                char fp[600]; snprintf(fp, sizeof(fp), "out/selftest_tmpl_content/%s", fn);
                tga_write_rgba8(fp, up, W, H, true);
                bo += snprintf(blk + bo, sizeof(blk) - (size_t)bo,
                               "\r\nset_tex{\r\n  from:t=\"content_probe_%u_c*\"\r\n  to:t=\"%s\"\r\n  param:t=\"camo_skin_tex\"\r\n}\r\n",
                               pick[q], fn);
                u32 S = tk->w;
                if (tk->h != tk->w) { S = 128; while (S < (tk->w > tk->h ? tk->w : tk->h) && S < 4096) S <<= 1; }
                cexp[nC].target = pick[q]; cexp[nC].side = S; nC++;
                free(up); free(bb);
            }
            {
                u8* nz = (u8*)malloc((size_t)512 * 512 * 4);
                if (nz) {
                    u64 sd = 88172645463325252ull;
                    for (u32 i2 = 0; i2 < 512 * 512; i2++) {
                        sd = sd * 6364136223846793005ull + 1442695040888963407ull;
                        nz[i2 * 4 + 0] = (u8)(sd >> 33); nz[i2 * 4 + 1] = (u8)(sd >> 41);
                        nz[i2 * 4 + 2] = (u8)(sd >> 49); nz[i2 * 4 + 3] = 255;
                    }
                    tga_write_rgba8("out/selftest_tmpl_content/content_noise.tga", nz, 512, 512, true);
                    for (u32 i2 = 0; i2 < 512 * 512; i2++) {
                        nz[i2 * 4 + 0] = 120; nz[i2 * 4 + 1] = 90; nz[i2 * 4 + 2] = 60; nz[i2 * 4 + 3] = 255;
                    }
                    tga_write_rgba8("out/selftest_tmpl_content/content_flat.tga", nz, 512, 512, true);
                    free(nz);
                }
                bo += snprintf(blk + bo, sizeof(blk) - (size_t)bo,
                               "\r\nset_tex{\r\n  from:t=\"content_noise_c*\"\r\n  to:t=\"content_noise.tga\"\r\n  param:t=\"camo_skin_tex\"\r\n}\r\n"
                               "set_tex{\r\n  from:t=\"content_flat_c*\"\r\n  to:t=\"content_flat.tga\"\r\n  param:t=\"camo_skin_tex\"\r\n}\r\n");
            }
            FILE* cf4 = ts_fopen("out/selftest_tmpl_content/content_probe.blk", "wb");
            if (cf4) { fwrite(blk, 1, (size_t)bo, cf4); fclose(cf4); }
            TsTemplate t8; ZeroMemory(&t8, sizeof(t8));
            bool ld8 = cf4 != 0 && wt_template_load(&t8, "out/selftest_tmpl_content");
            char sd8[256]; snprintf(sd8, sizeof(sd8), "%s", st.exportDir);
            snprintf(st.exportDir, sizeof(st.exportDir), "out/selftest_tmpl_content_out");
            st.lastExportOk = -1;
            TsReport rep8; ZeroMemory(&rep8, sizeof(rep8));
            int rc8 = ld8 ? run_export(&pn, &t8, &st, "dds", &pn.scratch, &rep8) : 2;
            u32 good8 = 0;
            for (u32 q = 0; q < nC; q++) {
                char p8[600]; snprintf(p8, sizeof(p8), "out/selftest_tmpl_content_out/content_probe_%u.dds", cexp[q].target);
                u32 w8 = 0, h8 = 0;
                if (dds_dims(p8, &w8, &h8) && w8 == cexp[q].side && h8 == cexp[q].side) good8++;
            }
            bool negWritten = false;
            FILE* nf8 = ts_fopen("out/selftest_tmpl_content_out/content_noise.dds", "rb");
            if (nf8) { negWritten = true; fclose(nf8); }
            FILE* ff8 = ts_fopen("out/selftest_tmpl_content_out/content_flat.dds", "rb");
            if (ff8) { negWritten = true; fclose(ff8); }
            TsTemplate back8; ZeroMemory(&back8, sizeof(back8));
            wt_template_load(&back8, "out/selftest_tmpl_content_out");
            bool ok8 = ld8 && rc8 == 0 && good8 == nC && !negWritten && back8.ruleCount == nC && st.lastExportOk == 1;
            ts_log(ok8 ? TS_LOG_INFO : TS_LOG_ERROR,
                   "template export (content): rc=%d, %u/%u nameless targets paired by structure, noise/flat rules %s, blk %u/%u rule(s)",
                   rc8, good8, nC, negWritten ? "WRONGLY WRITTEN" : "refused", back8.ruleCount, nC);
            if (!ok8) fails++;
            snprintf(st.exportDir, sizeof(st.exportDir), "%s", sd8);
        }

        // ---- format parity: the same model exported as .obj must import to the SAME
        // paint targets, triangle partition and bbox as the .glb. This is the regression
        // that catches UV-rule (-v vs 1-v) and run-splitting drift in the Wavefront
        // importer; the two files are byte-different encodings of one gamemodel3d export.
        {
            MeshDB mo;
            if (!mesh_load_any(&mo, "samples/122_三_机.obj")) { ts_log(TS_LOG_ERROR, "obj load failed"); fails++; }
            else {
                bool same = mo.targetCount == mesh.targetCount && mo.triTotal == mesh.triTotal
                         && mo.flatTris == mesh.flatTris && mo.triAuthored == mesh.triAuthored;
                for (u32 t = 0; t < mesh.targetCount && same; t++)
                    same = (mo.targets[t].res == mesh.targets[t].res &&
                            mo.targets[t].h == mesh.targets[t].h &&
                            mo.targets[t].triCount == mesh.targets[t].triCount);
                f64 bbDrift = 0;
                for (int k = 0; k < 6; k++) { f64 d = fabs(mo.bbox[k] - mesh.bbox[k]); if (d > bbDrift) bbDrift = d; }
                ts_log(same && bbDrift < 0.01 ? TS_LOG_INFO : TS_LOG_ERROR,
                       "obj parity: targets %u/%u tris %u/%u flat %u/%u bbox-drift %.4f",
                       mo.targetCount, mesh.targetCount, mo.triTotal, mesh.triTotal,
                       mo.flatTris, mesh.flatTris, bbDrift);
                if (!same || bbDrift >= 0.01) fails++;

                // ---- positive side of the template lock (bug #26): the OBJ importer
                // keeps map_Kd file names as mtlName, so a game-shaped template
                // ("<stem>_c*" rules built from the real names below) must map every
                // rule onto ITS OWN target -- verified by reading each exported DDS
                // header and comparing against that target's stretched-square size --
                // while the camo rule (no target is named ussr_camo_green*) must be
                // skipped, dropped from the .blk, and reported as a warning.
                {
                    auto stretched = [](u32 w, u32 h) -> u32 {
                        if (w == h) return w;
                        u32 S = 128;
                        while (S < (w > h ? w : h) && S < 4096) S <<= 1;
                        return S;
                    };
                    struct Exp { char to[128]; u32 side; };
                    Exp exp[TS_MAX_TARGETS]; u32 nExp = 0;
                    ensure_dir("out/selftest_tmpl_tpl");
                    char blk[16384];
                    int bo = snprintf(blk, sizeof(blk),
                                      "name:t=\"user\"\r\n\r\nreplace_tex{\r\n  from:t=\"ussr_camo_green*\"\r\n"
                                      "  to:t=\"ussr_camo_green.tga\"\r\n}\r\n");
                    for (u32 k = 0; k < mo.targetCount && nExp + 1 < 64; k++) {
                        if (!mo.targets[k].triCount) continue;
                        const char* nm = mo.targets[k].mtlName;
                        const char* cc = strstr(nm, "_c_");
                        if (!cc) continue;                       // not a camo-capable game texture
                        size_t stemLen = (size_t)(cc - nm) + 2;  // keep the "_c"
                        if (stemLen > 90 || (size_t)bo + 256 >= sizeof(blk)) continue;
                        bo += snprintf(blk + bo, sizeof(blk) - (size_t)bo,
                                       "\r\nset_tex{\r\n  from:t=\"%.*s*\"\r\n  to:t=\"%.*s.tga\"\r\n"
                                       "  param:t=\"camo_skin_tex\"\r\n}\r\n",
                                       (int)stemLen, nm, (int)stemLen, nm);
                        snprintf(exp[nExp].to, sizeof(exp[nExp].to), "%.*s.dds", (int)stemLen, nm);
                        exp[nExp].side = stretched(mo.targets[k].res, mo.targets[k].h);
                        nExp++;
                    }
                    FILE* tf = ts_fopen("out/selftest_tmpl_tpl/obj_tmpl_probe.blk", "wb");
                    if (tf) { fwrite(blk, 1, (size_t)bo, tf); fclose(tf); }
                    TsTemplate t5; ZeroMemory(&t5, sizeof(t5));
                    // nExp set_tex rules + the camo replace_tex, and NO duplicated tail
                    // (the old parser appended a copy of rule 0, making it nExp+2 with
                    // a REPLACE in the last slot).
                    bool parsed5 = tf && wt_template_load(&t5, "out/selftest_tmpl_tpl") &&
                                   t5.ruleCount == nExp + 1 && t5.rules[nExp].kind == TS_TK_SET;
                    Painter pn2; ZeroMemory(&pn2, sizeof(pn2));
                    bool ran5 = parsed5 && painter_init(&pn2, &gfx, &mo) && painter_build_picking(&pn2);
                    if (ran5) {
                        char savedDir3[256]; snprintf(savedDir3, sizeof(savedDir3), "%s", st.exportDir);
                        snprintf(st.exportDir, sizeof(st.exportDir), "out/selftest_tmpl_obj");
                        st.lastExportOk = -1;
                        TsReport rep5; ZeroMemory(&rep5, sizeof(rep5));
                        int rc5 = run_export(&pn2, &t5, &st, "dds", &pn2.scratch, &rep5);
                        auto ddsSide = [](const char* p, u32* w, u32* h) -> bool {
                            FILE* f = ts_fopen(p, "rb");
                            if (!f) return false;
                            u8 hd[20]; size_t g = fread(hd, 1, 20, f); fclose(f);
                            if (g < 20 || memcmp(hd, "DDS ", 4)) return false;
                            *h = (u32)hd[12] | ((u32)hd[13] << 8) | ((u32)hd[14] << 16) | ((u32)hd[15] << 24);
                            *w = (u32)hd[16] | ((u32)hd[17] << 8) | ((u32)hd[18] << 16) | ((u32)hd[19] << 24);
                            return true;
                        };
                        u32 good = 0;
                        for (u32 e = 0; e < nExp; e++) {
                            char p[600]; snprintf(p, sizeof(p), "out/selftest_tmpl_obj/%s", exp[e].to);
                            u32 w = 0, h = 0;
                            if (ddsSide(p, &w, &h) && w == exp[e].side && h == exp[e].side) good++;
                        }
                        FILE* cf = ts_fopen("out/selftest_tmpl_obj/ussr_camo_green.dds", "rb");
                        bool camoWritten = cf != 0;
                        if (cf) fclose(cf);
                        bool skipWarn = false;
                        for (u32 q = 0; q < rep5.count; q++)
                            if (rep5.issues[q].severity == TS_V_WARN &&
                                strstr(rep5.issues[q].msg, "matched no paint target")) skipWarn = true;
                        TsTemplate back; ZeroMemory(&back, sizeof(back));
                        wt_template_load(&back, "out/selftest_tmpl_obj");
                        bool ok5 = rc5 == 0 && good == nExp && !camoWritten && skipWarn &&
                                   back.ruleCount == nExp && st.lastExportOk == 1;
                        ts_log(ok5 ? TS_LOG_INFO : TS_LOG_ERROR,
                               "template export (obj): rc=%d, %u/%u file(s) carry their own target's dimensions, "
                               "camo rule %s, skip warning %s, exported .blk has %u/%u rule(s)",
                               rc5, good, nExp, camoWritten ? "WRONGLY WRITTEN" : "skipped",
                               skipWarn ? "present" : "MISSING", back.ruleCount, nExp);
                        if (!ok5) fails++;
                        // The class selector must actually reach the validator: aircraft
                        // carry the alpha-mask and 8192 rules, ground vehicles do not.
                        TsReport repA; ZeroMemory(&repA, sizeof(repA));
                        wt_validate(&repA, "out/selftest_tmpl_obj", &back, true, 0);
                        bool airWarn = false;
                        for (u32 q = 0; q < repA.count; q++)
                            if (strstr(repA.issues[q].msg, "aircraft")) airWarn = true;
                        ts_log(airWarn ? TS_LOG_INFO : TS_LOG_ERROR,
                               "aircraft rules: isAircraft validator %s the alpha/8192 guidance",
                               airWarn ? "emits" : "MISSES");
                        if (!airWarn) fails++;
                        painter_destroy(&pn2);
                        snprintf(st.exportDir, sizeof(st.exportDir), "%s", savedDir3);
                    } else {
                        ts_log(TS_LOG_ERROR, "template export (obj): setup failed (template parsed=%d, %u rules expected)",
                               parsed5 ? 1 : 0, nExp);
                        fails++;
                    }
                }
                mesh_free(&mo);
            }
            // STL must be refused with a reason -- no UVs means no paint target, and a
            // half-loaded "model" would export skins the game cannot use.
            MeshDB ms;
            bool stlOk = mesh_load_any(&ms, "samples/122_三_机.stl");
            // The ERROR line above is the refusal's own message, expected here; the
            // assertion is on the outcome.
            ts_log(!stlOk ? TS_LOG_INFO : TS_LOG_ERROR, "stl refusal: %s",
                   stlOk ? "WRONGLY ACCEPTED" : "rejected (no UVs/materials)");
            if (stlOk) { mesh_free(&ms); fails++; }

            // A gamemodel3d download is a ZIP until it is unpacked; loading it must be
            // refused with a NAMED reason (the user's "the app did not refresh" report
            // was exactly this, invisible because a run.bat window has no console).
            MeshDB mz;
            bool zipOk = mesh_load_any(&mz, "samples/122_三_机.zip");
            ts_log(!zipOk ? TS_LOG_INFO : TS_LOG_ERROR, "zip refusal: %s",
                   zipOk ? "WRONGLY ACCEPTED" : "rejected (un-extracted ZIP detected)");
            if (zipOk) { mesh_free(&mz); fails++; }
        }

        // ---- pan ---------------------------------------------------------------
        // Three things have to be true for a pan to be a pan, and none of them fail loudly:
        // it must slide the camera (not swing it), it must track the cursor 1:1 in pixels
        // (a wrong units-per-pixel scale feels like grease or like dragging through molasses,
        // while the image still looks perfectly rendered), and it must stay inside the depth
        // range cam_update derives from dist. Then one stroke with the panned camera proves
        // the ownership/depth caches really are keyed on viewProj -- the false-0 family that
        // bit cam_update (a stale viewProj still picks fine but stamps nothing).
        {
            f32 aspect = (f32)a.width / (f32)a.height;
            Camera saved = cam;
            Vec3 axis0 = v3sub(saved.target, saved.eye);      // the view direction, pre-pan
            Vec3 pivot = saved.target;                         // projects to the frame centre

            // Row 0 is the top of the image, matching cam_ray; if this convention ever
            // drifted from the renderer's, the vertical half of the 1:1 lock below would
            // report the pan as inverted rather than as correct.
            auto toPixel = [&](const M4& vp, Vec3 p, f32* ox, f32* oy) -> bool {
                Vec4 q = m4xform(vp, p.x, p.y, p.z, 1.0f);
                if (!(q.w > 1e-6f)) return false;
                *ox = 0.5f * (q.x / q.w + 1.0f) * (f32)a.width;
                *oy = 0.5f * (1.0f - q.y / q.w) * (f32)a.height;
                return true;
            };
            f32 p0x = 0, p0y = 0, p1x = 0, p1y = 0;
            bool proj0 = toPixel(cam.viewProj, pivot, &p0x, &p0y);
            const i32 DX = 140, DY = -95;
            cam_pan(&cam, DX, DY, a.width, a.height);
            cam_update(&cam, aspect);
            bool proj1 = toPixel(cam.viewProj, pivot, &p1x, &p1y);
            f32 movedX = p1x - p0x, movedY = p1y - p0y;
            bool centred = proj0 && fabsf(p0x - (f32)a.width * 0.5f) < 1.0f &&
                                  fabsf(p0y - (f32)a.height * 0.5f) < 1.0f;
            bool tracks = proj0 && proj1 && centred &&
                          fabsf(movedX - (f32)DX) < 1.0f && fabsf(movedY - (f32)DY) < 1.0f;
            ts_log(tracks ? TS_LOG_INFO : TS_LOG_ERROR,
                   "cam pan: drag %+d,%+d moved the pivot %.2f,%.2f px (centre %.0f,%.0f)",
                   DX, DY, movedX, movedY, p0x, p0y);
            if (!tracks) fails++;

            Vec3 axis1 = v3sub(cam.target, cam.eye);
            f32 al0 = v3len(axis0), al1 = v3len(axis1);
            f32 cosA = (al0 > 1e-6f && al1 > 1e-6f) ? v3dot(axis0, axis1) / (al0 * al1) : 0.0f;
            bool slid = fabsf(cosA - 1.0f) < 1e-4f && cam.dist == saved.dist &&
                        cam.yaw == saved.yaw && cam.pitch == saved.pitch;
            ts_log(slid ? TS_LOG_INFO : TS_LOG_ERROR,
                   "cam pan: view axis cos %.6f, dist %.3f -> %.3f (slides, does not orbit)",
                   cosA, saved.dist, cam.dist);
            if (!slid) fails++;

            // A runaway drag must stop at the edge of the visible plane, and zooming in
            // must shrink that limit with it (cam_orbit re-clamps): a pan that stays past
            // the frame edge would leave the vehicle off screen with no way back except a
            // reset, and past the depth range it would vanish without an error.
            cam_pan(&cam, 200000, 200000, a.width, a.height);
            f32 off = v3len(v3sub(cam.target, cam.home));
            f32 maxOff = cam.dist * tanf(cam.fov * 0.5f);
            bool clamped = off <= maxOff * 1.001f + 1e-4f && off > maxOff * 0.99f;
            ts_log(clamped ? TS_LOG_INFO : TS_LOG_ERROR,
                   "cam pan clamp: |target-home| %.2f, visible half-extent %.2f", off, maxOff);
            if (!clamped) fails++;

            f32 offWide = off;
            cam_orbit(&cam, 0, 0, 6);          // 6 notches in
            cam_update(&cam, aspect);
            f32 offZoom = v3len(v3sub(cam.target, cam.home));
            f32 maxZoom = cam.dist * tanf(cam.fov * 0.5f);
            bool follows = offZoom < offWide - 1e-4f && offZoom <= maxZoom * 1.001f + 1e-4f;
            ts_log(follows ? TS_LOG_INFO : TS_LOG_ERROR,
                   "cam pan clamp after zoom: %.2f -> %.2f (limit %.2f -> %.2f)",
                   offWide, offZoom, maxOff, maxZoom);
            if (!follows) fails++;

            // Stroke from a panned camera, anchored on a fresh pick (the old anchor pixels
            // belong to the unpanned view). Without this, a viewProj-keyed cache that was
            // never invalidated would keep stamping against the pre-pan depth map and write
            // silently zero texels.
            cam_reset(&cam);
            cam_update(&cam, aspect);
            cam_pan(&cam, 90, 40, a.width, a.height);
            cam_update(&cam, aspect);
            Hit hP; ZeroMemory(&hP, sizeof(hP)); hP.target = -1;
            i32 cxs = 0, cys = 0;
            bool got = false;
            const i32 rr[4] = { 0, 90, 180, 280 };
            for (int ri = 0; ri < 4 && !got; ri++) {
                for (int k = 0; k < 16 && !got; k++) {
                    f32 ang = 6.2831853f * (f32)k / 16.0f + ri * 0.3f;
                    i32 sx = (i32)a.width / 2 + (i32)(rr[ri] * cosf(ang));
                    i32 sy = (i32)a.height / 2 + (i32)(rr[ri] * sinf(ang));
                    if (sx < 0 || sy < 0 || sx >= (i32)a.width || sy >= (i32)a.height) continue;
                    Ray rx; Hit hx;
                    cam_ray(&cam, aspect, sx, sy, a.width, a.height, &rx);
                    if (painter_pick(&pn, rx, &hx) && hx.target == (i32)pn.tp[big].target) {
                        hP = hx; cxs = sx; cys = sy; got = true;
                    }
                }
            }
            TargetPaint* tp3 = 0;
            for (u32 i = 0; i < pn.tpCount; i++) if (pn.tp[i].target == (u32)hP.target) tp3 = &pn.tp[i];
            if (!got || !tp3) {
                ts_log(TS_LOG_ERROR, "pan + stroke: nothing to hit on target %u after panning",
                       pn.tp[big].target);
                fails++;
            } else {
                size_t n3 = (size_t)tp3->w * tp3->h * 4;
                u8* b3 = (u8*)malloc(n3); u8* a3 = (u8*)malloc(n3);
                painter_readback(&pn, tp3->target, b3);
                pn.brush.radius = 0.6f; pn.brush.hardness = 0.9f; pn.brush.opacity = 1.0f;
                pn.brush.color[0] = 0.9f; pn.brush.color[1] = 0.1f; pn.brush.color[2] = 0.6f;
                pn.brush.mode = TS_BRUSH_COLOUR;
                bool sb3 = painter_stroke_begin(&pn, hP);
                for (int i = 0; i < 12; i++) {
                    Ray rx; Hit hx;
                    cam_ray(&cam, aspect, cxs + i * 4, cys, a.width, a.height, &rx);
                    if (painter_pick(&pn, rx, &hx) && hx.target == hP.target)
                        painter_stroke_move(&pn, cam.viewProj, hx);
                }
                painter_stroke_end(&pn);
                painter_readback(&pn, tp3->target, a3);
                u64 ch3 = 0;
                for (size_t i = 0; i < n3 / 4; i++) if (memcmp(b3 + i * 4, a3 + i * 4, 4)) ch3++;
                ts_log(ch3 > 0 ? TS_LOG_INFO : TS_LOG_ERROR,
                       "pan + stroke: begin=%d pick (%d,%d) changed %llu texel(s) on target %u",
                       sb3 ? 1 : 0, cxs, cys, (unsigned long long)ch3, tp3->target);
                if (!ch3 || !sb3) fails++;
                free(b3); free(a3);
            }

            // F must give back the framing the run started with, byte for byte: a reset
            // that only looks right (target home, dist still panned-out) is a silent trap.
            cam_reset(&cam);
            apply_cam_args(&cam, a, a.width, a.height);
            bool restored = memcmp(cam.viewProj.m, saved.viewProj.m, sizeof(M4)) == 0;
            ts_log(restored ? TS_LOG_INFO : TS_LOG_ERROR, "cam reset: viewProj %s to the startup framing",
                   restored ? "identical" : "DIFFERS");
            if (!restored) fails++;
        }

        free(before); free(after);
        ts_log(fails ? TS_LOG_ERROR : TS_LOG_INFO, "selftest: %d failure(s)", fails);
        view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx);
        return fails ? 1 : 0;
    }

    // ------------------------------------------------------------ headless
    if (a.headless) {
        int exportRc = 0;
        if (a.exportDir) {
            if (!tmpl.loaded) {
                const char* names[TS_MAX_TARGETS]; u32 nn = 0;
                for (u32 k = 0; k < mesh.targetCount && k < TS_MAX_TARGETS; k++)
                    if (mesh.targets[k].triCount) names[nn++] = mesh.targets[k].mtlName;
                wt_template_synthesize(&tmpl, a.vehicle ? a.vehicle : "thunderskin", names, nn);
            }
            exportRc = run_export(&pn, &tmpl, &st, a.fmt, &pn.scratch);
            // --export on its own is a command-line job: no UI, no frames. Combined
            // with --screenshot it becomes a picture of the panel *after* that export,
            // which is how the rename notices and the Chinese export section got
            // verified without asking a human to click through a window.
            if (!a.shot) {
                view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx);
                return exportRc;
            }
        }
        Texture off;
        if (!tex_create_fmt(&gfx, &off, a.width, a.height, DXGI_FORMAT_R8G8B8A8_UNORM, true, false)) {
            view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx); return 2;
        }
        u8* px = (u8*)malloc((size_t)a.width * a.height * 4);
        NkD3D11 nk;
        bool haveUI = a.noUI ? false : nkd3d_init(&nk, &gfx, uiFontPixelHeight(0), !a.noCjkFont);
        if (haveUI) { apply_ui_language(&nk, &st); st.uiScroll = a.uiScroll; }

        if (a.paintDemo) {
            // Stroke across the airframe through the real pipeline, so a screenshot is
            // visual proof that painting works, not just a counter in the selftest.
            pn.brush.radius = 0.35f; pn.brush.hardness = 0.85f; pn.brush.opacity = 1.0f;
            pn.brush.color[0] = 0.85f; pn.brush.color[1] = 0.15f; pn.brush.color[2] = 0.10f;
            pn.brush.mode = TS_BRUSH_COLOUR;
            Ray r; Hit h;
            cam_ray(&cam, (f32)a.width / a.height, a.width / 2, a.height / 2, a.width, a.height, &r);
            if (painter_pick(&pn, r, &h)) {
                painter_stroke_begin(&pn, h);
                i32 curTarget = h.target;
                u32 strokes = 0;
                // Sweep a line across the airframe. When the cursor crosses onto another
                // atlas the stroke is closed and reopened, because one undo snapshot
                // belongs to one layer.
                for (int i = -18; i <= 18; i++) {
                    for (int j = -6; j <= 6; j += 3) {
                        Hit h2;
                        cam_ray(&cam, (f32)a.width / a.height,
                                a.width / 2 + i * 8, a.height / 2 + j * 6, a.width, a.height, &r);
                        if (!painter_pick(&pn, r, &h2)) continue;
                        if (h2.target != curTarget) {
                            painter_stroke_end(&pn);
                            if (!painter_stroke_begin(&pn, h2)) break;
                            curTarget = h2.target;
                        }
                        painter_stroke_move(&pn, cam.viewProj, h2);
                        strokes++;
                    }
                }
                painter_stroke_end(&pn);
                ts_log(TS_LOG_INFO, "paint demo: %u samples stroked, %llu texels touched",
                       strokes, (unsigned long long)pn.texelsPainted);
            } else {
                ts_log(TS_LOG_WARN, "paint demo: nothing under the cursor");
            }
        }

        LARGE_INTEGER t0, t1, freq;
        QueryPerformanceCounter(&t0); QueryPerformanceFrequency(&freq);
        for (u32 f = 0; f < a.frames; f++) {
            view_render(&view, &cam, off.rtv, off.w, off.h);
            if (haveUI) { build_ui(&nk, &pn, &tmpl, &st, st.modelPath, &mesh, 0.0, off.w, off.h, cam.viewProj); nkd3d_render(&nk, off.rtv, off.w, off.h); }
            gfx_end(&gfx);
        }
        QueryPerformanceCounter(&t1);
        f64 ms = 1000.0 * (t1.QuadPart - t0.QuadPart) / freq.QuadPart / a.frames;
        ts_log(TS_LOG_INFO, "headless: %u frame(s) at %.2f ms/frame (%.1f fps)", a.frames, ms, 1000.0 / ms);

        if (a.shot) {
            if (tex_readback_rgba8(&gfx, &off, px)) {
                u64 fg = 0;
                for (size_t i = 0; i < (size_t)off.w * off.h; i++) {
                    const u8* p = px + i * 4;
                    if (p[0] != 28 || p[1] != 31 || p[2] != 36) fg++;
                }
                ts_log(TS_LOG_INFO, "non-background coverage: %.1f%% of the frame",
                       100.0 * fg / ((double)off.w * off.h));
                if (write_png(a.shot, px, off.w, off.h)) ts_log(TS_LOG_INFO, "wrote %s (%ux%u)", a.shot, off.w, off.h);
            }
        }
        free(px);
        if (haveUI) nkd3d_destroy(&nk);
        tex_destroy(&gfx, &off);
        view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx);
        return exportRc;
    }

    // ------------------------------------------------------------ windowed
    WinState win;
    char wtitle[256];
    snprintf(wtitle, sizeof(wtitle), "ThunderSkin - %s", TS(TITLE_SUFFIX));
    if (!win_create(&win, wtitle, a.width, a.height)) {
        view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx); return 2;
    }
    SwapChain sc;
    if (!swapchain_create(&gfx, &sc, win.hwnd, win.w, win.h)) {
        win_destroy(&win); view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx); return 2;
    }
    NkD3D11 nk;
    bool haveUI = a.noUI ? false : nkd3d_init(&nk, &gfx, uiFontPixelHeight(win.hwnd), !a.noCjkFont);
    AppState app = st;
    app.hwnd = win.hwnd;   // the file dialog wants the real window as owner
    app.uiScroll = a.uiScroll;   // AppState has no default member initialisers
    if (haveUI) apply_ui_language(&nk, &app);

    LARGE_INTEGER freq, tLast, tNow;
    QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&tLast);
    u32 frames = 0; f64 fpsAcc = 0, fps = 0; u32 titleTick = 0;
    char title[256];
    bool painting = false;
    bool uiDrag = false;     // a left-button gesture that began over the panel
    bool hadTextFocus = false;
    // Last stroked SCREEN position. The path from here to the cursor is what the stamps
    // must cover; sampling it in screen space (below) is what keeps a fast drag from
    // turning into a dotted line. stroke_begin always seeds it before any use.
    i32 prevSx = 0, prevSy = 0;

    while (win_poll(&win)) {
        if (win.resized) { swapchain_resize(&gfx, &sc, win.w, win.h); win.resized = false; }

        // ESC in a text field means "done typing" (WndProc already refused to close the
        // window for it); the focus has to be dropped inside the next nk_begin block.
        if (win.escEdge && win.uiTextFocus) app.textDefocus = true;

        // The panel owns the cursor when it is under it: without this gate, scrolling over
        // the sidebar also zoomed the camera, and dragging a slider painted a stroke on the
        // model at the same time.
        bool overUI = haveUI && nkd3d_point_in_ui(&nk, win.mx, win.my);
        if (win.lmb && overUI && !painting) uiDrag = true;      // gesture started in the UI
        if (!win.lmb) uiDrag = false;
        bool uiHolds = overUI || uiDrag;

        // Right drag orbits, middle drag pans, Shift+right drag pans as well (a laptop
        // trackpad gives no middle button). Left drag paints and is kept disjoint from
        // all of it: the camera must never move while a stroke is open, because the
        // ownership depth map every stamp is tested against was built for the camera that
        // began the stroke (see ensure_ownership).
        // Every wheel notch logs its own decision. Without this, "the panel no longer
        // steals the wheel" is only checkable by a human at the keyboard; with it, a
        // scripted PostMessage test can prove dist changed only over the viewport.
        if (win.wheel) {
            f32 before = cam.dist;
            if (!uiHolds) cam_orbit(&cam, 0, 0, win.wheel);
            if (a.logInput) ts_log(TS_LOG_INFO, "wheel %+d at (%d,%d) overUI=%d -> dist %.2f -> %.2f, panelScrollY=%u",
                   win.wheel, win.mx, win.my, uiHolds ? 1 : 0, before, cam.dist, app.panelScrollY);
        } else if (!uiHolds && !win.lmb && (win.rmb || win.mmb)) {
            if (win.mmb || win.shift) {
                Vec3 before = cam.target;
                cam_pan(&cam, win.dx, win.dy, win.w, win.h);
                if (a.logInput) ts_log(TS_LOG_INFO, "pan %+d,%+d at (%d,%d) overUI=%d -> target %.2f -> %.2f (clamp %.2f)",
                       win.dx, win.dy, win.mx, win.my, uiHolds ? 1 : 0,
                       v3len(v3sub(before, cam.home)), v3len(v3sub(cam.target, cam.home)),
                       cam.dist * tanf(cam.fov * 0.5f));
            } else {
                cam_orbit(&cam, win.dx, win.dy, 0);
            }
        }
        // "Reset view": the panel button (deferred, as with pendingModel -- build_ui never
        // owns the Camera) or the F key. F is ignored while a text field has the keyboard
        // (typing an 'f' into the vehicle id must not move the camera) and while a stroke is
        // open, for the same reason the drags are gated: mid-stroke camera motion invalidates
        // the ownership depth map the rest of the stroke would be tested against.
        if ((app.resetView || (win.keyF && !win.uiTextFocus)) && !painting) {
            app.resetView = false;
            cam_reset(&cam);
            if (a.logInput) ts_log(TS_LOG_INFO, "view reset -> target (%.2f, %.2f, %.2f) dist %.2f",
                   cam.target.x, cam.target.y, cam.target.z, cam.dist);
        }
        if (a.projScale != 1.0f) { /* diagnostic only */ }
        cam_update(&cam, (f32)win.w / (f32)(win.h ? win.h : 1));

        // Brush settings live in the panel; mirror them into the painter each frame.
        pn.brush.radius = app.brushRadius;
        pn.brush.hardness = app.brushHardness;
        pn.brush.opacity = app.brushOpacity;
        pn.brush.color[0] = app.brushColor[0]; pn.brush.color[1] = app.brushColor[1];
        pn.brush.color[2] = app.brushColor[2]; pn.brush.color[3] = 1.0f;
        pn.brush.mode = app.brushMode;
        pn.brush.decalShape = app.decalCustom >= 0 ? -1 : app.decalShape;
        pn.brush.decalSlot = app.decalCustom;
        pn.lastTriValid = pn.lastTri < pn.triCount;

        // Ctrl+Z is undo for the canvas and, inside a text field, undo for the field.
        // Doing both at once would eat a stroke every time someone fixed a typo.
        if (win.keyZ && win.ctrl && !win.uiTextFocus) painter_undo(&pn);
        if (win.keyY && win.ctrl && !win.uiTextFocus) painter_redo(&pn);

        // Hover pick, once per frame while the cursor is over the viewport: "place at
        // last hit" must mean where the cursor IS on the model, not where the last
        // stroke ended (the old lastTri/lastWorld source made decal placement look
        // random -- the 2026-12 "position cannot be determined" report). The paint
        // branch below reuses this hit, so the frame still costs one raycast.
        if (!uiHolds) {
            Ray r;
            cam_ray(&cam, (f32)win.w / (f32)(win.h ? win.h : 1), win.mx, win.my, win.w, win.h, &r);
            Hit hh;
            pn.lastHitValid = painter_pick(&pn, r, &hh);
            if (pn.lastHitValid) pn.lastHit = hh;
        }

        if (win.lmb && !uiHolds) {
            if (pn.lastHitValid) {
                if (!painting) {
                    // The dab lands on button-down: a click shorter than one frame used
                    // to paint nothing at all, because the first stamp only happened on
                    // the NEXT frame's stroke_move.
                    if (painter_stroke_begin(&pn, pn.lastHit)) {
                        painter_stroke_move(&pn, cam.viewProj, pn.lastHit);
                        painting = true;
                        prevSx = win.mx; prevSy = win.my;
                    }
                } else {
                    // Sub-sample the pointer path in SCREEN space and re-pick every
                    // sub-sample. World/UV linear interpolation between two per-frame
                    // picks draws a chord: it cuts through corners, lands stamps off the
                    // visible surface, and its lerped UV misplaces the stamp's scissor
                    // rect (a ray per sub-sample keeps uv/tri genuine, so the rect sits
                    // where the stamp actually lands). prev advances only on hits, so a
                    // few miss-frames mid-drag still connect on resumption.
                    f32 aspectF = (f32)win.w / (f32)(win.h ? win.h : 1);
                    f32 D = v3len(v3sub(pn.lastHit.world, cam.eye));
                    if (!(D > 1e-3f)) D = cam.dist;
                    f32 pxPerWorld = (f32)(win.h ? win.h : 1) / (2.0f * tanf(cam.fov * 0.5f) * D);
                    f32 stepPx = ts_max(pn.brush.radius * 0.33f * pxPerWorld, 3.0f);
                    f32 seg = sqrtf((f32)(win.mx - prevSx) * (win.mx - prevSx) +
                                    (f32)(win.my - prevSy) * (win.my - prevSy));
                    u32 nsub = (u32)(seg / stepPx) + 1;
                    if (nsub > 48) nsub = 48;   // stroke_move interpolates below each pick
                    for (u32 i = 1; i <= nsub; i++) {
                        f32 k = (f32)i / (f32)nsub;
                        i32 sx = prevSx + (i32)((f32)(win.mx - prevSx) * k);
                        i32 sy = prevSy + (i32)((f32)(win.my - prevSy) * k);
                        Ray rs;
                        cam_ray(&cam, aspectF, sx, sy, win.w, win.h, &rs);
                        Hit hs;
                        if (painter_pick(&pn, rs, &hs)) {
                            painter_stroke_move(&pn, cam.viewProj, hs);
                            pn.lastHit = hs; pn.lastHitValid = true;
                            prevSx = sx; prevSy = sy;
                        }
                    }
                }
                // Live feedback: the viewport samples the composite texture, so the
                // frame's stamps must be composited NOW or the drag looks dead until
                // release (the "落笔没效果抬笔才出现 report).
                painter_stroke_live(&pn);
            }
        } else if (painting) {
            painter_stroke_end(&pn);
            painting = false;
        }

        // The composite texture is recreated whenever the decal-layer resolution
        // changes; re-hooking every frame keeps the viewport sampling the live one
        // instead of a destroyed SRV.
        for (u32 i = 0; i < view.tvCount; i++)
            for (u32 k = 0; k < pn.tpCount; k++)
                if (pn.tp[k].target == view.tv[i].target) { view.tv[i].paintSrv = pn.tp[k].composite.srv; break; }

        view_render(&view, &cam, sc.rtv, sc.w, sc.h);
        if (haveUI) {
            // --log-input and text: how many codepoints arrived this frame. When a
            // user reports "typing Chinese does nothing", this is the line that says
            // whether Windows delivered the characters at all (0 = the WM_CHAR/IME path
            // is broken) or whether they arrived and something downstream dropped them.
            if (a.logInput && (win.cpHead != win.cpTail)) {
                u32 pend = (win.cpHead - win.cpTail) & (TS_CPS_CAP - 1);
                u32 cp0 = win.cps[win.cpTail];
                ts_log(TS_LOG_INFO, "text: %u codepoint(s) queued (U+%04X), focus=%d",
                       (unsigned)pend, cp0, nkd3d_text_focused(&nk) ? 1 : 0);
            }
            nkd3d_input(&nk, &win);
            build_ui(&nk, &pn, &tmpl, &app, app.modelPath, &mesh, fps, sc.w, sc.h, cam.viewProj);
            nkd3d_render(&nk, sc.rtv, sc.w, sc.h);

            // The IME candidate window is placed where the user clicked to focus the
            // field; nuklear does not expose a widget rect to the backend, and the click
            // IS the caret. Recorded on the focus transition, not every frame, so the
            // candidate list does not chase the mouse while it moves over the viewport.
            if (app.textFocus && !hadTextFocus) { win.imeAnchorX = win.mx; win.imeAnchorY = win.my; }
            hadTextFocus = app.textFocus;
            win.uiTextFocus = app.textFocus;      // WndProc consults it for ESC / Ctrl+Z

            if (app.langPending) {
                app.langPending = false;
                tsLang = (tsLang == TS_LANG_ZH) ? TS_LANG_EN : TS_LANG_ZH;
                apply_ui_language(&nk, &app);
                ts_log(TS_LOG_INFO, "UI language switched to %s", tsLang == TS_LANG_ZH ? "zh" : "en");
            }
        }
        // Deferred model switch: build_ui only records the request. Doing the teardown
        // here keeps it out of the nuklear frame (pn/mesh are still referenced above).
        // An open stroke is CLOSED, not waited on: the swap must never be held hostage
        // by a mouse state we do not control (a stuck `painting` looked exactly like
        // "the app ignored the new model"). The outcome -- success or refusal -- is
        // recorded for the panel; a run.bat window has no console.
        if (app.pendingModel[0]) {
            if (painting) { painter_stroke_end(&pn); painting = false; }
            char base[128];
            const char* sl = strrchr(app.pendingModel, '\\');
            snprintf(base, sizeof(base), "%s", sl ? sl + 1 : app.pendingModel);
            if (swap_model(&gfx, &mesh, &view, &pn, &cam, &app, a, app.pendingModel,
                           win.w, win.h))
                snprintf(app.lastLoadMsg, sizeof(app.lastLoadMsg), TS(LOAD_OK), base);
            else
                snprintf(app.lastLoadMsg, sizeof(app.lastLoadMsg), TS(LOAD_FAIL), base);
            app.pendingModel[0] = 0;
        }
        swapchain_present(&gfx, &sc, a.vsync);

        QueryPerformanceCounter(&tNow);
        f64 dt = (f64)(tNow.QuadPart - tLast.QuadPart) / (f64)freq.QuadPart;
        tLast = tNow;
        fpsAcc += dt; frames++;
        if (fpsAcc > 0.5) { fps = frames / fpsAcc; frames = 0; fpsAcc = 0; }
        if ((++titleTick) % 30 == 0) {
            snprintf(title, sizeof(title), "ThunderSkin  -  %s  |  %.0f fps  |  %u tris  |  %u strokes",
                     app.modelPath, fps, mesh.triTotal, (unsigned)pn.strokesApplied);
            win_set_title(win.hwnd, title);      // W API: the path can be Chinese
        }
        win_end_frame(&win);
    }

    if (haveUI) nkd3d_destroy(&nk);
    swapchain_destroy(&gfx, &sc);
    win_destroy(&win);
    view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx);
    return 0;
}
