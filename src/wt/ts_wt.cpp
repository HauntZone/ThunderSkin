#include "ts_wt.h"
#include "../tex/ts_encode.h"
#include <stdio.h>

// ---------------------------------------------------------------------------
// .blk parsing. Deliberately a tolerant scanner rather than a BLK grammar
// implementation: we only ever need the camouflage directives, and the real files
// carry comments and spacing that a strict parser would trip over.
// ---------------------------------------------------------------------------

static const char* find_quote_pair(const char* haystack, const char* needle, char* out, size_t cap) {
    const char* p = strstr(haystack, needle);
    if (!p) return 0;
    p = strchr(p, '"');
    if (!p) return 0;
    p++;
    const char* e = strchr(p, '"');
    if (!e) return 0;
    size_t n = (size_t)(e - p);
    if (n >= cap) n = cap - 1;
    memcpy(out, p, n);
    out[n] = 0;
    return e;
}

bool wt_template_load(TsTemplate* t, const char* folder) {
    ZeroMemory(t, sizeof(*t));
    t->folder[0] = 0;
    snprintf(t->note, sizeof(t->note), "not loaded");

    // Find the single .blk in the folder.
    char pattern[600];
    snprintf(pattern, sizeof(pattern), "%s/*.blk", folder);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        snprintf(t->note, sizeof(t->note), "no .blk found in %s", folder);
        return false;
    }
    char blkPath[600];
    snprintf(blkPath, sizeof(blkPath), "%s/%s", folder, fd.cFileName);
    FindClose(h);

    // The .blk base name IS the vehicle internal id.
    const char* base = strrchr(blkPath, '/');
    base = base ? base + 1 : blkPath;
    size_t bl = strlen(base);
    if (bl > 4 && base[bl - 4] == '.') bl -= 4;
    if (bl >= sizeof(t->vehicleId)) bl = sizeof(t->vehicleId) - 1;
    memcpy(t->vehicleId, base, bl);
    t->vehicleId[bl] = 0;
    snprintf(t->folder, sizeof(t->folder), "%s", folder);

    Arena a; arena_init(&a, 4u << 20);
    size_t len = 0;
    char* text = (char*)ts_read_file(&a, blkPath, &len);
    if (!text) { snprintf(t->note, sizeof(t->note), "cannot read %s", blkPath); arena_free(&a); return false; }
    text[len] = 0;

    const char* p = text;
    while (*p) {
        const char* r = strstr(p, "replace_tex");
        const char* s = strstr(p, "set_tex");
        const char* hit = 0;
        TsTexKind kind = TS_TK_REPLACE;
        if (r && (!s || r < s)) { hit = r; kind = TS_TK_REPLACE; }
        else if (s) { hit = s; kind = TS_TK_SET; }
        if (!hit) break;

        const char* close = strchr(hit, '}');
        if (!close) break;
        size_t span = (size_t)(close - hit) + 1;
        char* block = (char*)arena_push(&a, span + 1, 1);
        if (!block) break;
        memcpy(block, hit, span);
        block[span] = 0;

        if (t->ruleCount < 64) {
            TsRule& ru = t->rules[t->ruleCount];
            ZeroMemory(&ru, sizeof(ru));
            ru.kind = kind;
            find_quote_pair(block, "from", ru.from, sizeof(ru.from));
            find_quote_pair(block, "to", ru.to, sizeof(ru.to));
            char param[64] = { 0 };
            if (find_quote_pair(block, "param", param, sizeof(param)))
                ru.camoSkinTex = (strcmp(param, "camo_skin_tex") == 0);
            if (ru.from[0] && ru.to[0]) t->ruleCount++;
        }
        p = close + 1;
    }
    arena_free(&a);
    t->loaded = t->ruleCount > 0;
    snprintf(t->note, sizeof(t->note), "%u rules, vehicle id '%s'", t->ruleCount, t->vehicleId);
    return t->loaded;
}

