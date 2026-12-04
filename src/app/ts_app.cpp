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

#include "../../vendor/stb_image_write.h"   // implementation in src/tex/ts_stbw.cpp
#include <stdio.h>
#include <stdlib.h>
#include <direct.h>

static void usage() {
    printf(
        "ThunderSkin -- War Thunder livery tool (D3D11, C++)\n"
        "\n"
        "usage: thunderskin.exe [options]\n"
        "  --load <file>           model to open: .glb/.gltf/.obj (default samples/V-12D.glb).\n"
    "                          .stl is refused: no UVs/materials means no paint target.\n"
        "  --headless              no window\n"
        "  --frames <n>            frames to render headless (default 1)\n"
        "  --screenshot <f.png>    write the last frame as PNG\n"
        "  --export <dir>          write the skin folder (textures + .blk) and validate\n"
        "  --fmt <dds|dds32|tga>   exported texture format (default dds = DXT5)\n"
        "  --vehicle <id>          vehicle internal id, i.e. the .blk base name\n"
        "  --template <dir>        a game-generated UserSkins template folder to take\n"
        "                          the from: patterns from (strongly recommended)\n"
        "  --selftest              scripted paint / undo / export regression, exit code 0 = pass\n"
        "  --paint-demo            stroke across the model, then screenshot (visual proof)\n"
        "  --log-input             log each wheel decision (overUI, dist, panelScrollY)\n"
        "  --width <px> --height <px>\n"
        "  --adapter <n>           DXGI adapter index (default: most VRAM)\n"
        "  --dist <u> --yaw <r> --pitch <r> --no-vsync --no-ui\n"
        "\n"
        "in window: LEFT drag paints, RIGHT drag orbits, wheel zooms, Ctrl+Z undo, ESC quit\n"
        "the sidebar owns the cursor: over it the wheel scrolls the panel and does not zoom,\n"
        "and dragging a slider never paints on the model\n");
}

struct Args {
    const char* load = "samples/V-12D.glb";
    const char* shot = 0;
    const char* exportDir = 0;
    const char* fmt = "dds";
    const char* vehicle = 0;
    const char* tmpl = 0;
    u32 width = 1280, height = 800;
    u32 frames = 1;
    bool headless = false;
    bool selftest = false;
    bool paintDemo = false;
    bool logInput = false;
    bool noUI = false;
    bool vsync = true;
    i32 adapter = -1;
    f32 dist = 0;
    f32 projScale = 1.0f;
    f32 yaw = 0, pitch = 0;
    bool haveYaw = false, havePitch = false;
};

