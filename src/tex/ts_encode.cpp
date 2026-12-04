#include "ts_encode.h"
#include "../../vendor/rgbcx.h"
#include <math.h>

// ------------------------------------------------------------- sRGB transfer

static f32 g_srgbToLinear[256];
static u8  g_linearToSrgb[4097];   // quantized linear (12-bit) -> sRGB byte
static bool g_tablesReady = false;

static void build_tables() {
    if (g_tablesReady) return;
    for (int i = 0; i < 256; i++) {
        f32 c = (f32)i / 255.0f;
        g_srgbToLinear[i] = c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
    }
    for (int i = 0; i <= 4096; i++) {
        f32 v = (f32)i / 4096.0f;
        f32 s = v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
        g_linearToSrgb[i] = (u8)(ts_clampf(s, 0, 1) * 255.0f + 0.5f);
    }
    g_tablesReady = true;
}

static inline u8 encode_channel(f32 linear) {
    int q = (int)(linear * 4096.0f + 0.5f);
    if (q < 0) q = 0;
    if (q > 4096) q = 4096;
    return g_linearToSrgb[q];
}

void mip_box_filter(const u8* src, u32 sw, u32 sh, u8* dst, u32 dw, u32 dh, bool srgbFilter) {
    build_tables();
    for (u32 y = 0; y < dh; y++) {
        for (u32 x = 0; x < dw; x++) {
            // RGB is averaged in linear light when srgbFilter is on; alpha is always
            // averaged as plain bytes because in WT it is the camouflage mask (data,
            // not colour) and must not be gamma-twisted.
            f64 lin[3] = { 0, 0, 0 };
            u32 accA = 0;
            u32 n = 0;
            for (int j = 0; j < 2; j++) {
                u32 sy = ts_min(y * 2 + j, sh - 1);
                for (int i = 0; i < 2; i++) {
                    u32 sx = ts_min(x * 2 + i, sw - 1);
                    const u8* p = src + ((size_t)sy * sw + sx) * 4;
                    for (int c = 0; c < 3; c++) lin[c] += srgbFilter ? (f64)g_srgbToLinear[p[c]] : (f64)p[c] / 255.0;
                    accA += p[3];
                    n++;
                }
            }
            u8* d = dst + ((size_t)y * dw + x) * 4;
            for (int c = 0; c < 3; c++) {
                f32 v = (f32)(lin[c] / n);
                d[c] = srgbFilter ? encode_channel(v) : (u8)(v * 255.0f + 0.5f);
            }
            d[3] = (u8)((f32)accA / (f32)n + 0.5f);
        }
    }
}

// ------------------------------------------------------------- BCn encode

static u32 block_bytes(TsBcnFormat f) { return (f == TS_BC1 || f == TS_BC4) ? 8 : 16; }
static u32 mip_dim(u32 d, u32 i) { u32 v = d >> i; return v ? v : 1; }
static u32 blocks_per_dim(u32 d, u32 i) { return (mip_dim(d, i) + 3) / 4; }

static u32 chain_bytes(u32 w, u32 h, u32 mips, TsBcnFormat f) {
    u32 total = 0, bb = block_bytes(f);
    for (u32 i = 0; i < mips; i++) total += blocks_per_dim(w, i) * blocks_per_dim(h, i) * bb;
    return total;
}

// Encode one 4x4 block, clamping reads at the borders so edge blocks get real
// neighbouring texels instead of garbage.
static void gather_block(const u8* rgba, u32 w, u32 h, u32 bx, u32 by, u8 out[16 * 4]) {
    for (int y = 0; y < 4; y++) {
        u32 sy = ts_min(by * 4 + y, h - 1);
        for (int x = 0; x < 4; x++) {
            u32 sx = ts_min(bx * 4 + x, w - 1);
            memcpy(out + (y * 4 + x) * 4, rgba + ((size_t)sy * w + sx) * 4, 4);
        }
    }
}

