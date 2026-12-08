// ThunderSkin core primitives.
//
// Style constraint for this project (see plan): no exceptions, no RTTI, no STL
// containers. Everything here must stay valid C++ that a C caller could mimic,
// so the paint/encode kernels can later be lifted into WASM or a separate tool
// without a rewrite.
#ifndef TS_CORE_H
#define TS_CORE_H

#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>

// ---------------------------------------------------------------- basic types

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  i32;
typedef int64_t  i64;
typedef float    f32;
typedef double   f64;

// Linear "arena" allocator: bump pointer over one block, free only all at once.
// Used for import-time scratch (vertex staging, BVH build, atlas analysis) where
// lifetimes are obvious and per-object free would just fragment the heap.
struct Arena {
    u8*  base;
    size_t cap;
    size_t used;
};

static inline void arena_init(Arena* a, size_t cap) {
    a->base = (u8*)VirtualAlloc(0, cap, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    a->cap = a->base ? cap : 0;
    a->used = 0;
}

static inline void arena_free(Arena* a) {
    if (a->base) { VirtualFree(a->base, 0, MEM_RELEASE); a->base = 0; a->cap = a->used = 0; }
}

static inline size_t arena_align(size_t n, size_t al) { return (n + al - 1) & ~(al - 1); }

static inline void* arena_push(Arena* a, size_t n, size_t align = 16) {
    size_t off = arena_align(a->used, align);
    if (off + n > a->cap) { fprintf(stderr, "[arena] out of memory: need %zu have %zu\n", off + n, a->cap); return 0; }
    a->used = off + n;
    return a->base + off;
}

// Releases the last `bytes` pushed. Only correct for the most recent allocation,
// which is exactly the pattern the per-spike scratch blocks use.
static inline void arena_pop(Arena* a, size_t bytes) {
    if (bytes > a->used) { a->used = 0; return; }
    a->used -= bytes;
}

// Reallocate within an arena only when it is still the top allocation (the common
// "grow a list while scanning" case); otherwise copies.
static inline void* arena_grow(Arena* a, void* p, size_t oldBytes, size_t newBytes, size_t align = 16) {
    if (!newBytes) return 0;
    if (p && (u8*)p + oldBytes > a->base + a->used - 1) {
        a->used = (size_t)((u8*)p - a->base);
        return arena_push(a, newBytes, align);
    }
    void* n = arena_push(a, newBytes, align);
    if (n && p && oldBytes) memcpy(n, p, oldBytes < newBytes ? oldBytes : newBytes);
    return n;
}

// ------------------------------------------------------------------- dynamic array
// Type-safe growable array over an Arena. NOT a std::vector substitute for
// long-lived data: it never shrinks and shares the arena's lifetime.
#define TS_ARR(T) struct { T* items; u32 count; u32 cap; }

#define arr_push(A, T, ARENA, VAL)                                            \
    do {                                                                      \
        if ((A).count == (A).cap) {                                           \
            u32 nc = (A).cap ? (A).cap * 2 : 16;                              \
            T* nb = (T*)arena_push(&(ARENA), sizeof(T) * nc, alignof(T));     \
            if (!nb) break;                                                   \
            if ((A).count) memcpy(nb, (A).items, sizeof(T) * (A).count);      \
            (A).items = nb; (A).cap = nc;                                     \
        }                                                                     \
        (A).items[(A).count++] = (VAL);                                       \
    } while (0)

// ----------------------------------------------------------------------- logging

enum { TS_LOG_INFO = 0, TS_LOG_WARN = 1, TS_LOG_ERROR = 2 };

// Every line also mirrors into ./thunderskin.log: a windowed run started via run.bat has
// no console, and "the UI did nothing" is undiagnosable without a post-mortem trail.
// Append mode + fflush per line; concurrent FILE handles from different TUs are fine
// because each line is one buffered append.
static inline void ts_log(int level, const char* fmt, ...) {
    static const char* tag[3] = { "  ok ", " warn", "fail " };
    static FILE* lf = 0;
    va_list ap;
    fprintf(level == TS_LOG_ERROR ? stderr : stdout, "[%s] ", tag[level]);
    va_start(ap, fmt);
    vfprintf(level == TS_LOG_ERROR ? stderr : stdout, fmt, ap);
    va_end(ap);
    fputc('\n', level == TS_LOG_ERROR ? stderr : stdout);
    // Crash-safe post-mortem: a buffered stdout loses everything before a hard crash
    // (access violations do not run atexit/flush). Line-buffer both streams.
    fflush(level == TS_LOG_ERROR ? stderr : stdout);
    if (!lf) lf = fopen("thunderskin.log", "a");
    if (lf) {
        fprintf(lf, "[%s] ", tag[level]);
        va_start(ap, fmt);
        vfprintf(lf, fmt, ap);
        va_end(ap);
        fputc('\n', lf);
        fflush(lf);
    }
}

#define TS_ASSERT(cond, ...) \
    do { if (!(cond)) { ts_log(TS_LOG_ERROR, "assert: %s", #cond); __VA_ARGS__ ; } } while (0)

// ------------------------------------------------------------------- text encoding
// Text inside the app is UTF-8 (source literals, nuklear, .blk contents, logs).
// Everything that leaves the process for Win32 is UTF-16. These are the only two
// converters in the tree, and both are strict about UTF-8: a sequence that is not
// valid UTF-8 is assumed to be legacy ACP bytes (argv arrives that way on a GBK
// system) and is converted from the ANSI code page instead. Pure ASCII is
// identical under both, which is why this fallback never shows up in tests.
static inline int ts_to_wide(const char* u8, wchar_t* out, int outChars) {
    if (!u8 || !out || outChars <= 0) return 0;
    out[0] = 0;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, u8, -1, out, outChars);
    if (n > 0) return n;
    n = MultiByteToWideChar(CP_ACP, 0, u8, -1, out, outChars);
    if (n > 0) return n;
    SetLastError(ERROR_INVALID_NAME);
    return 0;
}

static inline int ts_from_wide(const wchar_t* w, char* out, int outBytes) {
    if (!w || !out || outBytes <= 0) return 0;
    out[0] = 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, outBytes, 0, 0);
    if (n <= 0) out[0] = 0;
    return n;
}

// Decodes one UTF-8 sequence into a codepoint. Returns the byte count consumed
// (0 at the end of the string, -1 on a malformed sequence). Hand-rolled rather
// than Win32 because callers walk a buffer without NUL guarantees.
static inline int ts_utf8_next(const char* s, u32* cp) {
    const u8* p = (const u8*)s;
    if (!p[0]) { *cp = 0; return 0; }
    if (p[0] < 0x80) { *cp = p[0]; return 1; }
    int need = 0;
    u32 v = 0;
    if ((p[0] & 0xE0) == 0xC0) { v = p[0] & 0x1Fu; need = 1; }
    else if ((p[0] & 0xF0) == 0xE0) { v = p[0] & 0x0Fu; need = 2; }
    else if ((p[0] & 0xF8) == 0xF0) { v = p[0] & 0x07u; need = 3; }
    else return -1;
    for (int i = 1; i <= need; i++) {
        if ((p[i] & 0xC0) != 0x80) return -1;
        v = (v << 6) | (u32)(p[i] & 0x3F);
    }
    if (need == 1 && v < 0x80) return -1;         // overlong
    if (need == 2 && v < 0x800) return -1;
    if (need == 3 && v < 0x10000) return -1;
    if (v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return -1;
    *cp = v;
    return need + 1;
}

// --------------------------------------------------------------------- file paths
// Paths inside the app are UTF-8. The A-family Win32 APIs interpret bytes in the
// system ANSI code page, and the A-version file dialog converts the Unicode shell path
// through that same code page -- on a machine whose ACP cannot represent the characters
// they become literal '?' bytes and CreateFileA fails gle=123 (measured with a CJK
// model path from the UI dialog). So: UTF-16 for all file I/O, including directory
// enumeration (see ts_find_first: an A-family FindFirstFile on a CJK export folder
// simply finds nothing, which the validator then reports as "no .blk" -- or passes
// vacuously because the stray-file scan found no files at all).
static inline HANDLE ts_create_file(const char* path, DWORD access, DWORD share,
                                    DWORD creation, DWORD flags) {
    wchar_t wpath[1024];
    if (!ts_to_wide(path, wpath, 1024)) return INVALID_HANDLE_VALUE;
    return CreateFileW(wpath, access, share, 0, creation, flags, 0);
}

// Directory enumeration over a UTF-8 pattern ("out/skin*/*.blk"). Names come back as
// UTF-8, so they compare correctly against the names stored in a .blk.
struct TsFind {
    HANDLE h;
    wchar_t wname[300];
    char    name[900];
    u64     size;
    bool    isDir;
};

static inline bool ts_find_first(const char* patternUtf8, TsFind* f) {
    wchar_t wpat[1024];
    f->h = INVALID_HANDLE_VALUE; f->name[0] = 0; f->size = 0; f->isDir = false;
    if (!ts_to_wide(patternUtf8, wpat, 1024)) return false;
    WIN32_FIND_DATAW fd;
    f->h = FindFirstFileW(wpat, &fd);
    if (f->h == INVALID_HANDLE_VALUE) return false;
    lstrcpynW(f->wname, fd.cFileName, 300);
    ts_from_wide(f->wname, f->name, (int)sizeof(f->name));
    f->size = ((u64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    f->isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return true;
}

static inline bool ts_find_next(TsFind* f) {
    if (f->h == INVALID_HANDLE_VALUE) return false;
    WIN32_FIND_DATAW fd;
    if (!FindNextFileW(f->h, &fd)) return false;
    lstrcpynW(f->wname, fd.cFileName, 300);
    ts_from_wide(f->wname, f->name, (int)sizeof(f->name));
    f->size = ((u64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    f->isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return true;
}

static inline void ts_find_close(TsFind* f) {
    if (f->h != INVALID_HANDLE_VALUE) { FindClose(f->h); f->h = INVALID_HANDLE_VALUE; }
}

// --------------------------------------------------------------------- file read
// Reads a whole file into an arena. Returns 0 and logs on failure.
static inline void* ts_read_file(Arena* a, const char* path, size_t* outSize) {
    HANDLE h = ts_create_file(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL);
    if (h == INVALID_HANDLE_VALUE) { ts_log(TS_LOG_ERROR, "open '%s' (gle=%lu)", path, GetLastError()); return 0; }
    LARGE_INTEGER li;
    if (!GetFileSizeEx(h, &li) || li.QuadPart <= 0) { CloseHandle(h); ts_log(TS_LOG_ERROR, "size '%s'", path); return 0; }
    size_t sz = (size_t)li.QuadPart;
    void* buf = arena_push(a, sz, 16);
    if (!buf) { CloseHandle(h); return 0; }
    size_t done = 0;
    while (done < sz) {
        DWORD got = 0;
        if (!ReadFile(h, (u8*)buf + done, (DWORD)(sz - done > 16u << 20 ? 16u << 20 : sz - done), &got, 0) || !got) {
            CloseHandle(h); ts_log(TS_LOG_ERROR, "read '%s'", path); return 0;
        }
        done += got;
    }
    CloseHandle(h);
    if (outSize) *outSize = sz;
    return buf;
}

// fopen() takes ACP bytes; the app's paths are UTF-8. _wfopen + explicit conversion
// keeps CJK export/sidecar paths working (same reason ts_create_file exists).
static inline FILE* ts_fopen(const char* path, const char* mode) {
    wchar_t wp[1024], wm[24];
    if (!ts_to_wide(path, wp, 1024)) return 0;
    MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, 24);
    return _wfopen(wp, wm);
}

// Creates the directory AND every missing parent (CreateDirectoryW does neither on
// its own; _mkdir made only one level, which broke nested export paths -- bug #4).
// Path is UTF-8 (see ts_create_file).
static inline void ts_mkdir_p(const char* path) {
    wchar_t wpath[1024];
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char* p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            *p = 0;
            if (ts_to_wide(tmp, wpath, 1024)) CreateDirectoryW(wpath, 0);
            *p = '/';
        }
    }
    if (ts_to_wide(tmp, wpath, 1024)) CreateDirectoryW(wpath, 0);
}

static inline bool ts_write_file(const char* path, const void* data, size_t size) {
    HANDLE h = ts_create_file(path, GENERIC_WRITE, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL);
    if (h == INVALID_HANDLE_VALUE) { ts_log(TS_LOG_ERROR, "create '%s' (gle=%lu)", path, GetLastError()); return false; }
    size_t done = 0;
    bool ok = true;
    while (done < size) {
        DWORD wrote = 0;
        if (!WriteFile(h, (const u8*)data + done, (DWORD)(size - done), &wrote, 0) || !wrote) { ok = false; break; }
        done += wrote;
    }
    CloseHandle(h);
    if (!ok) ts_log(TS_LOG_ERROR, "write '%s'", path);
    return ok;
}

// ----------------------------------------------------------------------- math

struct Vec2 { f32 x, y; };
struct Vec3 { f32 x, y, z; };
struct Vec4 { f32 x, y, z, w; };

static inline Vec3 v3(f32 x, f32 y, f32 z) { Vec3 v; v.x = x; v.y = y; v.z = z; return v; }
static inline Vec3 v3sub(Vec3 a, Vec3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline Vec3 v3cross(Vec3 a, Vec3 b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static inline f32  v3dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline f32  v3len(Vec3 a) { return sqrtf(v3dot(a, a)); }

// ------------------------------------------------------------------- misc helpers

// Templated, NOT u32-only. The old u32-only pair silently truncated every float call
// site: `ts_max(radius * 0.33f, 1e-5f)` became ts_max(0u, 0u) = 0, so the stroke's
// interpolation step was always zero and painter_stroke_move stamped exactly once per
// move -- the real root cause of the "brush strokes are broken into dashes" report.
// Integers still deduce fine (two's-complement sites like ts_max(x0, 0) keep working);
// a f32-vs-double literal collision now fails loudly at the call instead of truncating.
template<typename T> static inline T ts_min(T a, T b) { return a < b ? a : b; }
template<typename T> static inline T ts_max(T a, T b) { return a > b ? a : b; }
static inline f32 ts_clampf(f32 v, f32 lo, f32 hi) { return v < lo ? lo : (v > hi ? hi : v); }

// 64-bit FNV-1a: used for texture-name hashing and for the "did this template
// change since I last saw it" fingerprints the plan requires in project files.
static inline u64 ts_hash64(const void* data, size_t n, u64 seed = 1469598103934665603ull) {
    const u8* p = (const u8*)data;
    u64 h = seed;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

#endif // TS_CORE_H