static bool parse_args(int argc, char** argv, Args* a) {
    for (int i = 1; i < argc; i++) {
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
        else if (!strcmp(s, "--log-input")) { a->logInput = true; }
        else if (!strcmp(s, "--paint-demo")) { a->paintDemo = true; a->headless = true; }
        else if (!strcmp(s, "--selftest")) { a->selftest = true; a->headless = true; }
        else if (!strcmp(s, "--width")) { a->width = (u32)atoi(need(s)); }
        else if (!strcmp(s, "--height")) { a->height = (u32)atoi(need(s)); }
        else if (!strcmp(s, "--frames")) { a->frames = (u32)atoi(need(s)); }
        else if (!strcmp(s, "--adapter")) { a->adapter = atoi(need(s)); }
        else if (!strcmp(s, "--dist")) { a->dist = (f32)atof(need(s)); }
        else if (!strcmp(s, "--proj-scale")) { a->projScale = (f32)atof(need(s)); }
        else if (!strcmp(s, "--yaw")) { a->yaw = (f32)atof(need(s)); a->haveYaw = true; }
        else if (!strcmp(s, "--pitch")) { a->pitch = (f32)atof(need(s)); a->havePitch = true; }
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

struct AppState {
    f32 brushRadius = 0.25f;
    f32 brushHardness = 0.6f;
    f32 brushOpacity = 0.85f;
    f32 brushColor[4] = { 0.75f, 0.12f, 0.10f, 1.0f };
    int maskMode = 0;              // paint the camouflage mask instead of the colour
    int activeTarget = 0;
    int decalShape = 0;
    int showTargets = 1;
    int showReport = 1;
    char exportDir[256] = "out/skin";
    char fmt[16] = "dds";
    char vehicle[128] = "";
    char tmplDir[256] = "";
    int lastExportOk = -1;
    u32 exportedFiles = 0;
    u32 panelScrollY = 0;      // observed each frame so wheel routing is testable
    HWND hwnd = 0;             // owner for the file dialog (0 in headless)
    char modelPath[512] = "";  // currently loaded model (title bar + panel)
    char pendingModel[512] = "";// set by the UI button, consumed by the frame loop
    char lastLoadMsg[256] = "";// result of the last swap attempt, shown in the panel:
                               // a failed swap keeps the old model on purpose, and a
                               // run.bat-launched window has no console -- without this
                               // line "nothing happened" is literally what the user sees.
};

// Runs the export: read every composited target, write it in the chosen format under
// the names the .blk expects, emit the .blk, then validate against the official rules.
static int run_export(Painter* pn, TsTemplate* tmpl, AppState* st, const char* fmt, Arena* scratch) {
    if (!tmpl->loaded || tmpl->ruleCount == 0) { ts_log(TS_LOG_ERROR, "export: no template rules"); return 1; }
    ensure_dir(st->exportDir);

    // The .blk must name the files we actually write, so the extension follows the
    // chosen format. Work on a copy so the template keeps its original names.
    TsTemplate out = *tmpl;
    const char* ext = !strcmp(fmt, "tga") ? ".tga" : ".dds";
    for (u32 i = 0; i < out.ruleCount; i++) {
        char* dot = strrchr(out.rules[i].to, '.');
        if (dot) *dot = 0;
        strncat(out.rules[i].to, ext, sizeof(out.rules[i].to) - strlen(out.rules[i].to) - 1);
    }

    u32 written = 0;
    for (u32 i = 0; i < out.ruleCount; i++) {
        const TsRule& ru = out.rules[i];
        // Match a rule to a paint target by looking for the target's texture name inside
        // the from: pattern. Without a game template this is heuristic by construction.
        TargetPaint* tp = 0;
        for (u32 k = 0; k < pn->tpCount; k++) {
            const char* name = pn->mesh->targets[pn->tp[k].target].mtlName;
            if (name[0] && strstr(ru.from, name)) { tp = &pn->tp[k]; break; }
        }
        if (!tp && pn->tpCount) tp = &pn->tp[i < pn->tpCount ? i : 0];
        if (!tp) continue;

        size_t bytes = (size_t)tp->w * tp->h * 4;
        u8* px = (u8*)arena_push(scratch, bytes, 16);
        if (!px || !painter_readback(pn, tp->target, px)) { ts_log(TS_LOG_ERROR, "export: readback failed"); return 1; }

        char path[512];
        snprintf(path, sizeof(path), "%s/%s", st->exportDir, ru.to);
        if (!wt_write_texture(path, fmt, px, tp->w, tp->h, scratch)) { ts_log(TS_LOG_ERROR, "export: write %s failed", path); return 1; }
        written++;
    }
    if (!written) { ts_log(TS_LOG_ERROR, "export: nothing written"); return 1; }
    if (!wt_template_write(&out, st->exportDir)) return 1;

    TsReport rep;
    wt_validate(&rep, st->exportDir, &out, false);
    st->lastExportOk = (rep.worst == TS_V_ERROR) ? 0 : 1;
    st->exportedFiles = written;
    for (u32 i = 0; i < rep.count; i++)
        ts_log(rep.issues[i].severity, "[%s] %s", wt_severity_name(rep.issues[i].severity), rep.issues[i].msg);
    return rep.worst == TS_V_ERROR ? 1 : 0;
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
                       AppState* st, const Args& a, const char* path, f32 aspect) {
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

    cam_init(cam, mesh);                       // reframe: the old camera was fitted to the old bbox
    if (a.dist > 0) cam->dist = a.dist;
    if (a.haveYaw) cam->yaw = a.yaw;
    if (a.havePitch) cam->pitch = a.pitch;
    // cam_update is NOT optional here: cam_init zeroes eye/view/viewProj and only cam_update
    // fills them. A zero viewProj still PICKS fine (cam_ray rebuilds its basis from the scalar
    // params) but every stamp then rasterizes with a garbage depth remap and writes nothing --
    // "stroke changed 0 texels" with a healthy-looking pick. Measured in the selftest.
    cam_update(cam, aspect);

    snprintf(st->modelPath, sizeof(st->modelPath), "%s", path);
    st->activeTarget = 0;
    st->lastExportOk = -1;                     // old export verdict says nothing about the new model
    mesh_report(mesh);
    ts_log(TS_LOG_INFO, "model switched to %s (paint state and undo history reset)", path);
    return true;
}

// ---------------------------------------------------------------------------

static void build_ui(NkD3D11* n, Painter* pn, TsTemplate* tmpl, AppState* st,
                     const char* modelPath, const MeshDB* m, f64 fps, u32 w, u32 h) {
    struct nk_context* c = n->ctx;
    f32 scale = n->uiScale > 0.5f ? n->uiScale : 1.0f;
    if (!nk_begin(c, "ThunderSkin", nk_rect(12, 12, 372 * scale, 700 * scale),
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
    }

    char line[256];
    nk_layout_row_dynamic(c, (f32)20 * scale, 1);
    nk_label(c, modelPath, NK_TEXT_LEFT);
    // Own layout row (nuklear: one widget per row_dynamic call). The swap itself is
    // deferred to the frame loop via st->pendingModel -- never tear down the painter
    // while nuklear still holds references into it, and never mid-stroke.
    nk_layout_row_dynamic(c, (f32)24 * scale, 1);
    if (nk_button_label(c, "load model (.glb/.gltf/.obj)...")) {
        char p[512] = "";
        if (win_pick_file_model(st->hwnd, p, sizeof(p)))
            snprintf(st->pendingModel, sizeof(st->pendingModel), "%s", p);
    }
    if (st->lastLoadMsg[0]) {
        nk_layout_row_dynamic(c, (f32)18 * scale, 1);
        nk_label(c, st->lastLoadMsg, NK_TEXT_LEFT);
    }
    snprintf(line, sizeof(line), "%u tris paintable / %u untextured / %u targets",
             m->triTotal, m->flatTris, pn->tpCount);
    nk_label(c, line, NK_TEXT_LEFT);
    snprintf(line, sizeof(line), "%.0f fps   %ux%u   strokes %llu", fps, w, h,
             (unsigned long long)pn->strokesApplied);
    nk_label(c, line, NK_TEXT_LEFT);
    snprintf(line, sizeof(line), "template: %s", tmpl->loaded ? tmpl->note : "none (synthesise on export)");
    nk_label(c, line, NK_TEXT_LEFT);

    nk_layout_row_dynamic(c, (f32)6 * scale, 1); nk_spacing(c, 1);

    // ---- brush
    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    nk_label(c, "BRUSH  (left-drag on the model)", NK_TEXT_LEFT);
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, "radius", NK_TEXT_LEFT);
    nk_labelf(c, NK_TEXT_LEFT, "%.3f", st->brushRadius);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    nk_slider_float(c, 0.01f, &st->brushRadius, 2.0f, 0.01f);
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, "hardness", NK_TEXT_LEFT);
    nk_labelf(c, NK_TEXT_LEFT, "%.2f", st->brushHardness);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    nk_slider_float(c, 0.0f, &st->brushHardness, 1.0f, 0.01f);
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, "opacity", NK_TEXT_LEFT);
    nk_labelf(c, NK_TEXT_LEFT, "%.2f", st->brushOpacity);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    nk_slider_float(c, 0.05f, &st->brushOpacity, 1.0f, 0.01f);

    nk_layout_row_dynamic(c, (f32)20 * scale, 1);
    nk_label(c, "colour", NK_TEXT_LEFT);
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
    if (nk_option_label(c, "paint COLOUR (RGB)", st->maskMode == 0)) st->maskMode = 0;
    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    if (nk_option_label(c, "paint MASK (camo overlay alpha)", st->maskMode == 1)) st->maskMode = 1;

    // ---- targets
    nk_layout_row_dynamic(c, (f32)6 * scale, 1); nk_spacing(c, 1);
    // The checkbox had no row of its own and inherited the 6px spacing row above it, so
    // its label was clipped and the first button overlapped it (seen in a screenshot).
    nk_layout_row_dynamic(c, (f32)24 * scale, 1);
    nk_checkbox_label(c, "show paint targets", &st->showTargets);
    if (st->showTargets) {
        for (u32 k = 0; k < pn->tpCount; k++) {
            nk_layout_row_dynamic(c, (f32)22 * scale, 1);
            const TargetInfo* ti = &m->targets[pn->tp[k].target];
            // Do not print a prims-per-target field: that number is not tracked here, and
            // a hardcoded 0 reads as a real measurement.
            snprintf(line, sizeof(line), "%s target %u   %ux%u   %u tris",
                     (i32)k == pn->activeTarget ? ">" : " ", pn->tp[k].target, ti->res, ti->h,
                     ti->triCount);
            if (nk_button_label(c, line)) { painter_set_active_target(pn, pn->tp[k].target); st->activeTarget = (int)k; }
        }
    }

    // ---- camouflage
    nk_layout_row_dynamic(c, (f32)6 * scale, 1); nk_spacing(c, 1);
    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    nk_label(c, "CAMOUFLAGE (world-space noise blocks)", NK_TEXT_LEFT);
    i32 at = pn->activeTarget >= 0 ? pn->tp[pn->activeTarget].target : 0;
    CamoParams& cp = pn->camo[at];

    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    int vis = cp.visible ? 1 : 0;
    nk_checkbox_label(c, "enabled", &vis);
    if (vis != (cp.visible ? 1 : 0)) { cp.visible = vis != 0; painter_regen_camo(pn, (u32)at); }

    // One slider per row. Regeneration is driven only by an actual change: calling
    // painter_regen_camo unconditionally re-rendered a 2048^2 atlas every frame.
    bool camoDirty = false;
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, "scale", NK_TEXT_LEFT);
    nk_labelf(c, NK_TEXT_LEFT, "%.2f", cp.scale);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    { float v = cp.scale; if (nk_slider_float(c, 0.2f, &v, 8.0f, 0.05f)) { cp.scale = v; camoDirty = true; } }
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, "feather", NK_TEXT_LEFT);
    nk_labelf(c, NK_TEXT_LEFT, "%.2f", cp.feather);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    { float v = cp.feather; if (nk_slider_float(c, 0.0f, &v, 0.6f, 0.01f)) { cp.feather = v; camoDirty = true; } }
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, "seed", NK_TEXT_LEFT);
    nk_labelf(c, NK_TEXT_LEFT, "%.1f", cp.seed);
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    { float v = cp.seed; if (nk_slider_float(c, 0.0f, &v, 50.0f, 0.1f)) { cp.seed = v; camoDirty = true; } }

    for (int i = 0; i < cp.colorCount; i++) {
        nk_layout_row_dynamic(c, (f32)20 * scale, 1);
        snprintf(line, sizeof(line), "camo colour %d", i + 1);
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
    if (camoDirty) painter_regen_camo(pn, (u32)at);

    // ---- decals
    nk_layout_row_dynamic(c, (f32)6 * scale, 1); nk_spacing(c, 1);
    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    nk_label(c, "DECALS (click the model to place)", NK_TEXT_LEFT);
    nk_layout_row_dynamic(c, (f32)20 * scale, 1);
    snprintf(line, sizeof(line), "shape: %s", painter_shape_name(st->decalShape));
    if (nk_combo_begin_label(c, line, nk_vec2(320 * scale, 170 * scale))) {
        nk_layout_row_dynamic(c, (f32)20 * scale, 1);
        for (int s = 0; s < 8; s++) {
            char nm[32]; snprintf(nm, sizeof(nm), "%s", painter_shape_name(s));
            if (nk_button_label(c, nm)) st->decalShape = s;
        }
        nk_combo_end(c);
    }
    nk_layout_row_dynamic(c, (f32)20 * scale, 3);
    u32 placed = 0;
    for (u32 i = 0; i < pn->decalCount; i++) if (pn->decals[i].used) placed++;
    snprintf(line, sizeof(line), "placed: %u", placed);
    nk_label(c, line, NK_TEXT_LEFT);
    if (nk_button_label(c, "place at last hit")) {
        Hit h; ZeroMemory(&h, sizeof(h));
        if (pn->lastTriValid) { h.tri = pn->lastTri; h.world = pn->lastWorld; h.target = pn->tp[pn->activeTarget].target; }
        if (h.target >= 0) painter_add_decal(pn, (u32)h.target, st->decalShape, h);
    }
    if (nk_button_label(c, "delete last")) {
        for (i32 i = (i32)pn->decalCount - 1; i >= 0; i--)
            if (pn->decals[i].used) { painter_delete_decal(pn, i); break; }
    }

    // ---- export
    nk_layout_row_dynamic(c, (f32)6 * scale, 1); nk_spacing(c, 1);
    nk_layout_row_dynamic(c, (f32)22 * scale, 1);
    nk_label(c, "EXPORT (UserSkins folder)", NK_TEXT_LEFT);
    nk_layout_row_dynamic(c, (f32)20 * scale, 1);
    nk_edit_string_zero_terminated(c, NK_EDIT_FIELD, st->exportDir, sizeof(st->exportDir), nk_filter_default);
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_label(c, "format", NK_TEXT_LEFT);
    nk_label(c, "vehicle id (.blk name)", NK_TEXT_LEFT);
    nk_layout_row_dynamic(c, (f32)20 * scale, 2);
    nk_edit_string_zero_terminated(c, NK_EDIT_FIELD, st->fmt, sizeof(st->fmt), nk_filter_default);
    nk_edit_string_zero_terminated(c, NK_EDIT_FIELD, st->vehicle, sizeof(st->vehicle), nk_filter_default);
    nk_layout_row_dynamic(c, (f32)20 * scale, 1);
    nk_edit_string_zero_terminated(c, NK_EDIT_FIELD, st->tmplDir, sizeof(st->tmplDir), nk_filter_default);
    nk_layout_row_dynamic(c, (f32)22 * scale, 2);
    if (nk_button_label(c, "load template .blk")) {
        if (st->tmplDir[0]) wt_template_load(tmpl, st->tmplDir);
    }
    if (nk_button_label(c, "EXPORT + validate")) {
        if (!tmpl->loaded) {
            const char* names[TS_MAX_TARGETS]; u32 nn = 0;
            for (u32 k = 0; k < m->targetCount && k < TS_MAX_TARGETS; k++)
                if (m->targets[k].triCount) names[nn++] = m->targets[k].mtlName;
            const char* vid = st->vehicle[0] ? st->vehicle : "skin";
            wt_template_synthesize(tmpl, vid, names, nn);
        }
        if (st->vehicle[0]) snprintf(tmpl->vehicleId, sizeof(tmpl->vehicleId), "%s", st->vehicle);
        run_export(pn, tmpl, st, st->fmt, &pn->scratch);
    }
    if (st->lastExportOk >= 0) {
        nk_layout_row_dynamic(c, (f32)18 * scale, 1);
        snprintf(line, sizeof(line), "%s: %u texture(s) written to %s",
                 st->lastExportOk ? "OK" : "FAILED", st->exportedFiles, st->exportDir);
        nk_label(c, line, st->lastExportOk ? NK_TEXT_LEFT : NK_TEXT_LEFT);
    }
    nk_layout_row_dynamic(c, (f32)18 * scale, 1);
    nk_label(c, "LEFT drag paints / RIGHT drag orbits / wheel zoom", NK_TEXT_LEFT);
    nk_label(c, "Ctrl+Z undo / ESC quit", NK_TEXT_LEFT);
    nk_end(c);
}