u32 bcn_encode_rgba8(Arena* scratch, const u8* rgba, u32 w, u32 h, TsBcnFormat fmt, u32 mips,
                     u8** outBlocks, u32* outMipCount, bool srgbFilter) {
    build_tables();
    rgbcx::init(rgbcx::bc1_approx_mode::cBC1Ideal);   // matches the D3D10 BC1 spec

    if (!mips) { u32 m = 0; while ((1u << m) < ts_max(w, h)) m++; mips = m + 1; }

    u32 total = chain_bytes(w, h, mips, fmt);
    u8* out = (u8*)arena_push(scratch, total, 16);
    if (!out) { ts_log(TS_LOG_ERROR, "bcn_encode: no room for %u bytes", total); return 0; }

    // ping-pong RGBA staging for the mip chain (largest mip is the source itself)
    size_t stageBytes = (size_t)w * h * 4;
    u8* cur = (u8*)arena_push(scratch, stageBytes, 16);
    u8* nxt = (u8*)arena_push(scratch, stageBytes, 16);
    if (!cur || !nxt) return 0;
    memcpy(cur, rgba, (size_t)w * h * 4);

    u32 dst = 0;
    u8 blk[16 * 4];
    u32 bb = block_bytes(fmt);

    for (u32 m = 0; m < mips; m++) {
        u32 mw = mip_dim(w, m), mh = mip_dim(h, m);
        u32 bw = blocks_per_dim(w, m), bh = blocks_per_dim(h, m);
        for (u32 by = 0; by < bh; by++) {
            for (u32 bx = 0; bx < bw; bx++) {
                gather_block(cur, mw, mh, bx, by, blk);
                u8* o = out + dst;
                switch (fmt) {
                    // level 6, allow_3color=false: stay in 4-color mode so every block
                    // keeps the full 0-255 range (DXT1's 3-color mode also gives a
                    // 1-bit alpha, which we never want -- masks need DXT5).
                    case TS_BC1: rgbcx::encode_bc1(6, o, blk, false, false); break;
                    case TS_BC3: rgbcx::encode_bc3(o, blk); break;
                    case TS_BC4: rgbcx::encode_bc4(o, blk, 4); break;
                    case TS_BC5: rgbcx::encode_bc5(o, blk, 0, 1, 4); break;
                }
                dst += bb;
            }
        }
        if (m + 1 < mips) {
            u32 nw = mip_dim(w, m + 1), nh = mip_dim(h, m + 1);
            mip_box_filter(cur, mw, mh, nxt, nw, nh, srgbFilter);
            u8* t = cur; cur = nxt; nxt = t;
        }
    }
    *outBlocks = out;
    *outMipCount = mips;
    return total;
}

// ------------------------------------------------------------------ DDS writer

#pragma pack(push, 1)
struct DDSPixelFormat { u32 size; u32 flags; char fourCC[4]; u32 bitCount; u32 rMask, gMask, bMask, aMask; };
struct DDSHeader {
    u32 size, flags, height, width, pitchOrLinearSize, depth, mipMapCount;
    u32 reserved1[11];
    DDSPixelFormat pf;
    u32 caps, caps2, caps3, caps4, reserved2;
};
#pragma pack(pop)

#define DDS_F_CAPS 0x1u
#define DDS_F_HEIGHT 0x2u
#define DDS_F_WIDTH 0x4u
#define DDS_F_PITCH 0x8u
#define DDS_F_PF 0x1000u
#define DDS_F_MIPCOUNT 0x20000u
#define DDS_F_LINEARSIZE 0x80000u
#define DDS_PF_FOURCC 0x4u
#define DDS_PF_RGB 0x40u
#define DDS_PF_ALPHA 0x2u
#define DDS_PF_LUMA 0x2000u
#define DDS_CAPS_TEXTURE 0x1000u
#define DDS_CAPS_COMPLEX 0x8u
#define DDS_CAPS_MIPMAP 0x400000u

static bool dds_write_header(FILE* f, u32 w, u32 h, u32 mips, bool bcn, TsBcnFormat fmt, u32 linearSize) {
    if (fwrite("DDS ", 1, 4, f) != 4) return false;
    DDSHeader hd;
    ZeroMemory(&hd, sizeof(hd));
    hd.size = sizeof(DDSHeader);
    hd.flags = DDS_F_CAPS | DDS_F_HEIGHT | DDS_F_WIDTH | DDS_F_PF | (mips > 1 ? DDS_F_MIPCOUNT : 0);
    hd.height = h; hd.width = w;
    hd.mipMapCount = mips;
    if (bcn) {
        hd.flags |= DDS_F_LINEARSIZE;
        hd.pitchOrLinearSize = linearSize;
        hd.pf.size = sizeof(DDSPixelFormat);
        hd.pf.flags = DDS_PF_FOURCC;
        const char* cc = fmt == TS_BC1 ? "DXT1" : fmt == TS_BC3 ? "DXT5" : fmt == TS_BC4 ? "ATI1" : "ATI2";
        memcpy(hd.pf.fourCC, cc, 4);
    } else {
        hd.flags |= DDS_F_PITCH;
        hd.pitchOrLinearSize = w * 4;
        hd.pf.size = sizeof(DDSPixelFormat);
        hd.pf.flags = DDS_PF_RGB | DDS_PF_ALPHA;
        hd.pf.bitCount = 32;
        hd.pf.rMask = 0x000000ff; hd.pf.gMask = 0x0000ff00;
        hd.pf.bMask = 0x00ff0000; hd.pf.aMask = 0xff000000;
    }
    hd.caps = DDS_CAPS_TEXTURE | (mips > 1 ? (DDS_CAPS_COMPLEX | DDS_CAPS_MIPMAP) : 0);
    return fwrite(&hd, sizeof(hd), 1, f) == 1;
}

