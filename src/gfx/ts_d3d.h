// Minimal D3D11 layer for ThunderSkin.
//
// Deliberately narrow: this exists to (a) run the M0 spikes with no window at
// all and (b) grow into the M1 renderer. No abstraction over backend choice --
// the machine has no hardware OpenGL (verified: empty OpenGLDrivers key, no ICD
// dll), so D3D11 is the only sane target and we speak to it directly.
//
// COM calls use the C++ member syntax; MinGW's headers provide working inline
// wrappers. Shaders are compiled at runtime from HLSL source strings via
// d3dcompiler_47.dll, so there is no build-time shader toolchain.
#ifndef TS_D3D_H
#define TS_D3D_H

#include "../core/ts_core.h"

#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_2.h>   // IDXGISwapChain1 (flip-model swapchain)
#include <dxgi1_3.h>   // CreateDXGIFactory2
#include <d3dcompiler.h>

#if defined(_MSC_VER)
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#endif
// MinGW: linked explicitly in build.sh (-ld3d11 -ldxgi -ld3dcompiler).

struct Shader {
    ID3D11VertexShader* vs;
    ID3D11PixelShader*  ps;
    ID3D11InputLayout*  layout;
};

struct Buffer {
    ID3D11Buffer* buf;
    u32 stride;
    u32 count;
};

struct Texture {
    ID3D11Texture2D*     tex;
    ID3D11ShaderResourceView* srv;
    ID3D11RenderTargetView*   rtv;
    ID3D11UnorderedAccessView* uav;
    u32 w, h;
    bool srgb;
};

struct DepthTarget {
    ID3D11Texture2D*         tex;
    ID3D11DepthStencilView*  dsv;
    u32 w, h;
};

struct CBuf { ID3D11Buffer* buf; };

// Everything a single paint / ownership / blit draw needs. Explicit states rather
// than presets, because the two-pass paint design differs from the beauty pass in
// rasterizer AND depth state simultaneously -- hiding that behind booleans is how
// "someone turned culling back on" bugs happen.
struct PassState {
    ID3D11RasterizerState*    rs;
    ID3D11BlendState*         bs;
    ID3D11DepthStencilState*  ds;
    CBuf*                     vsConst;   // bound at VS b0
    CBuf*                     psConst;   // bound at PS b0
    CBuf*                     psConst1;  // bound at PS b1 (per-pass parameters)
    ID3D11ShaderResourceView* srv;       // bound at t0
    ID3D11SamplerState*       samp;      // bound at s0
};

// Flip-model swapchain over a HWND. Flip model (not bitblt) because it is what
// DXGI 1.2+ recommends and it composites correctly with a Per-Monitor DPI window.
struct SwapChain {
    IDXGISwapChain1*       sc;
    ID3D11RenderTargetView* rtv;
    u32 w, h;
};

struct Gfx {
    ID3D11Device*           dev;
    ID3D11DeviceContext*    ctx;
    ID3D11BlendState*       blendNoWrite;   // colorWrite off, for the ownership pass
    ID3D11BlendState*       blendNormal;
    ID3D11BlendState*       blendAlpha;     // standard src-over alpha, for the UI layer
    ID3D11RasterizerState*  rsCull;         // back-face culled
    ID3D11RasterizerState*  rsNoCull;       // REQUIRED for the paint pass (see notes)
    ID3D11RasterizerState*  rsNoCullNoClip; // diagnostic: DepthClipEnable off
    ID3D11RasterizerState*  rsNoCullScissor;// UI: no cull + scissor test enabled
    ID3D11DepthStencilState* dsWrite;       // depth write on, test off
    ID3D11DepthStencilState* dsTestLessEq;  // depth test LEQUAL, write on
    ID3D11DepthStencilState* dsTestLess;    // nearest-to-camera wins (ownership pass)
    ID3D11DepthStencilState* dsTestGreater; // farthest wins (used to measure UV ambiguity)
    ID3D11DepthStencilState* dsTestLessNoWrite; // translucent parts: occlusion-tested, no depth write
    ID3D11DepthStencilState* dsNone;
    ID3D11SamplerState*     samplerPoint;
    ID3D11SamplerState*     samplerLinear;
    D3D_FEATURE_LEVEL       fl;
    char                    adapterName[128];
    u64                     vramBytes;
    bool                    debugLayer;
};

// Creates a hardware device. `wantDebug` turns on the D3D debug layer (slower, but
// it is the only way to see GPU-side errors, which is what we need during M0).
//
// `adapterIdx` = -1 picks automatically. "Automatic" matters on this machine: passing
// NULL to D3D11CreateDevice landed us on the AMD iGPU, not either RTX. For a tool that
// holds 4096^2 layer chains that is a real throughput loss, so the default is
// "adapter with the most dedicated video memory", and callers can override.
bool gfx_create(Gfx* g, bool wantDebug, i32 adapterIdx = -1);
void gfx_destroy(Gfx* g);