bool wt_template_synthesize(TsTemplate* t, const char* vehicleId, const char* const* texNames, u32 count) {
    ZeroMemory(t, sizeof(*t));
    snprintf(t->vehicleId, sizeof(t->vehicleId), "%s", vehicleId);
    t->folder[0] = 0;
    for (u32 i = 0; i < count && t->ruleCount < 64; i++) {
        TsRule& ru = t->rules[t->ruleCount];
        ZeroMemory(&ru, sizeof(ru));
        // Some exporters (this GLB included) ship images with NO names, so fall back to
        // a positional name rather than emitting an empty filename.
        char nm[96];
        if (texNames[i] && texNames[i][0]) snprintf(nm, sizeof(nm), "%s", texNames[i]);
        else snprintf(nm, sizeof(nm), "%s_tex%u", vehicleId, i);
        // Game texture names carry a suffix (`_c*` for colour) that the exported file
        // name does not. Synthesising this is a guess: it must be flagged unverified.
        snprintf(ru.from, sizeof(ru.from), "%s_c*", nm);
        snprintf(ru.to, sizeof(ru.to), "%s.tga", nm);
        ru.kind = TS_TK_SET;
        ru.camoSkinTex = true;
        t->ruleCount++;
    }
    t->loaded = t->ruleCount > 0;
    snprintf(t->note, sizeof(t->note), "SYNTHESISED from model texture names -- from: patterns are guesses, verify in game");
    return t->loaded;
}

bool wt_template_write(const TsTemplate* t, const char* folder) {
    char path[600];
    snprintf(path, sizeof(path), "%s/%s.blk", folder, t->vehicleId);
    FILE* f = ts_fopen(path, "wb");
    if (!f) { ts_log(TS_LOG_ERROR, "cannot create %s", path); return false; }

    // `name:t="user"` is required to be present, verbatim per the official page.
    fprintf(f, "name:t=\"user\"\n");
    for (u32 i = 0; i < t->ruleCount; i++) {
        const TsRule& ru = t->rules[i];
        if (ru.kind == TS_TK_SET) {
            fprintf(f, "set_tex {\n");
            fprintf(f, "  from:t=\"%s\"\n", ru.from);
            fprintf(f, "  to:t=\"%s\"\n", ru.to);
            // param is mandatory in set_tex and must never appear in replace_tex.
            if (ru.camoSkinTex) fprintf(f, "  param:t=\"camo_skin_tex\"\n");
            fprintf(f, "}\n");
        } else {
            fprintf(f, "replace_tex {\n");
            fprintf(f, "  from:t=\"%s\"\n", ru.from);
            fprintf(f, "  to:t=\"%s\"\n", ru.to);
            fprintf(f, "}\n");
        }
    }
    fclose(f);
    ts_log(TS_LOG_INFO, "wrote %s (%u rules)", path, t->ruleCount);
    return true;
}

// ---------------------------------------------------------------------------
// Validation
// ---------------------------------------------------------------------------

const char* wt_severity_name(int s) { return s == TS_V_ERROR ? "ERROR" : (s == TS_V_WARN ? "WARN" : "ok"); }

static void add_issue(TsReport* rep, int sev, const char* fmt, ...) {
    if (rep->count >= 32) return;
    TsIssue& it = rep->issues[rep->count++];
    it.severity = sev;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(it.msg, sizeof(it.msg), fmt, ap);
    va_end(ap);
    if (sev > rep->worst) rep->worst = sev;
}

// Reads width/height from a DDS, TGA or PNG header without decoding anything.
static bool tex_dims(const char* path, u32* w, u32* h) {
    FILE* f = ts_fopen(path, "rb");
    if (!f) return false;
    u8 hdr[32];
    size_t got = fread(hdr, 1, sizeof(hdr), f);
    fclose(f);
    if (got < 18) return false;
    if (!memcmp(hdr, "DDS ", 4) && got >= 20) {
        *h = hdr[12] | (hdr[13] << 8) | (hdr[14] << 16) | (hdr[15] << 24);
        *w = hdr[16] | (hdr[17] << 8) | (hdr[18] << 16) | (hdr[19] << 24);
        return true;
    }
    if (got >= 18 && !memcmp(hdr, "\x89PNG\r\n\x1a\n", 8)) {
        *w = (hdr[16] << 24) | (hdr[17] << 16) | (hdr[18] << 8) | hdr[19];
        *h = (hdr[20] << 24) | (hdr[21] << 16) | (hdr[22] << 8) | hdr[23];
        return true;
    }
    if (got >= 18) {   // TGA: no signature, dimensions at 12..15 little-endian
        *w = hdr[12] | (hdr[13] << 8);
        *h = hdr[14] | (hdr[15] << 8);
        return *w && *h;
    }
    return false;
}