bool dds_write_bcn(const char* path, const u8* data, u32 dataSize, u32 w, u32 h, u32 mips, TsBcnFormat fmt) {
    FILE* f = ts_fopen(path, "wb");
    if (!f) { ts_log(TS_LOG_ERROR, "cannot create %s", path); return false; }
    bool ok = dds_write_header(f, w, h, mips, true, fmt, dataSize);
    if (ok) ok = fwrite(data, dataSize, 1, f) == 1;
    fclose(f);
    if (!ok) ts_log(TS_LOG_ERROR, "writing %s", path);
    return ok;
}

bool dds_write_rgba8(const char* path, const u8* rgba, u32 w, u32 h, u32 mips, bool srgbFilter) {
    build_tables();
    if (!mips) { u32 m = 0; while ((1u << m) < ts_max(w, h)) m++; mips = m + 1; }
    FILE* f = ts_fopen(path, "wb");
    if (!f) { ts_log(TS_LOG_ERROR, "cannot create %s", path); return false; }
    if (!dds_write_header(f, w, h, mips, false, TS_BC1, 0)) { fclose(f); return false; }

    size_t big = (size_t)w * h * 4;
    u8* cur = (u8*)malloc(big);
    u8* nxt = (u8*)malloc(big);
    memcpy(cur, rgba, big);
    bool ok = true;
    for (u32 m = 0; m < mips && ok; m++) {
        u32 mw = mip_dim(w, m), mh = mip_dim(h, m);
        ok = fwrite(cur, (size_t)mw * mh * 4, 1, f) == 1;
        if (m + 1 < mips) {
            u32 nw = mip_dim(w, m + 1), nh = mip_dim(h, m + 1);
            mip_box_filter(cur, mw, mh, nxt, nw, nh, srgbFilter);
            u8* t = cur; cur = nxt; nxt = t;
        }
    }
    free(cur); free(nxt);
    fclose(f);
    if (!ok) ts_log(TS_LOG_ERROR, "writing %s", path);
    return ok;
}

// ------------------------------------------------------------------ TGA writer

bool tga_write_rgba8(const char* path, const u8* rgba, u32 w, u32 h, bool topDown) {
    FILE* f = ts_fopen(path, "wb");
    if (!f) { ts_log(TS_LOG_ERROR, "cannot create %s", path); return false; }
    u8 hdr[18];
    ZeroMemory(hdr, sizeof(hdr));
    hdr[2] = 2;                       // uncompressed true-color
    hdr[12] = (u8)(w & 0xff); hdr[13] = (u8)(w >> 8);
    hdr[14] = (u8)(h & 0xff); hdr[15] = (u8)(h >> 8);
    hdr[16] = 32;                     // bits per pixel
    hdr[17] = topDown ? 0x20 : 0x00;  // image descriptor: origin bit + 0 alpha bits
    if (fwrite(hdr, sizeof(hdr), 1, f) != 1) { fclose(f); return false; }
    u8 px[4];
    for (u32 y = 0; y < h; y++) {
        u32 row = topDown ? y : (h - 1 - y);
        for (u32 x = 0; x < w; x++) {
            const u8* s = rgba + ((size_t)row * w + x) * 4;
            px[0] = s[2]; px[1] = s[1]; px[2] = s[0]; px[3] = s[3];   // BGRA
            if (fwrite(px, 4, 1, f) != 1) { fclose(f); return false; }
        }
    }
    fclose(f);
    return true;
}

// ----------------------------------------------------------- independent decoders

static void unpack565(u32 c, u8* r, u8* g, u8* b) {
    u32 r5 = (c >> 11) & 0x1f, g6 = (c >> 5) & 0x3f, b5 = c & 0x1f;
    *r = (u8)((r5 << 3) | (r5 >> 2));
    *g = (u8)((g6 << 2) | (g6 >> 4));
    *b = (u8)((b5 << 3) | (b5 >> 2));
}

