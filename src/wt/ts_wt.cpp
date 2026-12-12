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
    t->synthesized = false;
    snprintf(t->note, sizeof(t->note), "not loaded");

    // Find the single .blk in the folder. W-family on purpose: the A-family converts
    // the pattern through the system ANSI code page, so a Chinese template folder is
    // simply "not found" here -- and a not-found scan elsewhere reads as a clean
    // validation run (see ts_find_first).
    char pattern[600];
    snprintf(pattern, sizeof(pattern), "%s/*.blk", folder);
    TsFind fd;
    if (!ts_find_first(pattern, &fd)) {
        snprintf(t->note, sizeof(t->note), "no .blk found in %s", folder);
        return false;
    }
    char blkPath[600];
    snprintf(blkPath, sizeof(blkPath), "%s/%s", folder, fd.name);
    ts_find_close(&fd);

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
    char* raw = (char*)ts_read_file(&a, blkPath, &len);
    if (!raw) { snprintf(t->note, sizeof(t->note), "cannot read %s", blkPath); arena_free(&a); return false; }
    // ts_read_file pushes exactly len bytes, so raw[len] sits OUTSIDE the arena's
    // accounting -- and the first block copy below (align 1) returns exactly that
    // address, eating any terminator written there. File text and block copies then
    // concatenate into one long string: after the last real block the scanner walks
    // into the FIRST block's copy and parses it again, so every loaded template grew
    // a duplicate of its first rule at the end (measured on a real game template:
    // 6 rules -> 7, bug #25). Copy into a buffer whose terminator the arena owns.
    char* text = (char*)arena_push(&a, len + 1, 16);
    if (!text) { snprintf(t->note, sizeof(t->note), "out of memory reading %s", blkPath); arena_free(&a); return false; }
    memcpy(text, raw, len);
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

// ---------------------------------------------------------------------------
// Game-safe file names
// ---------------------------------------------------------------------------

// The official rule (and what wt_validate enforces): texture file names are lowercase
// ASCII letters, digits and '_'. Model material names are not necessarily that -- a
// Chinese community model carries names like "车身_迷彩" -- and writing such a name
// straight into the .blk produces a folder the game cannot use. Fold what can be
// folded, drop what cannot, and never emit an empty or colliding name.
// Returns false when anything had to change.
static bool ascii_safe_name(const char* src, char* out, size_t cap, const char* fallback) {
    size_t o = 0;
    bool changed = false;
    bool prevUnder = true;                       // a leading '_' is dropped as well
    for (const unsigned char* p = (const unsigned char*)src; p && *p; p++) {
        char c = (char)*p;
        if (c >= 'A' && c <= 'Z') { c = (char)(c - 'A' + 'a'); changed = true; }
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            c = '_'; changed = true;
        }
        if (c == '_') {
            if (prevUnder) continue;             // collapse runs of separators
            prevUnder = true;
        } else prevUnder = false;
        if (o + 1 >= cap) { changed = true; break; }
        out[o++] = c;
    }
    while (o && out[o - 1] == '_') { o--; changed = true; }
    out[o] = 0;
    if (!o) { snprintf(out, cap, "%s", fallback); return false; }
    return !changed;
}

static void record_rename(TsTemplate* t, const char* from, const char* to) {
    if (t->renameCount >= (u32)(sizeof(t->renames) / sizeof(t->renames[0]))) return;
    snprintf(t->renames[t->renameCount++], sizeof(t->renames[0]), "'%s' -> '%s'", from, to);
}

// Appends _<index> until the name is unique among the rules built so far. Two
// different Chinese material names can fold to the same ASCII stem ("body_车身" and
// "body_迷彩" both become "body"), and a silent collision would make one texture
// overwrite the other while every check still passed.
static void make_unique(TsTemplate* t, char* name, size_t cap, u32 index) {
    for (int guard = 0; guard < 64; guard++) {
        bool clash = false;
        for (u32 k = 0; k < t->ruleCount; k++) {
            const char* other = t->rules[k].to;
            size_t nl = strlen(name);
            if (!strncmp(other, name, nl) && (other[nl] == '.' || other[nl] == 0)) { clash = true; break; }
        }
        if (!clash) return;
        char stem[96];
        snprintf(stem, sizeof(stem), "%s", name);
        for (char* q = stem + strlen(stem) - 1; q >= stem; q--)
            if (*q == '_' && q[1] >= '0' && q[1] <= '9') { *q = 0; break; }
            else if (*q == '_') break;
        snprintf(name, cap, "%s_%u", stem, index);
    }
}