static bool allowed_size(u32 v) {
    return v == 128 || v == 256 || v == 512 || v == 1024 || v == 2048 || v == 4096;
}

static bool ascii_ok(const char* name) {
    for (const char* p = name; *p; p++) {
        if (*p >= 'A' && *p <= 'Z') return false;   // official: no capitals
        if (*p == '-' || *p == ' ' || *p == '+') return false;
        if (!(( *p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' ||
              *p == '.' || *p == '/')) return false;
    }
    return true;
}

void wt_validate(TsReport* rep, const char* folder, const TsTemplate* t, bool isAircraft) {
    ZeroMemory(rep, sizeof(*rep));

    // Exactly one .blk in the archive.
    char pat[600];
    snprintf(pat, sizeof(pat), "%s/*.blk", folder);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    u32 blkCount = 0;
    while (h != INVALID_HANDLE_VALUE) { blkCount++; if (!FindNextFileA(h, &fd)) break; }
    if (h != INVALID_HANDLE_VALUE) FindClose(h);
    if (blkCount == 0) add_issue(rep, TS_V_ERROR, "no .blk config in the output folder");
    else if (blkCount > 1) add_issue(rep, TS_V_ERROR, "%u .blk files: the archive must contain exactly one", blkCount);

    u32 referenced = 0;
    for (u32 i = 0; i < t->ruleCount; i++) {
        const TsRule& ru = t->rules[i];
        char path[600];
        snprintf(path, sizeof(path), "%s/%s", folder, ru.to);

        if (!ascii_ok(ru.to)) add_issue(rep, TS_V_ERROR, "'%s': use lowercase ASCII letters, digits and '_' only", ru.to);

        u32 w = 0, hgt = 0;
        if (!tex_dims(path, &w, &hgt)) {
            add_issue(rep, TS_V_ERROR, "'%s' referenced by the .blk is missing from the folder", ru.to);
        } else {
            referenced++;
            rep->totalBytes += 0;   // sized separately below
            if (w != hgt) add_issue(rep, TS_V_ERROR, "'%s' is %ux%u: camouflage textures must be square", ru.to, w, hgt);
            if (!allowed_size(w)) {
                if (w == 8192) add_issue(rep, isAircraft ? TS_V_WARN : TS_V_ERROR,
                                        "'%s' is 8192: allowed only for high-rank aircraft/bombers", ru.to);
                else add_issue(rep, TS_V_ERROR, "'%s' side %u is not in {128,256,512,1024,2048,4096}", ru.to, w);
            }
            if (w < 2048) add_issue(rep, TS_V_WARN, "'%s' is %u px; base vehicle textures should be >= 2048", ru.to, w);
            const char* dot = strrchr(ru.to, '.');
            if (dot && _stricmp(dot, ".png") == 0)
                add_issue(rep, TS_V_ERROR, "'%s' is PNG: the official format page lists only .dds and .tga", ru.to);
        }

        // param placement: mandatory in set_tex, forbidden in replace_tex. Both
        // mistakes are reported to crash the client.
        if (ru.kind == TS_TK_REPLACE && ru.camoSkinTex)
            add_issue(rep, TS_V_ERROR, "rule %u: param:t=\"camo_skin_tex\" inside replace_tex will crash the game", i);
        if (ru.kind == TS_TK_SET && !ru.camoSkinTex)
            add_issue(rep, TS_V_WARN, "rule %u: set_tex without param:t=\"camo_skin_tex\" may not register as a skin", i);

        // Normal maps go through replace_tex only.
        if (strstr(ru.to, "_n.") && ru.kind == TS_TK_SET)
            add_issue(rep, TS_V_ERROR, "normal map '%s' must use replace_tex, not set_tex", ru.to);

        // Trophy-track guidance from the official page.
        if (ru.kind == TS_TK_REPLACE && (strstr(ru.to, "_body") || strstr(ru.to, "_turret")))
            add_issue(rep, TS_V_WARN, "replace_tex on '%s' greatly reduces the chance of being picked for a Camouflage Trophy", ru.to);

        if (strstr(ru.to, "cockpit") || strstr(ru.to, "jet_flame"))
            add_issue(rep, TS_V_ERROR, "'%s': cockpit and engine-flame textures must not be changed", ru.to);
    }

    // No unreferenced texture files.
    snprintf(pat, sizeof(pat), "%s/*.*", folder);
    h = FindFirstFileA(pat, &fd);
    u32 stray = 0;
    while (h != INVALID_HANDLE_VALUE) {
        const char* name = fd.cFileName;
        if (!_stricmp(name, ".") || !_stricmp(name, "..")) { if (!FindNextFileA(h, &fd)) break; continue; }
        bool isTex = !_stricmp(strrchr(name, '.') ? strrchr(name, '.') : "", ".dds") ||
                     !_stricmp(strrchr(name, '.') ? strrchr(name, '.') : "", ".tga") ||
                     !_stricmp(strrchr(name, '.') ? strrchr(name, '.') : "", ".png");
        if (isTex) {
            bool found = false;
            for (u32 i = 0; i < t->ruleCount; i++) if (!_stricmp(t->rules[i].to, name)) { found = true; break; }
            if (!found) stray++;
            WIN32_FIND_DATAA one;
            char fp[600]; snprintf(fp, sizeof(fp), "%s/%s", folder, name);
            HANDLE hf = FindFirstFileA(fp, &one);
            if (hf != INVALID_HANDLE_VALUE) {
                rep->totalBytes += ((u64)one.nFileSizeHigh << 32) | one.nFileSizeLow;
                FindClose(hf);
            }
        }
        if (!FindNextFileA(h, &fd)) break;
    }
    if (h != INVALID_HANDLE_VALUE) FindClose(h);
    if (stray) add_issue(rep, TS_V_ERROR, "%u texture file(s) not referenced by the .blk", stray);

    if (isAircraft && t->ruleCount)
        add_issue(rep, TS_V_WARN, "aircraft: only fixed camouflage is possible (no scalable layer), and the diffuse alpha must be "
                                  "mostly white or panels disappear when damaged");

    u64 cap = isAircraft ? (70ull << 20) : (40ull << 20);
    if (rep->totalBytes > cap)
        add_issue(rep, TS_V_WARN, "archive is %.1f MB; recommended limit is %llu MB",
                  rep->totalBytes / 1048576.0, cap >> 20);

    if (!rep->count) add_issue(rep, TS_V_OK, "no problems found (%u rules, %.1f MB)", t->ruleCount, rep->totalBytes / 1048576.0);
}

// ---------------------------------------------------------------------------
// Texture output
// ---------------------------------------------------------------------------

bool wt_write_texture(const char* path, const char* fmt, const u8* rgba, u32 w, u32 h, Arena* scratch) {
    if (!strcmp(fmt, "tga")) return tga_write_rgba8(path, rgba, w, h, true);
    if (!strcmp(fmt, "dds32")) return dds_write_rgba8(path, rgba, w, h, 0, true);
    if (!strcmp(fmt, "dds")) {
        u8* blocks = 0; u32 mips = 0;
        u32 bytes = bcn_encode_rgba8(scratch, rgba, w, h, TS_BC3, 0, &blocks, &mips, true);
        if (!bytes) return false;
        return dds_write_bcn(path, blocks, bytes, w, h, mips, TS_BC3);
    }
    ts_log(TS_LOG_ERROR, "unknown texture format '%s'", fmt);
    return false;
}