static void bc1_colors(const u8* block, u8 cols[4][4], u32* outIdx, u32 nIdx) {
    u32 c0 = block[0] | (block[1] << 8);
    u32 c1 = block[2] | (block[3] << 8);
    unpack565(c0, &cols[0][0], &cols[0][1], &cols[0][2]);
    unpack565(c1, &cols[1][0], &cols[1][1], &cols[1][2]);
    cols[0][3] = cols[1][3] = 255;
    if (c0 > c1) {  // 4-color
        cols[2][0] = (u8)((2 * cols[0][0] + cols[1][0] + 1) / 3);
        cols[2][1] = (u8)((2 * cols[0][1] + cols[1][1] + 1) / 3);
        cols[2][2] = (u8)((2 * cols[0][2] + cols[1][2] + 1) / 3);
        cols[3][0] = (u8)((cols[0][0] + 2 * cols[1][0] + 1) / 3);
        cols[3][1] = (u8)((cols[0][1] + 2 * cols[1][1] + 1) / 3);
        cols[3][2] = (u8)((cols[0][2] + 2 * cols[1][2] + 1) / 3);
        cols[2][3] = cols[3][3] = 255;
    } else {        // 3-color + transparent
        cols[2][0] = (u8)((cols[0][0] + cols[1][0]) / 2);
        cols[2][1] = (u8)((cols[0][1] + cols[1][1]) / 2);
        cols[2][2] = (u8)((cols[0][2] + cols[1][2]) / 2);
        cols[2][3] = 255;
        cols[3][0] = cols[3][1] = cols[3][2] = 0;
        cols[3][3] = 0;
    }
    for (u32 i = 0; i < nIdx; i++) outIdx[i] = (block[4 + i / 4] >> (2 * (i % 4))) & 3;
}

void bc1_decode_block(const u8* block, u8 outRGBA[16 * 4]) {
    u8 cols[4][4]; u32 idx[16];
    bc1_colors(block, cols, idx, 16);
    for (int i = 0; i < 16; i++) memcpy(outRGBA + i * 4, cols[idx[i]], 4);
}

void bc3_decode_block(const u8* block, u8 outRGBA[16 * 4]) {
    // alpha sub-block: two 8-bit endpoints, then 16 x 3-bit indices (LSB first, row-major)
    u8 a[8];
    a[0] = block[0]; a[1] = block[1];
    if (a[0] > a[1]) {
        a[2] = (u8)((6 * a[0] + 1 * a[1] + 3) / 7);
        a[3] = (u8)((5 * a[0] + 2 * a[1] + 3) / 7);
        a[4] = (u8)((4 * a[0] + 3 * a[1] + 3) / 7);
        a[5] = (u8)((3 * a[0] + 4 * a[1] + 3) / 7);
        a[6] = (u8)((2 * a[0] + 5 * a[1] + 3) / 7);
        a[7] = (u8)((1 * a[0] + 6 * a[1] + 3) / 7);
    } else {
        a[2] = (u8)((4 * a[0] + 1 * a[1] + 2) / 5);
        a[3] = (u8)((3 * a[0] + 2 * a[1] + 2) / 5);
        a[4] = (u8)((2 * a[0] + 3 * a[1] + 2) / 5);
        a[5] = (u8)((1 * a[0] + 4 * a[1] + 2) / 5);
        a[6] = 0; a[7] = 255;
    }
    u32 aidx[16];
    for (int i = 0; i < 16; i++) {
        int bit = i * 3;                       // 3 bits per texel, packed from byte 2
        int byte = 2 + bit / 8;
        int shift = bit % 8;
        u32 v = (u32)block[byte] >> shift;
        if (shift > 5) v |= (u32)block[byte + 1] << (8 - shift);
        aidx[i] = v & 7;
    }
    u8 cols[4][4]; u32 idx[16];
    bc1_colors(block + 8, cols, idx, 16);
    for (int i = 0; i < 16; i++) {
        memcpy(outRGBA + i * 4, cols[idx[i]], 3);
        outRGBA[i * 4 + 3] = a[aidx[i]];
    }
}

// ------------------------------------------------------------------- metrics

DiffStats rgba_diff(const u8* a, const u8* b, u32 count) {
    DiffStats s;
    ZeroMemory(&s, sizeof(s));
    f64 se = 0;
    for (u32 i = 0; i < count; i++) {
        const u8* pa = a + (size_t)i * 4;
        const u8* pb = b + (size_t)i * 4;
        bool exact = true;
        for (int c = 0; c < 4; c++) {
            i32 d = (i32)pa[c] - (i32)pb[c];
            if (d) exact = false;
            u32 ad = (u32)(d < 0 ? -d : d);
            if (ad > s.maxAbs) s.maxAbs = ad;
            s.meanAbs += ad;
            se += (f64)d * d;
        }
        if (exact) s.exactPixels++;
        s.totalPixels++;
    }
    s.meanAbs /= (f64)count * 4.0;
    f64 mse = se / ((f64)count * 4.0);
    s.psnr = mse > 0 ? 10.0 * log10(255.0 * 255.0 / mse) : 1e9;
    return s;
}
