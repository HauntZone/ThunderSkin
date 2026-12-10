// M0 spike 3 -- can we actually produce the files War Thunder wants?
//
// Verifies, with no GPU involved:
//   1. rgbcx.h compiles clean under -fno-exceptions -fno-rtti and encodes BC3
//   2. a full mip chain can be built and lands in a DX9 FOURCC DDS with exact sizing
//   3. decoding that DDS with our own independent block decoder reproduces the source
//      within a sane PSNR (this is the only real check that the bit layout is right --
//      a wrong fourcc/stride would still "write a file" but decode to garbage)
//   4. the TGA writer emits a spec-conformant 32bpp file
//   5. sRGB-aware mip filtering vs naive box filtering, measured
//
// Run: build/spike3.exe [jpg] [fmt: bc1|bc3]

#include "../src/core/ts_core.h"
#include "../src/tex/ts_encode.h"
#include "../vendor/stb_image.h"   // implementation lives in src/tex/ts_stb.cpp

int main(int argc, char** argv) {
    const char* srcPath = (argc > 1) ? argv[1] : "samples/textures/object_122tm_body_c_ussr_camo_green.jpg";
    TsBcnFormat fmt = (argc > 2 && strcmp(argv[2], "bc1") == 0) ? TS_BC1 : TS_BC3;

    int w = 0, h = 0, ch = 0;
    stbi_uc* px = stbi_load(srcPath, &w, &h, &ch, 4);
    if (!px) { ts_log(TS_LOG_ERROR, "stbi_load failed on %s", srcPath); return 2; }
    ts_log(TS_LOG_INFO, "source %s = %dx%d (channels %d)", srcPath, w, h, ch);

    Arena ar; arena_init(&ar, 512u << 20);
    u8* blocks = 0; u32 mips = 0;
    u32 bytes = bcn_encode_rgba8(&ar, px, (u32)w, (u32)h, fmt, 0, &blocks, &mips, true);
    if (!bytes) return 2;
    ts_log(TS_LOG_INFO, "encoded: %u mips, %u bytes (%.2f bpp)", mips, bytes, 8.0 * bytes / ((double)w * h));

    const char* outDds = "build/spike3_out.dds";
    if (!dds_write_bcn(outDds, blocks, bytes, (u32)w, (u32)h, mips, fmt)) return 2;

    // File must be exactly 128-byte header + payload.
    size_t fsz = 0;
    void* whole = ts_read_file(&ar, outDds, &fsz);
    bool sizeOk = whole && fsz == 128u + bytes;
    bool magicOk = whole && memcmp(whole, "DDS ", 4) == 0;
    const u8* body = (const u8*)whole;
    u32 hdrMips = *(const u32*)(body + 28);
    u32 hdrW = *(const u32*)(body + 16), hdrH = *(const u32*)(body + 12);
    char fourcc[5] = { 0 };
    memcpy(fourcc, body + 84, 4);
    ts_log(TS_LOG_INFO, "dds: %zu bytes, magic=%d %ux%u mips=%u fourcc=%.4s",
           fsz, magicOk, hdrW, hdrH, hdrMips, fourcc);

    // Decode mip0 back with our own decoder and diff.
    u32 bw = (u32)w / 4, bh = (u32)h / 4;
    u32 bb = fmt == TS_BC1 ? 8 : 16;
    u8* dec = (u8*)arena_push(&ar, (size_t)w * h * 4, 16);
    const u8* bp = body + 128;
    u8 blk[64];
    for (u32 by = 0; by < bh; by++) {
        for (u32 bx = 0; bx < bw; bx++) {
            memcpy(blk, bp + ((size_t)by * bw + bx) * bb, bb);
            u8 out[64];
            if (fmt == TS_BC1) bc1_decode_block(blk, out);
            else bc3_decode_block(blk, out);
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 4; x++)
                    memcpy(dec + (((size_t)(by * 4 + y) * w) + bx * 4 + x) * 4, out + (y * 4 + x) * 4, 4);
        }
    }
    DiffStats d = rgba_diff(px, dec, (u32)w * h);
    printf("\n=== spike3: BCn round-trip on %s (%s) ===\n", srcPath, fmt == TS_BC1 ? "BC1/DXT1" : "BC3/DXT5");
    printf("  PSNR                    : %.2f dB\n", d.psnr);
    printf("  max channel error       : %u\n", d.maxAbs);
    printf("  mean abs error          : %.3f\n", d.meanAbs);
    printf("  byte-exact pixels       : %.2f%%\n", 100.0 * d.exactPixels / d.totalPixels);
    printf("  header size/magic       : [%s] [%s]\n", sizeOk ? "PASS" : "FAIL", magicOk ? "PASS" : "FAIL");

    // Mip filtering comparison on mip2, sRGB-aware vs naive.
    u8* mSrgb = (u8*)arena_push(&ar, (size_t)w * h * 4, 16);
    u8* mNaive = (u8*)arena_push(&ar, (size_t)w * h * 4, 16);
    u8* tmp = (u8*)arena_push(&ar, (size_t)w * h * 4, 16);
    u32 hw = (u32)w / 2, hh = (u32)h / 2;
    mip_box_filter(px, (u32)w, (u32)h, tmp, hw, hh, true);
    mip_box_filter(tmp, hw, hh, mSrgb, hw / 2, hh / 2, true);
    mip_box_filter(px, (u32)w, (u32)h, tmp, hw, hh, false);
    mip_box_filter(tmp, hw, hh, mNaive, hw / 2, hh / 2, false);
    DiffStats mf = rgba_diff(mSrgb, mNaive, (w / 4) * (h / 4));
    printf("  mip2 sRGB vs naive filter: max %u, mean %.3f (0 means the flag is inert)\n", mf.maxAbs, mf.meanAbs);

    // TGA sanity
    const char* outTga = "build/spike3_out.tga";
    bool tgaOk = tga_write_rgba8(outTga, px, (u32)w, (u32)h, true);
    size_t tgaSize = 0;
    void* tga = tgaOk ? ts_read_file(&ar, outTga, &tgaSize) : 0;
    bool tgaSizeOk = tga && tgaSize == 18u + (size_t)w * h * 4;
    bool tgaHdrOk = tga && ((const u8*)tga)[2] == 2 && ((const u8*)tga)[17] == 0x20;
    printf("  tga 32bpp top-down      : [%s] size=%zu [%s] header=[%s]\n",
           tgaOk ? "written" : "FAIL", tgaSize, tgaSizeOk ? "PASS" : "FAIL", tgaHdrOk ? "PASS" : "FAIL");

    int fail = 0;
    if (!sizeOk || !magicOk) fail = 1;
    if (d.psnr < (fmt == TS_BC1 ? 25.0 : 28.0)) { printf("\n  [FAIL] PSNR below expectation -- bit layout suspect\n"); fail = 1; }
    else printf("\n  [PASS] round-trip PSNR above threshold\n");
    if (!tgaSizeOk || !tgaHdrOk) fail = 1;

    stbi_image_free(px);
    arena_free(&ar);
    return fail;
}
