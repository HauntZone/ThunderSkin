// Texture output for War Thunder UserSkins: BCn encode + mip chain + DDS/TGA writers,
// plus an independent BC1/BC3 decoder used only to verify our own encoder.
//
// Why hand-rolled instead of "export PNG and let the user convert": the official
// format page lists only .dds and .tga for UserSkins; PNG is never mentioned. And a
// BC7 export is reported broken in-game by an existing community tool, so DXT5/BC3 is
// the default here.
//
// Mip filtering is sRGB-aware for RGB and linear for alpha. Alpha matters specially:
// in WT an albedo's alpha channel IS the camouflage mask, so it must not be gamma
// twisted.
#ifndef TS_ENCODE_H
#define TS_ENCODE_H

#include "../core/ts_core.h"

enum TsBcnFormat { TS_BC1 = 1, TS_BC3 = 3, TS_BC4 = 4, TS_BC5 = 5 };

// Encode `w`x`h` RGBA8 pixels into a full mip chain of `fmt` blocks.
// `outBlocks` receives the concatenated chain; returns total bytes written.
// `mips` = 0 means "as many as possible" (log2(max(w,h))+1).
u32 bcn_encode_rgba8(Arena* scratch, const u8* rgba, u32 w, u32 h, TsBcnFormat fmt, u32 mips,
                     u8** outBlocks, u32* outMipCount, bool srgbFilter);

// DX9-style DDS with a FOURCC (DXT1/DXT5/ATI1/ATI2) header. `data`/`dataSize` come
// from bcn_encode_rgba8.
bool dds_write_bcn(const char* path, const u8* data, u32 dataSize, u32 w, u32 h, u32 mips, TsBcnFormat fmt);

// Uncompressed 32bpp DDS -- the fallback when a skin must survive bit-exactly
// (community guidance: 8.8.8.8 has the best fidelity, at a bandwidth cost).
bool dds_write_rgba8(const char* path, const u8* rgba, u32 w, u32 h, u32 mips, bool srgbFilter);

// TGA, 32bpp bottom-up or top-down, uncompressed. War Thunder's template dump uses
// .tga, and the game forces mipmapping on TGA, which is why DDS is preferred.
bool tga_write_rgba8(const char* path, const u8* rgba, u32 w, u32 h, bool topDown);

// --- verification only -------------------------------------------------------
// Independent BC1/BC3 block decoders (written from the DX spec, NOT reusing rgbcx),
// so a round-trip failure means something real.
void bc1_decode_block(const u8* block, u8 outRGBA[16 * 4]);
void bc3_decode_block(const u8* block, u8 outRGBA[16 * 4]);

struct DiffStats { f64 psnr; u32 maxAbs; f64 meanAbs; u64 exactPixels; u64 totalPixels; };
DiffStats rgba_diff(const u8* a, const u8* b, u32 count);

// Generate a single mip by 2x2 box filtering. srgbFilter applies the sRGB transfer
// curve to RGB before averaging (alpha is always averaged linearly).
void mip_box_filter(const u8* src, u32 sw, u32 sh, u8* dst, u32 dw, u32 dh, bool srgbFilter);

#endif // TS_ENCODE_H