// ---------------------------------------------------------------------------

int main(int argc, char** argv) {
    // Line-buffer stdout even when redirected to a file, so an external test can read
    // decisions while the app is still running instead of only after it exits.
    setvbuf(stdout, NULL, _IOLBF, 0);
    Args a;
    if (!parse_args(argc, argv, &a)) return 1;

    Gfx gfx;
    if (!gfx_create(&gfx, false, a.adapter)) return 2;
    gfx_report(&gfx);

    MeshDB mesh;
    if (!mesh_load_any(&mesh, a.load)) { gfx_destroy(&gfx); return 2; }
    mesh_report(&mesh);

    View view;
    if (!view_create(&view, &gfx, &mesh)) { mesh_free(&mesh); gfx_destroy(&gfx); return 2; }

    Painter pn;
    if (!painter_init(&pn, &gfx, &mesh) || !painter_build_picking(&pn)) {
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
    snprintf(st.modelPath, sizeof(st.modelPath), "%s", a.load);
    snprintf(st.exportDir, sizeof(st.exportDir), "%s", a.exportDir ? a.exportDir : "out/skin");
    snprintf(st.fmt, sizeof(st.fmt), "%s", a.fmt);
    if (a.vehicle) snprintf(st.vehicle, sizeof(st.vehicle), "%s", a.vehicle);
    if (a.tmpl) snprintf(st.tmplDir, sizeof(st.tmplDir), "%s", a.tmpl);

    Camera cam;
    cam_init(&cam, &mesh);
    if (a.dist > 0) cam.dist = a.dist;
    if (a.haveYaw) cam.yaw = a.yaw;
    if (a.havePitch) cam.pitch = a.pitch;
    cam_update(&cam, (f32)a.width / (f32)a.height);

    // ------------------------------------------------------------ selftest
    if (a.selftest) {
        int fails = 0;
        ts_log(TS_LOG_INFO, "--- selftest: paint / undo / export ---");
        if (pn.tpCount == 0) { ts_log(TS_LOG_ERROR, "no paint targets"); return 1; }

        // Pick FIRST, then bind the test to the target the ray actually hit. Reading
        // pn.tp[0] while the stroke lands on another atlas is exactly how this test
        // reported "stroke changed 0 texels" for a pipeline that was working.
        Ray r;
        cam_ray(&cam, 1.0f, a.width / 2, a.height / 2, a.width, a.height, &r);
        Hit h;
        bool picked = painter_pick(&pn, r, &h);
        ts_log(picked ? TS_LOG_INFO : TS_LOG_ERROR, "pick at screen centre: %s (target %d, tri %u)",
               picked ? "hit" : "MISS", picked ? h.target : -1, h.tri);
        if (!picked) fails++;

        TargetPaint* tpp = nullptr;
        for (u32 i = 0; i < pn.tpCount; i++) if (pn.tp[i].target == (u32)h.target) { tpp = &pn.tp[i]; break; }
        if (!tpp) tpp = &pn.tp[0];
        TargetPaint& tp = *tpp;
        u32 res = tp.w;
        size_t bytes = (size_t)res * res * 4;
        u8* before = (u8*)malloc(bytes);
        u8* after = (u8*)malloc(bytes);
        painter_readback(&pn, tp.target, before);

        if (picked) {
            pn.brush.radius = 0.6f; pn.brush.hardness = 0.9f; pn.brush.opacity = 1.0f;
            pn.brush.color[0] = 1.0f; pn.brush.color[1] = 0.0f; pn.brush.color[2] = 0.0f;
            pn.brush.maskMode = false;
            if (!painter_stroke_begin(&pn, h)) fails++;
            // Move along the surface by re-picking a fan of rays near the centre.
            for (int i = 0; i < 24; i++) {
                Hit h2;
                cam_ray(&cam, 1.0f, a.width / 2 + i * 3, a.height / 2, a.width, a.height, &r);
                if (painter_pick(&pn, r, &h2)) painter_stroke_move(&pn, cam.viewProj, h2);
            }
            painter_stroke_end(&pn);
            painter_readback(&pn, tp.target, after);

            // Layer-level probe: is the paint layer itself empty, or is the composite
            // ignoring it? These two failures need different fixes.
            {
                u8* lay = (u8*)malloc(bytes);
                if (tex_readback_rgba8(&gfx, &tp.paint, lay)) {
                    u64 nz = 0;
                    for (size_t i = 0; i < (size_t)res * res; i++) if (lay[i * 4 + 3]) nz++;
                    ts_log(nz ? TS_LOG_INFO : TS_LOG_ERROR, "paint LAYER has %llu texel(s) with alpha>0",
                           (unsigned long long)nz);
                }
                free(lay);
            }

            u64 changed = 0;
            for (size_t i = 0; i < (size_t)res * res; i++)
                if (memcmp(before + i * 4, after + i * 4, 4)) changed++;
            ts_log(changed > 100 ? TS_LOG_INFO : TS_LOG_ERROR,
                   "stroke changed %llu texel(s) of %u (%.2f%%)", (unsigned long long)changed, res * res,
                   100.0 * changed / (res * res));
            if (changed <= 100) fails++;

            // Undo must restore byte-exactly -- that is the non-destructive promise.
            painter_undo(&pn);
            painter_readback(&pn, tp.target, after);
            u64 diffAfterUndo = 0;
            for (size_t i = 0; i < (size_t)res * res; i++)
                if (memcmp(before + i * 4, after + i * 4, 4)) diffAfterUndo++;
            ts_log(diffAfterUndo == 0 ? TS_LOG_INFO : TS_LOG_ERROR,
                   "undo: %s (%llu texel(s) still differ)",
                   diffAfterUndo == 0 ? "byte-exact restore" : "FAILED",
                   (unsigned long long)diffAfterUndo);
            if (diffAfterUndo) fails++;
        }

        // Camo generator.
        pn.camo[tp.target].visible = true;
        painter_regen_camo(&pn, tp.target);
        painter_readback(&pn, tp.target, after);
        u64 camoChanged = 0;
        for (size_t i = 0; i < (size_t)res * res; i++) if (memcmp(before + i * 4, after + i * 4, 4)) camoChanged++;
        ts_log(camoChanged > 1000 ? TS_LOG_INFO : TS_LOG_WARN, "camo layer changed %llu texel(s)",
               (unsigned long long)camoChanged);
        pn.camo[tp.target].visible = false;
        painter_regen_camo(&pn, tp.target);

        // Decal placement.
        if (picked) {
            i32 id = painter_add_decal(&pn, (u32)h.target, 0, h);
            ts_log(id >= 0 ? TS_LOG_INFO : TS_LOG_ERROR, "decal placement: id %d", id);
            if (id < 0) fails++;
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
            bool swapped = swap_model(&gfx, &mesh, &view, &pn, &cam, &st, a, "samples/V-12D.glb",
                                      (f32)a.width / (f32)a.height);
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
                    size_t bytes2 = (size_t)tp2->w * tp2->w * 4;
                    u8* pb = (u8*)malloc(bytes2); u8* pa = (u8*)malloc(bytes2);
                    painter_readback(&pn, tp2->target, pb);
                    pn.brush.radius = 0.6f; pn.brush.hardness = 0.9f; pn.brush.opacity = 1.0f;
                    pn.brush.color[0] = 0.1f; pn.brush.color[1] = 0.4f; pn.brush.color[2] = 1.0f;
                    pn.brush.maskMode = false;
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
                                  (f32)a.width / (f32)a.height);
            Ray r3; Hit h3;
            cam_ray(&cam, 1.0f, a.width / 2, a.height / 2, a.width, a.height, &r3);
            bool stillOk = !bad && painter_pick(&pn, r3, &h3);
            ts_log(stillOk ? TS_LOG_INFO : TS_LOG_ERROR,
                   "swap_model(bad path): %s, pipeline %s",
                   bad ? "WRONGLY SUCCEEDED" : "rejected", stillOk ? "still works" : "BROKEN");
            if (!stillOk) fails++;
        }

        // ---- format parity: the same model exported as .obj must import to the SAME
        // paint targets, triangle partition and bbox as the .glb. This is the regression
        // that catches UV-rule (-v vs 1-v) and run-splitting drift in the Wavefront
        // importer; the two files are byte-different encodings of one gamemodel3d export.
        {
            MeshDB mo;
            if (!mesh_load_any(&mo, "samples/V-12D.obj")) { ts_log(TS_LOG_ERROR, "obj load failed"); fails++; }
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
                mesh_free(&mo);
            }
            // STL must be refused with a reason -- no UVs means no paint target, and a
            // half-loaded "model" would export skins the game cannot use.
            MeshDB ms;
            bool stlOk = mesh_load_any(&ms, "samples/V-12D.stl");
            // The ERROR line above is the refusal's own message, expected here; the
            // assertion is on the outcome.
            ts_log(!stlOk ? TS_LOG_INFO : TS_LOG_ERROR, "stl refusal: %s",
                   stlOk ? "WRONGLY ACCEPTED" : "rejected (no UVs/materials)");
            if (stlOk) { mesh_free(&ms); fails++; }

            // A gamemodel3d download is a ZIP until it is unpacked; loading it must be
            // refused with a NAMED reason (the user's "the app did not refresh" report
            // was exactly this, invisible because a run.bat window has no console).
            MeshDB mz;
            bool zipOk = mesh_load_any(&mz, "samples/V-12D.zip");
            ts_log(!zipOk ? TS_LOG_INFO : TS_LOG_ERROR, "zip refusal: %s",
                   zipOk ? "WRONGLY ACCEPTED" : "rejected (un-extracted ZIP detected)");
            if (zipOk) { mesh_free(&mz); fails++; }
        }

        free(before); free(after);
        ts_log(fails ? TS_LOG_ERROR : TS_LOG_INFO, "selftest: %d failure(s)", fails);
        view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx);
        return fails ? 1 : 0;
    }

    // ------------------------------------------------------------ headless
    if (a.headless) {
        if (a.exportDir) {
            if (!tmpl.loaded) {
                const char* names[TS_MAX_TARGETS]; u32 nn = 0;
                for (u32 k = 0; k < mesh.targetCount && k < TS_MAX_TARGETS; k++)
                    if (mesh.targets[k].triCount) names[nn++] = mesh.targets[k].mtlName;
                wt_template_synthesize(&tmpl, a.vehicle ? a.vehicle : "thunderskin", names, nn);
            }
            int rc = run_export(&pn, &tmpl, &st, a.fmt, &pn.scratch);
            view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx);
            return rc;
        }
        Texture off;
        if (!tex_create_fmt(&gfx, &off, a.width, a.height, DXGI_FORMAT_R8G8B8A8_UNORM, true, false)) {
            view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx); return 2;
        }
        u8* px = (u8*)malloc((size_t)a.width * a.height * 4);
        NkD3D11 nk;
        bool haveUI = a.noUI ? false : nkd3d_init(&nk, &gfx, uiFontPixelHeight(0));

        if (a.paintDemo) {
            // Stroke across the airframe through the real pipeline, so a screenshot is
            // visual proof that painting works, not just a counter in the selftest.
            pn.brush.radius = 0.35f; pn.brush.hardness = 0.85f; pn.brush.opacity = 1.0f;
            pn.brush.color[0] = 0.85f; pn.brush.color[1] = 0.15f; pn.brush.color[2] = 0.10f;
            pn.brush.maskMode = false;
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
            if (haveUI) { build_ui(&nk, &pn, &tmpl, &st, st.modelPath, &mesh, 0.0, off.w, off.h); nkd3d_render(&nk, off.rtv, off.w, off.h); }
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
        return 0;
    }

    // ------------------------------------------------------------ windowed
    WinState win;
    if (!win_create(&win, "ThunderSkin - War Thunder livery tool", a.width, a.height)) {
        view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx); return 2;
    }
    SwapChain sc;
    if (!swapchain_create(&gfx, &sc, win.hwnd, win.w, win.h)) {
        win_destroy(&win); view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx); return 2;
    }
    NkD3D11 nk;
    bool haveUI = a.noUI ? false : nkd3d_init(&nk, &gfx, uiFontPixelHeight(win.hwnd));
    AppState app = st;
    app.hwnd = win.hwnd;   // the file dialog wants the real window as owner

    LARGE_INTEGER freq, tLast, tNow;
    QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&tLast);
    u32 frames = 0; f64 fpsAcc = 0, fps = 0; u32 titleTick = 0;
    char title[256];
    bool painting = false;
    bool uiDrag = false;     // a left-button gesture that began over the panel

    while (win_poll(&win)) {
        if (win.resized) { swapchain_resize(&gfx, &sc, win.w, win.h); win.resized = false; }

        // The panel owns the cursor when it is under it: without this gate, scrolling over
        // the sidebar also zoomed the camera, and dragging a slider painted a stroke on the
        // model at the same time.
        bool overUI = haveUI && nkd3d_point_in_ui(&nk, win.mx, win.my);
        if (win.lmb && overUI && !painting) uiDrag = true;      // gesture started in the UI
        if (!win.lmb) uiDrag = false;
        bool uiHolds = overUI || uiDrag;

        // Right/middle drag orbits; left drag paints. Kept disjoint so a stroke can never
        // rotate the camera mid-paint (which would change texel ownership under the brush).
        // Every wheel notch logs its own decision. Without this, "the panel no longer
        // steals the wheel" is only checkable by a human at the keyboard; with it, a
        // scripted PostMessage test can prove dist changed only over the viewport.
        if (win.wheel) {
            f32 before = cam.dist;
            if (!uiHolds) cam_orbit(&cam, 0, 0, win.wheel);
            if (a.logInput) ts_log(TS_LOG_INFO, "wheel %+d at (%d,%d) overUI=%d -> dist %.2f -> %.2f, panelScrollY=%u",
                   win.wheel, win.mx, win.my, uiHolds ? 1 : 0, before, cam.dist, app.panelScrollY);
        } else if (!uiHolds && (win.rmb || win.mmb) && !win.lmb) {
            cam_orbit(&cam, win.dx, win.dy, 0);
        }
        if (a.projScale != 1.0f) { /* diagnostic only */ }
        cam_update(&cam, (f32)win.w / (f32)(win.h ? win.h : 1));

        // Brush settings live in the panel; mirror them into the painter each frame.
        pn.brush.radius = app.brushRadius;
        pn.brush.hardness = app.brushHardness;
        pn.brush.opacity = app.brushOpacity;
        pn.brush.color[0] = app.brushColor[0]; pn.brush.color[1] = app.brushColor[1];
        pn.brush.color[2] = app.brushColor[2]; pn.brush.color[3] = 1.0f;
        pn.brush.maskMode = app.maskMode != 0;
        pn.lastTriValid = pn.lastTri < pn.triCount;

        if (win.keyZ && (win.ctrl)) painter_undo(&pn);

        if (win.lmb && !uiHolds) {
            Ray r;
            cam_ray(&cam, (f32)win.w / (f32)(win.h ? win.h : 1), win.mx, win.my, win.w, win.h, &r);
            Hit h;
            if (painter_pick(&pn, r, &h)) {
                if (!painting) { painter_stroke_begin(&pn, h); painting = true; }
                else painter_stroke_move(&pn, cam.viewProj, h);
                pn.lastHit = h; pn.lastHitValid = true;
            }
        } else if (painting) {
            painter_stroke_end(&pn);
            painting = false;
        }

        view_render(&view, &cam, sc.rtv, sc.w, sc.h);
        if (haveUI) {
            nkd3d_input(&nk, &win);
            build_ui(&nk, &pn, &tmpl, &app, app.modelPath, &mesh, fps, sc.w, sc.h);
            nkd3d_render(&nk, sc.rtv, sc.w, sc.h);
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
                           (f32)sc.w / (f32)(sc.h ? sc.h : 1)))
                snprintf(app.lastLoadMsg, sizeof(app.lastLoadMsg), "loaded: %s", base);
            else
                snprintf(app.lastLoadMsg, sizeof(app.lastLoadMsg), "FAILED to load %s -- old model kept (see thunderskin.log)", base);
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
            SetWindowTextA(win.hwnd, title);
        }
        win_end_frame(&win);
    }

    if (haveUI) nkd3d_destroy(&nk);
    swapchain_destroy(&gfx, &sc);
    win_destroy(&win);
    view_destroy(&view); painter_destroy(&pn); mesh_free(&mesh); gfx_destroy(&gfx);
    return 0;
}