bool wt_template_synthesize(TsTemplate* t, const char* vehicleId, const char* const* texNames, u32 count) {
    ZeroMemory(t, sizeof(*t));
    char vid[128];
    if (!ascii_safe_name(vehicleId ? vehicleId : "skin", vid, sizeof(vid), "skin"))
        record_rename(t, vehicleId ? vehicleId : "", vid);
    snprintf(t->vehicleId, sizeof(t->vehicleId), "%s", vid);
    t->folder[0] = 0;
    t->synthesized = true;
    for (u32 i = 0; i < count && t->ruleCount < 64; i++) {
        TsRule& ru = t->rules[t->ruleCount];
        ZeroMemory(&ru, sizeof(ru));
        // Some exporters (this GLB included) ship images with NO names, so fall back to
        // a positional name rather than emitting an empty filename.
        char nm[96];
        if (texNames[i] && texNames[i][0]) snprintf(nm, sizeof(nm), "%s", texNames[i]);
        else snprintf(nm, sizeof(nm), "%s_tex%u", t->vehicleId, i);
        char safe[96], fallback[96];
        snprintf(fallback, sizeof(fallback), "%s_tex%u", t->vehicleId, i);
        if (!ascii_safe_name(nm, safe, sizeof(safe), fallback)) record_rename(t, nm, safe);
        make_unique(t, safe, sizeof(safe), i);
        // Game texture names carry a suffix (`_c*` for colour) that the exported file
        // name does not. Synthesising this is a guess: it must be flagged unverified.
        snprintf(ru.from, sizeof(ru.from), "%s_c*", safe);
        snprintf(ru.to, sizeof(ru.to), "%s.tga", safe);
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
    snprintf(path, sizeof(path), "%s/%s.blk", folder, t->vehicleId[0] ? t->vehicleId : "skin");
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

bool wt_set_vehicle_id(TsTemplate* t, const char* vehicleId) {
    if (!vehicleId || !vehicleId[0]) return true;          // nothing typed: keep current
    char safe[128];
    if (ascii_safe_name(vehicleId, safe, sizeof(safe), "skin")) {
        snprintf(t->vehicleId, sizeof(t->vehicleId), "%s", safe);
        return true;
    }
    record_rename(t, vehicleId, safe);
    snprintf(t->vehicleId, sizeof(t->vehicleId), "%s", safe);
    return false;
}

bool wt_rule_matches(const char* fromPattern, const char* texName) {
    if (!fromPattern || !texName || !texName[0]) return false;   // nameless target: nothing to match
    // Only the file part of the name takes part: an OBJ mtlName can carry a directory
    // ("textures/object_122tm_body_c_ussr_camo_green.jpg").
    const char* base = strrchr(texName, '/');
    const char* bs = strrchr(texName, '\\');
    if (bs && (!base || bs > base)) base = bs;
    base = base ? base + 1 : texName;
    size_t stem = 0;
    while (fromPattern[stem] && fromPattern[stem] != '*') stem++;
    if (!stem) return false;                                     // "*": refuse to match everything
    return _strnicmp(base, fromPattern, stem) == 0;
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

void wt_validate(TsReport* rep, const char* folder, const TsTemplate* t, bool isAircraft, u32 skippedRules) {
    ZeroMemory(rep, sizeof(*rep));

    // Exactly one .blk in the archive. Both scans are W-family: with FindFirstFileA on
    // a CJK folder every handle comes back INVALID, blkCount stays 0 and the stray-file
    // loop never runs -- so the folder is reported as empty rather than as unreadable,
    // and an export that was never checked looks like one that passed.
    char pat[600];
    snprintf(pat, sizeof(pat), "%s/*.blk", folder);
    TsFind fd;
    u32 blkCount = 0;
    if (ts_find_first(pat, &fd)) {
        do { blkCount++; } while (ts_find_next(&fd));
        ts_find_close(&fd);
    }
    if (blkCount == 0) add_issue(rep, TS_V_ERROR, "no .blk config in the output folder");
    else if (blkCount > 1) add_issue(rep, TS_V_ERROR, "%u .blk files: the archive must contain exactly one", blkCount);

    for (u32 i = 0; i < t->ruleCount; i++) {
        const TsRule& ru = t->rules[i];
        char path[600];
        snprintf(path, sizeof(path), "%s/%s", folder, ru.to);

        if (!ascii_ok(ru.to)) add_issue(rep, TS_V_ERROR, "'%s': use lowercase ASCII letters, digits and '_' only", ru.to);

        u32 w = 0, hgt = 0;
        if (!tex_dims(path, &w, &hgt)) {
            add_issue(rep, TS_V_ERROR, "'%s' referenced by the .blk is missing from the folder", ru.to);
        } else {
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
    u32 stray = 0;
    if (ts_find_first(pat, &fd)) {
        do {
            const char* name = fd.name;
            if (!_stricmp(name, ".") || !_stricmp(name, "..")) continue;
            const char* dot = strrchr(name, '.');
            bool isTex = dot && (!_stricmp(dot, ".dds") || !_stricmp(dot, ".tga") || !_stricmp(dot, ".png"));
            if (isTex) {
                bool found = false;
                for (u32 i = 0; i < t->ruleCount; i++) if (!_stricmp(t->rules[i].to, name)) { found = true; break; }
                if (!found) stray++;
                rep->totalBytes += fd.size;
            }
        } while (ts_find_next(&fd));
        ts_find_close(&fd);
    }
    if (stray) add_issue(rep, TS_V_ERROR, "%u texture file(s) not referenced by the .blk", stray);

    if (isAircraft && t->ruleCount)
        add_issue(rep, TS_V_WARN, "aircraft: only fixed camouflage is possible (no scalable layer), and the diffuse alpha must be "
                                  "mostly white or panels disappear when damaged");

    u64 cap = isAircraft ? (70ull << 20) : (40ull << 20);
    if (rep->totalBytes > cap)
        add_issue(rep, TS_V_WARN, "archive is %.1f MB; recommended limit is %llu MB",
                  rep->totalBytes / 1048576.0, cap >> 20);

    // Rules that never became files must be visible in the report: a 5-file export
    // driven by a 6-rule template is a partial skin, and "no problems found" would
    // read as a complete one.
    if (skippedRules)
        add_issue(rep, TS_V_WARN, "%u template rule(s) matched no paint target and were omitted from the .blk",
                  skippedRules);

    if (!rep->count) add_issue(rep, TS_V_OK, "no problems found (%u rules, %.1f MB)", t->ruleCount, rep->totalBytes / 1048576.0);
}

// ---------------------------------------------------------------------------
// Texture output
// ---------------------------------------------------------------------------

// The WT contract (wiki.warthunder.com/cdk/creation_camo, enforced by wt_validate):
// camo textures must be SQUARE with a side in {128,256,512,1024,2048,4096}. Some
// community models carry non-square diffuse maps (measured on the 122 sample: gun
// 1024x512, ammo 1024x128, track 1024x256, barrel 64x256). The game samples those
// UVs over the full [0,1]^2 of whatever file replaces the texture, so the only
// transform that keeps skin and geometry aligned is a STRETCH to square --
// letterboxing would shift every texel correspondence. Square sources pass through
// untouched, which is what keeps the byte-exact export promise (spike2) intact.
bool wt_write_texture(const char* path, const char* fmt, const u8* rgba, u32 w, u32 h, Arena* scratch) {
    if (w != h) {
        u32 S = 128;
        while (S < (w > h ? w : h) && S < 4096) S <<= 1;
        u8* sq = (u8*)arena_push(scratch, (size_t)S * S * 4, 16);
        if (!sq) return false;
        // bilinear, texel-centre aligned; the clamp happens BEFORE the floor so edge
        // weights collapse to 0 instead of interpolating with a virtual outside row.
        auto axis = [](f32 f, u32 n, i32* out, f32* tw) {
            if (f < 0) f = 0;
            if (f > (f32)(n - 1)) f = (f32)(n - 1);
            i32 i0 = (i32)f;
            *out = i0; *tw = f - (f32)i0;
        };
        for (u32 y = 0; y < S; y++) {
            i32 y0, y1; f32 ty;
            axis(((f32)y + 0.5f) * (f32)h / (f32)S - 0.5f, h, &y0, &ty);
            y1 = (y0 + 1 < (i32)h) ? y0 + 1 : y0;
            for (u32 x = 0; x < S; x++) {
                i32 x0, x1; f32 tx;
                axis(((f32)x + 0.5f) * (f32)w / (f32)S - 0.5f, w, &x0, &tx);
                x1 = (x0 + 1 < (i32)w) ? x0 + 1 : x0;
                const u8* p00 = rgba + ((size_t)y0 * w + x0) * 4;
                const u8* p10 = rgba + ((size_t)y0 * w + x1) * 4;
                const u8* p01 = rgba + ((size_t)y1 * w + x0) * 4;
                const u8* p11 = rgba + ((size_t)y1 * w + x1) * 4;
                u8* d = sq + ((size_t)y * S + x) * 4;
                for (int c = 0; c < 4; c++) {
                    f32 top = p00[c] + (p10[c] - p00[c]) * tx;
                    f32 bot = p01[c] + (p11[c] - p01[c]) * tx;
                    d[c] = (u8)(top + (bot - top) * ty + 0.5f);
                }
            }
        }
        rgba = sq; w = h = S;
    }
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