bool swapchain_create(Gfx* g, SwapChain* sc, HWND hwnd, u32 w, u32 h);
bool swapchain_resize(Gfx* g, SwapChain* sc, u32 w, u32 h);
void swapchain_present(Gfx* g, SwapChain* sc, bool vsync);
void swapchain_destroy(Gfx* g, SwapChain* sc);

// --- resources ---------------------------------------------------------------
bool tex_create_rgba8(Gfx* g, Texture* t, u32 w, u32 h, bool asSRGB, bool asRTV, bool asUAV, const u8* src, u32 srcRowPitch);
// Single-channel coverage texture, used for the nuklear font atlas. Baking CJK as
// ALPHA8/R8 keeps the atlas at 1 byte per texel: the full ideograph block measures
// 1024x8192, which is 8.4 MB as R8 instead of 33.5 MB as RGBA8. The UI shader samples
// .r as coverage for this texture only (see ts_nk_d3d11.cpp).
bool tex_create_r8(Gfx* g, Texture* t, u32 w, u32 h, const u8* src, u32 srcRowPitch);
// RGBA8 with a FULL mip chain (GENERATE_MIPS + GenerateMips). Decal tips get sampled at
// footprints far smaller than their native size; a single-level texture minifies with
// bare bilinear and aliases into mush -- the "image decals look blurry" report.
// samplerLinear is already MIN_MAG_MIP_LINEAR, so it picks the right level for free.
bool tex_create_rgba8_mipped(Gfx* g, Texture* t, u32 w, u32 h, const u8* src, u32 srcRowPitch);
// Mip chain built ON THE CPU with an alpha-weighted box filter. D3D's GenerateMips was
// measured to produce alpha=1 coarse mips for these tip textures (a circle tip sampled
// alpha 1 everywhere through auto-LOD), so anything minified through the chain came out
// a filled/stretched square. Decal tips and imported images use this; plain layer
// textures stay mip-less.
bool tex_create_rgba8_mipped_cpu(Gfx* g, Texture* t, u32 w, u32 h, const u8* src, u32 srcRowPitch);
// Explicit-format variant: needed for the offscreen capture target and for any
// non-UNORM paint target we add later. `fmt` must not be a _SRGB variant for paint
// targets (spike2 measured a 73-level colour shift from the implicit conversion).
bool tex_create_fmt(Gfx* g, Texture* t, u32 w, u32 h, DXGI_FORMAT fmt, bool asRTV, bool asUAV);
void tex_destroy(Gfx* g, Texture* t);
bool depth_create(Gfx* g, DepthTarget* d, u32 w, u32 h);
void depth_destroy(Gfx* g, DepthTarget* d);

Buffer buf_create(Gfx* g, const void* data, u32 byteLen, u32 stride, u32 count, bool isIndex, bool dynamic = false);
void   buf_destroy(Gfx* g, Buffer* b);

CBuf cbuf_create(Gfx* g, const void* data, u32 bytes);
CBuf cbuf_create_immutable(Gfx* g, const void* data, u32 bytes);
void cbuf_destroy(Gfx* g, CBuf* c);
void cbuf_update(Gfx* g, CBuf* c, const void* data, u32 bytes);

Shader shader_compile(Gfx* g, const char* hlsl, const char* vsEntry, const char* psEntry,
                      const D3D11_INPUT_ELEMENT_DESC* layout, u32 layoutCount);
void   shader_destroy(Gfx* g, Shader* s);

// --- drawing -----------------------------------------------------------------
// `depthClear` matters for ownership measurement: a nearest-wins pass clears to 1.0,
// a farthest-wins pass must clear to 0.0 or the GREATER test never passes and the
// "back owner" map comes back empty (that bug made spike4 report 0% ambiguity).
void gfx_begin(Gfx* g, Texture* rt, DepthTarget* ds, f32 r, f32 b0, f32 bl, f32 al, f32 depthClear = 1.0f);
void gfx_end(Gfx* g);                     // flushes bound RTs back to readable state
void gfx_draw_triangles(Gfx* g, const Buffer* vb, const Buffer* ib, const Shader* sh,
                        bool cull, bool depthWriteOnly, bool useDepth);

// General indexed draw with explicit state. Draws ib->count when an index buffer is given.
void gfx_draw(Gfx* g, const Shader* sh, const Buffer* vb, const Buffer* ib, const PassState* st);

// Read back an RGBA8 texture into `dst` (must be w*h*4 bytes). Returns row pitch.
bool tex_readback_rgba8(Gfx* g, Texture* t, u8* dst);
// Rectangular read-modify-write helpers for the CPU decal rasteriser.
bool tex_readback_rect_rgba8(Gfx* g, Texture* t, i32 x, i32 y, u32 w, u32 h, u8* dst);
void tex_upload_rect_rgba8(Gfx* g, Texture* t, i32 x, i32 y, u32 w, u32 h, const u8* src);

// Counts non-zero texels; also reports how many texels have any channel != 0.
u64 tex_count_covered(const u8* pixels, u32 w, u32 h, u32 rowPitch);

void gfx_report(Gfx* g);

#endif // TS_D3D_H
