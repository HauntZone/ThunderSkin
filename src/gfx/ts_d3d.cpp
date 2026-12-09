#include "ts_d3d.h"

// --------------------------------------------------------------------- creation

static ID3D11BlendState* makeBlend(Gfx* g, bool colorWrite) {
    D3D11_BLEND_DESC d;
    ZeroMemory(&d, sizeof(d));
    d.RenderTarget[0].BlendEnable = FALSE;
    d.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    d.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    d.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
    d.RenderTarget[0].RenderTargetWriteMask =
        colorWrite ? (D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
                      D3D11_COLOR_WRITE_ENABLE_BLUE | D3D11_COLOR_WRITE_ENABLE_ALPHA)
                   : 0;
    ID3D11BlendState* bs = 0;
    g->dev->CreateBlendState(&d, &bs);
    return bs;
}

static ID3D11BlendState* makeBlendAlpha(Gfx* g) {
    D3D11_BLEND_DESC d;
    ZeroMemory(&d, sizeof(d));
    d.RenderTarget[0].BlendEnable = TRUE;
    d.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    d.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    d.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    d.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11BlendState* bs = 0;
    g->dev->CreateBlendState(&d, &bs);
    return bs;
}

static ID3D11RasterizerState* makeRS(Gfx* g, D3D11_CULL_MODE cull, bool depthClip, bool scissor) {
    D3D11_RASTERIZER_DESC d;
    ZeroMemory(&d, sizeof(d));
    d.FillMode = D3D11_FILL_SOLID;
    d.CullMode = cull;
    d.DepthClipEnable = depthClip ? TRUE : FALSE;
    d.ScissorEnable = scissor ? TRUE : FALSE;
    d.SlopeScaledDepthBias = 0.0f;
    ID3D11RasterizerState* rs = 0;
    g->dev->CreateRasterizerState(&d, &rs);
    return rs;
}

static ID3D11DepthStencilState* makeDS(Gfx* g, bool test, bool write, D3D11_COMPARISON_FUNC fn) {
    D3D11_DEPTH_STENCIL_DESC d;
    ZeroMemory(&d, sizeof(d));
    d.DepthEnable = test ? TRUE : FALSE;
    d.DepthWriteMask = write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    d.DepthFunc = fn;
    ID3D11DepthStencilState* ds = 0;
    g->dev->CreateDepthStencilState(&d, &ds);
    return ds;
}

// Enumerates adapters and returns the one to use (NULL => driver default).
//
// Passing NULL to D3D11CreateDevice on this box selected the AMD iGPU even though two
// RTX cards are present, which for a tool holding 4096^2 layer chains is a serious
// throughput loss. Default policy: most dedicated video memory wins.
static IDXGIAdapter* pick_adapter(i32 wanted) {
    IDXGIFactory1* factory = 0;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&factory))) return 0;

    IDXGIAdapter* best = 0;
    u32 bestMem = 0;
    for (u32 i = 0; ; i++) {
        IDXGIAdapter* ad = 0;
        if (factory->EnumAdapters(i, &ad) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC d;
        if (SUCCEEDED(ad->GetDesc(&d))) {
            char name[128] = { 0 };
            WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, name, sizeof(name), 0, 0);
            ts_log(TS_LOG_INFO, "  adapter[%u] %s  dedicated %.2f GB", i, name,
                   d.DedicatedVideoMemory / 1073741824.0);
            bool take = (wanted >= 0) ? ((i32)i == wanted) : (d.DedicatedVideoMemory > bestMem);
            if (take) { if (best) best->Release(); best = ad; bestMem = d.DedicatedVideoMemory; continue; }
        }
        ad->Release();
    }
    factory->Release();
    return best;
}

bool gfx_create(Gfx* g, bool wantDebug, i32 adapterIdx) {
    ZeroMemory(g, sizeof(*g));
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (wantDebug) flags |= D3D11_CREATE_DEVICE_DEBUG;

    D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1 };
    UINT nWant = (UINT)(sizeof(want) / sizeof(want[0]));
    HRESULT hr;
    IDXGIAdapter* ad = pick_adapter(adapterIdx);
    if (ad) hr = D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, 0, flags, want, nWant, D3D11_SDK_VERSION, &g->dev, &g->fl, &g->ctx);
    else     hr = D3D11CreateDevice(0, D3D_DRIVER_TYPE_HARDWARE, 0, flags, want, nWant, D3D11_SDK_VERSION, &g->dev, &g->fl, &g->ctx);

    if (FAILED(hr) && (flags & D3D11_CREATE_DEVICE_DEBUG)) {
        // Debug layer not installed on this runtime: retry without it.
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        if (ad) hr = D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, 0, flags, want, nWant, D3D11_SDK_VERSION, &g->dev, &g->fl, &g->ctx);
        else     hr = D3D11CreateDevice(0, D3D_DRIVER_TYPE_HARDWARE, 0, flags, want, nWant, D3D11_SDK_VERSION, &g->dev, &g->fl, &g->ctx);
        g->debugLayer = false;
    } else {
        g->debugLayer = wantDebug;
    }
    if (ad) ad->Release();
    if (FAILED(hr)) { ts_log(TS_LOG_ERROR, "D3D11CreateDevice hr=0x%08lx", (unsigned long)hr); return false; }

    // Which physical GPU did we get? On this box there are two NVIDIA cards plus an
    // AMD iGPU, and "silently landed on the iGPU" is a real performance failure mode.
    IDXGIDevice* dxgiDev = 0;
    if (SUCCEEDED(g->dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev))) {
        IDXGIAdapter* ad = 0;
        if (SUCCEEDED(dxgiDev->GetAdapter(&ad))) {
            DXGI_ADAPTER_DESC desc;
            if (SUCCEEDED(ad->GetDesc(&desc))) {
                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, g->adapterName,
                                    sizeof(g->adapterName), 0, 0);
                g->vramBytes = desc.DedicatedVideoMemory;
            }
            ad->Release();
        }
        dxgiDev->Release();
    }

    g->blendNoWrite = makeBlend(g, false);
    g->blendNormal  = makeBlend(g, true);
    g->blendAlpha   = makeBlendAlpha(g);
    g->rsCull       = makeRS(g, D3D11_CULL_BACK, true, false);
    g->rsNoCull     = makeRS(g, D3D11_CULL_NONE, true, false);
    g->rsNoCullNoClip = makeRS(g, D3D11_CULL_NONE, false, false);
    g->rsNoCullScissor = makeRS(g, D3D11_CULL_NONE, true, true);
    g->dsWrite       = makeDS(g, true, true, D3D11_COMPARISON_ALWAYS);      // color-write-off pass
    g->dsTestLessEq  = makeDS(g, true, true, D3D11_COMPARISON_LESS_EQUAL);  // paint pass
    g->dsTestLess    = makeDS(g, true, true, D3D11_COMPARISON_LESS);        // nearest wins
    g->dsTestGreater = makeDS(g, true, true, D3D11_COMPARISON_GREATER);     // farthest wins
    g->dsTestLessNoWrite = makeDS(g, true, false, D3D11_COMPARISON_LESS);
    g->dsNone        = makeDS(g, false, false, D3D11_COMPARISON_NEVER);

    D3D11_SAMPLER_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    g->dev->CreateSamplerState(&sd, &g->samplerPoint);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    g->dev->CreateSamplerState(&sd, &g->samplerLinear);

    return true;
}

void gfx_destroy(Gfx* g) {
#define REL(p) do { if (p) { (p)->Release(); p = 0; } } while (0)
    REL(g->samplerPoint); REL(g->samplerLinear);
    REL(g->dsWrite); REL(g->dsTestLessEq); REL(g->dsNone);
    REL(g->dsTestLess); REL(g->dsTestGreater); REL(g->dsTestLessNoWrite);
    REL(g->rsCull); REL(g->rsNoCull); REL(g->rsNoCullNoClip); REL(g->rsNoCullScissor);
    REL(g->blendNoWrite); REL(g->blendNormal); REL(g->blendAlpha);
    REL(g->ctx); REL(g->dev);
#undef REL
}

void gfx_report(Gfx* g) {
    ts_log(TS_LOG_INFO, "adapter: %s  vram: %.2f GB  FL: 0x%04x  debug layer: %s",
           g->adapterName[0] ? g->adapterName : "(unknown)",
           g->vramBytes / 1073741824.0, (unsigned)g->fl, g->debugLayer ? "on" : "off");
}

// -------------------------------------------------------------------- resources

bool tex_create_r8(Gfx* g, Texture* t, u32 w, u32 h, const u8* src, u32 srcRowPitch) {
    ZeroMemory(t, sizeof(*t));
    D3D11_TEXTURE2D_DESC d;
    ZeroMemory(&d, sizeof(d));
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init;
    ZeroMemory(&init, sizeof(init));
    if (src) { init.pSysMem = src; init.SysMemPitch = srcRowPitch ? srcRowPitch : w; }

    HRESULT hr = g->dev->CreateTexture2D(&d, src ? &init : 0, &t->tex);
    if (FAILED(hr)) { ts_log(TS_LOG_ERROR, "CreateTexture2D R8 %ux%u hr=0x%08lx", w, h, (unsigned long)hr); return false; }

    D3D11_SHADER_RESOURCE_VIEW_DESC sv;
    ZeroMemory(&sv, sizeof(sv));
    sv.Format = d.Format;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    if (FAILED(g->dev->CreateShaderResourceView(t->tex, &sv, &t->srv))) {
        ts_log(TS_LOG_ERROR, "font atlas SRV failed (%ux%u R8)", w, h);
        return false;
    }
    t->w = w; t->h = h; t->srgb = false;
    return true;
}

bool tex_create_rgba8(Gfx* g, Texture* t, u32 w, u32 h, bool asSRGB, bool asRTV, bool asUAV,
                      const u8* src, u32 srcRowPitch) {
    ZeroMemory(t, sizeof(*t));
    D3D11_TEXTURE2D_DESC d;
    ZeroMemory(&d, sizeof(d));
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = asSRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (asRTV) d.BindFlags |= D3D11_BIND_RENDER_TARGET;
    if (asUAV) d.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
    if (src) d.CPUAccessFlags = 0;

    D3D11_SUBRESOURCE_DATA init;
    ZeroMemory(&init, sizeof(init));
    if (src) { init.pSysMem = src; init.SysMemPitch = srcRowPitch ? srcRowPitch : w * 4; }

    HRESULT hr = g->dev->CreateTexture2D(&d, src ? &init : 0, &t->tex);
    if (FAILED(hr)) { ts_log(TS_LOG_ERROR, "CreateTexture2D %ux%u hr=0x%08lx", w, h, (unsigned long)hr); return false; }

    D3D11_SHADER_RESOURCE_VIEW_DESC sv;
    ZeroMemory(&sv, sizeof(sv));
    sv.Format = d.Format;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    if (FAILED(g->dev->CreateShaderResourceView(t->tex, &sv, &t->srv))) return false;

    if (asRTV) {
        D3D11_RENDER_TARGET_VIEW_DESC rv;
        ZeroMemory(&rv, sizeof(rv));
        rv.Format = d.Format;
        rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(g->dev->CreateRenderTargetView(t->tex, &rv, &t->rtv))) return false;
    }
    if (asUAV) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC uv;
        ZeroMemory(&uv, sizeof(uv));
        uv.Format = d.Format;
        uv.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        if (FAILED(g->dev->CreateUnorderedAccessView(t->tex, &uv, &t->uav))) return false;
    }
    t->w = w; t->h = h; t->srgb = asSRGB;
    return true;
}

bool tex_create_rgba8_mipped(Gfx* g, Texture* t, u32 w, u32 h, const u8* src, u32 srcRowPitch) {
    ZeroMemory(t, sizeof(*t));
    D3D11_TEXTURE2D_DESC d;
    ZeroMemory(&d, sizeof(d));
    d.Width = w; d.Height = h;
    d.MipLevels = 0;                 // 0 = full chain down to 1x1
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    // GenerateMips requires the render-target bind flag even though we never render
    // to the tip: it is the documented precondition for the mip generator.
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

    D3D11_SUBRESOURCE_DATA init;
    ZeroMemory(&init, sizeof(init));
    if (src) { init.pSysMem = src; init.SysMemPitch = srcRowPitch ? srcRowPitch : w * 4; }

    // MipLevels=0 means "full chain", and CreateTexture2D then demands initial data for
    // EVERY mip -- a single subresource returns E_INVALIDARG (measured). Create empty,
    // upload mip 0, let the generator build the rest.
    HRESULT hr = g->dev->CreateTexture2D(&d, 0, &t->tex);
    if (FAILED(hr)) { ts_log(TS_LOG_ERROR, "CreateTexture2D mipped %ux%u hr=0x%08lx", w, h, (unsigned long)hr); return false; }
    if (src) g->ctx->UpdateSubresource(t->tex, 0, 0, init.pSysMem, init.SysMemPitch, 0);

    D3D11_SHADER_RESOURCE_VIEW_DESC sv;
    ZeroMemory(&sv, sizeof(sv));
    sv.Format = d.Format;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MostDetailedMip = 0;
    sv.Texture2D.MipLevels = -1;     // whole chain visible to the sampler
    if (FAILED(g->dev->CreateShaderResourceView(t->tex, &sv, &t->srv))) {
        ts_log(TS_LOG_ERROR, "mipped SRV %ux%u failed", w, h);
        return false;
    }
    g->ctx->GenerateMips(t->srv);
    t->w = w; t->h = h; t->srgb = false;
    return true;
}

bool tex_create_rgba8_mipped_cpu(Gfx* g, Texture* t, u32 w, u32 h, const u8* src, u32 srcRowPitch) {
    ZeroMemory(t, sizeof(*t));
    if (!w || !h || !src) return false;
    u32 maxEdge = w > h ? w : h;
    u32 levels = 1;
    while ((1u << levels) <= maxEdge) levels++;
    // Packed chain, alpha-weighted box downsample: colour averaged over coverage so
    // transparent neighbours never darken (or lighten) the visible part, and alpha at
    // coarse levels stays honest (0 where nothing was covered).
    size_t total = 0;
    { u32 mw = w, mh = h; for (u32 i = 0; i < levels; i++) { total += (size_t)mw * mh * 4; mw = mw > 1 ? mw / 2 : 1; mh = mh > 1 ? mh / 2 : 1; } }
    u8* chain = (u8*)malloc(total);
    if (!chain) return false;
    u8* lvl = chain;
    u32 mw = w, mh = h;
    for (u32 y = 0; y < h; y++)
        memcpy(lvl + (size_t)y * w * 4, src + (size_t)y * srcRowPitch, (size_t)w * 4);
    for (u32 i = 1; i < levels; i++) {
        u32 pw = mw, ph = mh;
        u8* prev = lvl;
        mw = mw > 1 ? mw / 2 : 1; mh = mh > 1 ? mh / 2 : 1;
        lvl += (size_t)pw * ph * 4;
        for (u32 y = 0; y < mh; y++) {
            for (u32 x = 0; x < mw; x++) {
                u32 acc[4] = { 0, 0, 0, 0 }, wa = 0;
                for (u32 dy = 0; dy < 2; dy++) for (u32 dx = 0; dx < 2; dx++) {
                    u32 sx = x * 2 + dx, sy = y * 2 + dy;
                    if (sx >= pw || sy >= ph) continue;
                    const u8* s = prev + ((size_t)sy * pw + sx) * 4;
                    u32 a = s[3];
                    acc[0] += s[0] * a; acc[1] += s[1] * a; acc[2] += s[2] * a; acc[3] += a;
                    wa += a;
                }
                u8* d = lvl + ((size_t)y * mw + x) * 4;
                if (wa) { d[0] = (u8)(acc[0] / wa); d[1] = (u8)(acc[1] / wa); d[2] = (u8)(acc[2] / wa); }
                else { d[0] = d[1] = d[2] = 0; }
                d[3] = (u8)(acc[3] / 4);
            }
        }
    }
    D3D11_TEXTURE2D_DESC d;
    ZeroMemory(&d, sizeof(d));
    d.Width = w; d.Height = h;
    d.MipLevels = levels;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA* init = (D3D11_SUBRESOURCE_DATA*)malloc(sizeof(D3D11_SUBRESOURCE_DATA) * levels);
    if (!init) { free(chain); return false; }
    u8* p = chain;
    mw = w; mh = h;
    for (u32 i = 0; i < levels; i++) {
        init[i].pSysMem = p;
        init[i].SysMemPitch = mw * 4;
        init[i].SysMemSlicePitch = 0;
        p += (size_t)mw * mh * 4;
        mw = mw > 1 ? mw / 2 : 1; mh = mh > 1 ? mh / 2 : 1;
    }
    HRESULT hr = g->dev->CreateTexture2D(&d, init, &t->tex);
    free(init);
    if (FAILED(hr)) { ts_log(TS_LOG_ERROR, "CreateTexture2D mipped-cpu %ux%u hr=0x%08lx", w, h, (unsigned long)hr); free(chain); return false; }
    free(chain);
    D3D11_SHADER_RESOURCE_VIEW_DESC sv;
    ZeroMemory(&sv, sizeof(sv));
    sv.Format = d.Format;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MostDetailedMip = 0;
    sv.Texture2D.MipLevels = -1;
    if (FAILED(g->dev->CreateShaderResourceView(t->tex, &sv, &t->srv))) {
        ts_log(TS_LOG_ERROR, "mipped-cpu SRV %ux%u failed", w, h);
        return false;
    }
    t->w = w; t->h = h; t->srgb = false;
    return true;
}

bool tex_readback_rect_rgba8(Gfx* g, Texture* t, i32 x, i32 y, u32 w, u32 h, u8* dst) {
    D3D11_TEXTURE2D_DESC d;
    t->tex->GetDesc(&d);
    d.Format = (d.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ? DXGI_FORMAT_R8G8B8A8_UNORM : d.Format;
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    ID3D11Texture2D* stg = 0;
    if (FAILED(g->dev->CreateTexture2D(&d, 0, &stg))) return false;
    g->ctx->CopyResource(stg, t->tex);
    D3D11_MAPPED_SUBRESOURCE mp;
    bool ok = SUCCEEDED(g->ctx->Map(stg, 0, D3D11_MAP_READ, 0, &mp));
    if (ok) {
        for (u32 row = 0; row < h; row++) {
            const u8* s = (const u8*)mp.pData + (size_t)(y + row) * mp.RowPitch + (size_t)x * 4;
            memcpy(dst + (size_t)row * w * 4, s, (size_t)w * 4);
        }
        g->ctx->Unmap(stg, 0);
    }
    stg->Release();
    return ok;
}

void tex_upload_rect_rgba8(Gfx* g, Texture* t, i32 x, i32 y, u32 w, u32 h, const u8* src) {
    D3D11_BOX box;
    box.left = (UINT)x; box.top = (UINT)y; box.front = 0;
    box.right = (UINT)(x + (i32)w); box.bottom = (UINT)(y + (i32)h); box.back = 1;
    g->ctx->UpdateSubresource(t->tex, 0, &box, src, w * 4, 0);
}

bool tex_create_fmt(Gfx* g, Texture* t, u32 w, u32 h, DXGI_FORMAT fmt, bool asRTV, bool asUAV) {
    ZeroMemory(t, sizeof(*t));
    D3D11_TEXTURE2D_DESC d;
    ZeroMemory(&d, sizeof(d));
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (asRTV) d.BindFlags |= D3D11_BIND_RENDER_TARGET;
    if (asUAV) d.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;

    HRESULT hr = g->dev->CreateTexture2D(&d, 0, &t->tex);
    if (FAILED(hr)) { ts_log(TS_LOG_ERROR, "CreateTexture2D(fmt=%d) %ux%u hr=0x%08lx", fmt, w, h, (unsigned long)hr); return false; }

    D3D11_SHADER_RESOURCE_VIEW_DESC sv;
    ZeroMemory(&sv, sizeof(sv));
    sv.Format = fmt; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1;
    if (FAILED(g->dev->CreateShaderResourceView(t->tex, &sv, &t->srv))) return false;
    if (asRTV) {
        D3D11_RENDER_TARGET_VIEW_DESC rv;
        ZeroMemory(&rv, sizeof(rv));
        rv.Format = fmt; rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(g->dev->CreateRenderTargetView(t->tex, &rv, &t->rtv))) return false;
    }
    if (asUAV) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC uv;
        ZeroMemory(&uv, sizeof(uv));
        uv.Format = fmt; uv.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        if (FAILED(g->dev->CreateUnorderedAccessView(t->tex, &uv, &t->uav))) return false;
    }
    t->w = w; t->h = h; t->srgb = (fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    return true;
}

// ------------------------------------------------------------------- swapchain

bool swapchain_create(Gfx* g, SwapChain* sc, HWND hwnd, u32 w, u32 h) {
    ZeroMemory(sc, sizeof(*sc));
    IDXGIFactory2* f = 0;
    if (FAILED(CreateDXGIFactory2(0, __uuidof(IDXGIFactory2), (void**)&f))) {
        ts_log(TS_LOG_ERROR, "CreateDXGIFactory2 failed");
        return false;
    }
    DXGI_SWAP_CHAIN_DESC1 d;
    ZeroMemory(&d, sizeof(d));
    d.Width = w; d.Height = h;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;

    IDXGISwapChain1* sc1 = 0;
    HRESULT hr = f->CreateSwapChainForHwnd(g->dev, hwnd, &d, 0, 0, &sc1);
    f->Release();
    if (FAILED(hr)) { ts_log(TS_LOG_ERROR, "CreateSwapChainForHwnd hr=0x%08lx", (unsigned long)hr); return false; }

    sc->sc = sc1;
    ID3D11Texture2D* back = 0;
    sc1->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    D3D11_RENDER_TARGET_VIEW_DESC rv;
    ZeroMemory(&rv, sizeof(rv));
    rv.Format = d.Format;
    rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    hr = g->dev->CreateRenderTargetView(back, &rv, &sc->rtv);
    if (back) back->Release();
    sc->w = w; sc->h = h;
    if (FAILED(hr)) { ts_log(TS_LOG_ERROR, "backbuffer RTV hr=0x%08lx", (unsigned long)hr); return false; }
    return true;
}

bool swapchain_resize(Gfx* g, SwapChain* sc, u32 w, u32 h) {
    if (!sc->sc || !w || !h) return false;
    if (sc->rtv) { sc->rtv->Release(); sc->rtv = 0; }
    HRESULT hr = sc->sc->ResizeBuffers(0, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
    if (FAILED(hr)) { ts_log(TS_LOG_ERROR, "ResizeBuffers hr=0x%08lx", (unsigned long)hr); return false; }
    ID3D11Texture2D* back = 0;
    sc->sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    D3D11_RENDER_TARGET_VIEW_DESC rv;
    ZeroMemory(&rv, sizeof(rv));
    rv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    hr = g->dev->CreateRenderTargetView(back, &rv, &sc->rtv);
    if (back) back->Release();
    sc->w = w; sc->h = h;
    return SUCCEEDED(hr);
}

void swapchain_present(Gfx* g, SwapChain* sc, bool vsync) {
    (void)g;
    if (sc->sc) sc->sc->Present(vsync ? 1 : 0, 0);
}

void swapchain_destroy(Gfx* g, SwapChain* sc) {
    (void)g;
    if (sc->rtv) sc->rtv->Release();
    if (sc->sc) sc->sc->Release();
    ZeroMemory(sc, sizeof(*sc));
}

void tex_destroy(Gfx* g, Texture* t) {
    (void)g;
#define REL(p) do { if (p) { (p)->Release(); p = 0; } } while (0)
    REL(t->uav); REL(t->rtv); REL(t->srv); REL(t->tex);
#undef REL
}

bool depth_create(Gfx* g, DepthTarget* d, u32 w, u32 h) {
    ZeroMemory(d, sizeof(*d));
    D3D11_TEXTURE2D_DESC td;
    ZeroMemory(&td, sizeof(td));
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(g->dev->CreateTexture2D(&td, 0, &d->tex))) return false;
    D3D11_DEPTH_STENCIL_VIEW_DESC dv;
    ZeroMemory(&dv, sizeof(dv));
    dv.Format = td.Format;
    dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    if (FAILED(g->dev->CreateDepthStencilView(d->tex, &dv, &d->dsv))) return false;
    d->w = w; d->h = h;
    return true;
}

void depth_destroy(Gfx* g, DepthTarget* d) {
    (void)g;
    if (d->dsv) d->dsv->Release();
    if (d->tex) d->tex->Release();
    ZeroMemory(d, sizeof(*d));
}

Buffer buf_create(Gfx* g, const void* data, u32 byteLen, u32 stride, u32 count, bool isIndex, bool dynamic) {
    Buffer out;
    ZeroMemory(&out, sizeof(out));
    D3D11_BUFFER_DESC d;
    ZeroMemory(&d, sizeof(d));
    d.ByteWidth = byteLen;
    d.Usage = dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
    d.BindFlags = isIndex ? D3D11_BIND_INDEX_BUFFER : D3D11_BIND_VERTEX_BUFFER;
    if (dynamic) d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    d.StructureByteStride = stride;
    D3D11_SUBRESOURCE_DATA init;
    ZeroMemory(&init, sizeof(init));
    init.pSysMem = data;
    if (FAILED(g->dev->CreateBuffer(&d, data ? &init : 0, &out.buf))) {
        ts_log(TS_LOG_ERROR, "CreateBuffer(%u bytes) failed", byteLen);
        return out;
    }
    out.stride = stride; out.count = count;
    return out;
}

void buf_destroy(Gfx* g, Buffer* b) { (void)g; if (b->buf) b->buf->Release(); b->buf = 0; }

CBuf cbuf_create(Gfx* g, const void* data, u32 bytes) {
    CBuf c; c.buf = 0;
    // Constant buffers must be a multiple of 16 bytes.
    u32 padded = (bytes + 15u) & ~15u;
    D3D11_BUFFER_DESC d;
    ZeroMemory(&d, sizeof(d));
    d.ByteWidth = padded;
    d.Usage = D3D11_USAGE_DYNAMIC;
    d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    // D3D11 forbids passing initial data for a DYNAMIC resource (E_INVALIDARG), so the
    // contents go in through a discard-map right after creation.
    if (FAILED(g->dev->CreateBuffer(&d, 0, &c.buf))) {
        ts_log(TS_LOG_ERROR, "cbuf_create(%u) failed", bytes);
        return c;
    }
    if (data) cbuf_update(g, &c, data, bytes);
    return c;
}

// IMMUTABLE constant buffer with initial data. One small create+release per frame is
// fine for a view-projection cbuffer and it sidesteps the dynamic-upload path entirely,
// which was observed (M1) to leave the shader reading stale/zero data on this driver.
CBuf cbuf_create_immutable(Gfx* g, const void* data, u32 bytes) {
    CBuf c; c.buf = 0;
    u32 padded = (bytes + 15u) & ~15u;
    D3D11_BUFFER_DESC d;
    ZeroMemory(&d, sizeof(d));
    d.ByteWidth = padded;
    d.Usage = D3D11_USAGE_IMMUTABLE;
    d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA init;
    ZeroMemory(&init, sizeof(init));
    init.pSysMem = data;
    if (FAILED(g->dev->CreateBuffer(&d, &init, &c.buf)))
        ts_log(TS_LOG_ERROR, "cbuf_create_immutable(%u) failed", bytes);
    return c;
}

void cbuf_destroy(Gfx* g, CBuf* c) { (void)g; if (c->buf) c->buf->Release(); c->buf = 0; }

void cbuf_update(Gfx* g, CBuf* c, const void* data, u32 bytes) {
    if (!c->buf) return;
    D3D11_MAPPED_SUBRESOURCE mp;
    if (FAILED(g->ctx->Map(c->buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) return;
    memcpy(mp.pData, data, bytes);
    g->ctx->Unmap(c->buf, 0);
}

void gfx_draw(Gfx* g, const Shader* sh, const Buffer* vb, const Buffer* ib, const PassState* st) {
    UINT off = 0;
    g->ctx->IASetInputLayout(sh->layout);
    if (vb && vb->buf) g->ctx->IASetVertexBuffers(0, 1, &vb->buf, &vb->stride, &off);
    if (ib && ib->buf) g->ctx->IASetIndexBuffer(ib->buf, DXGI_FORMAT_R32_UINT, 0);
    g->ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g->ctx->RSSetState(st->rs ? st->rs : g->rsNoCull);
    if (st->vsConst && st->vsConst->buf) g->ctx->VSSetConstantBuffers(0, 1, &st->vsConst->buf);
    if (st->psConst && st->psConst->buf) g->ctx->PSSetConstantBuffers(0, 1, &st->psConst->buf);
    if (st->psConst1 && st->psConst1->buf) g->ctx->PSSetConstantBuffers(1, 1, &st->psConst1->buf);
    if (st->srv) g->ctx->PSSetShaderResources(0, 1, &st->srv);
    if (st->samp) g->ctx->PSSetSamplers(0, 1, &st->samp);
    g->ctx->VSSetShader(sh->vs, 0, 0);
    g->ctx->PSSetShader(sh->ps, 0, 0);
    g->ctx->OMSetBlendState(st->bs ? st->bs : g->blendNormal, 0, 0xffffffff);
    g->ctx->OMSetDepthStencilState(st->ds ? st->ds : g->dsNone, 0);
    if (ib && ib->buf) g->ctx->DrawIndexed(ib->count, 0, 0);
    else               g->ctx->Draw(vb ? vb->count : 0, 0);
}

Shader shader_compile(Gfx* g, const char* hlsl, const char* vsEntry, const char* psEntry,
                      const D3D11_INPUT_ELEMENT_DESC* layout, u32 layoutCount) {
    Shader s;
    ZeroMemory(&s, sizeof(s));
    // M4 is row-major (mul(vector, matrix) convention, see ts_m4.h). HLSL packs cbuffer
    // matrices COLUMN-major by default, so without this flag every uploaded matrix
    // arrives transposed: the beauty pass rendered the airframe from a scrambled
    // "camera", and spike4's ownership pass lost 60-100% of its coverage to depth
    // clipping on garbage depths. This one flag fixed both.
    UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_PACK_MATRIX_ROW_MAJOR;
    ID3DBlob* vsb = 0; ID3DBlob* psb = 0; ID3DBlob* err = 0;

    HRESULT hr = D3DCompile(hlsl, strlen(hlsl), "thunderskin", 0, 0, vsEntry, "vs_5_0", flags, 0, &vsb, &err);
    if (FAILED(hr)) {
        ts_log(TS_LOG_ERROR, "VS compile: %s", err ? (const char*)err->GetBufferPointer() : "?");
        if (err) err->Release();
        return s;
    }
    hr = D3DCompile(hlsl, strlen(hlsl), "thunderskin", 0, 0, psEntry, "ps_5_0", flags, 0, &psb, &err);
    if (FAILED(hr)) {
        ts_log(TS_LOG_ERROR, "PS compile: %s", err ? (const char*)err->GetBufferPointer() : "?");
        if (err) err->Release();
        if (vsb) vsb->Release();
        return s;
    }
    if (err) err->Release();

    if (FAILED(g->dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), 0, &s.vs))) return s;
    if (FAILED(g->dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), 0, &s.ps))) return s;
    if (layout && layoutCount) {
        if (FAILED(g->dev->CreateInputLayout(layout, layoutCount, vsb->GetBufferPointer(), vsb->GetBufferSize(), &s.layout)))
            return s;
    }
    vsb->Release(); psb->Release();
    return s;
}

void shader_destroy(Gfx* g, Shader* s) {
    (void)g;
    if (s->layout) s->layout->Release();
    if (s->ps) s->ps->Release();
    if (s->vs) s->vs->Release();
    ZeroMemory(s, sizeof(*s));
}

// ----------------------------------------------------------------------- drawing

void gfx_begin(Gfx* g, Texture* rt, DepthTarget* ds, f32 r, f32 gr, f32 bl, f32 al, f32 depthClear) {
    ID3D11RenderTargetView* rtv = rt ? rt->rtv : 0;
    g->ctx->OMSetRenderTargets(1, &rtv, ds ? ds->dsv : 0);
    if (rt) {
        float c[4] = { r, gr, bl, al };
        g->ctx->ClearRenderTargetView(rtv, c);
    }
    if (ds) g->ctx->ClearDepthStencilView(ds->dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, depthClear, 0);
    if (rt) {
        D3D11_VIEWPORT vp;
        ZeroMemory(&vp, sizeof(vp));
        vp.Width = (float)rt->w; vp.Height = (float)rt->h;
        vp.MaxDepth = 1.0f;
        g->ctx->RSSetViewports(1, &vp);
    }
}

void gfx_end(Gfx* g) {
    ID3D11RenderTargetView* none = 0;
    g->ctx->OMSetRenderTargets(1, &none, 0);
    g->ctx->Flush();
}

void gfx_draw_triangles(Gfx* g, const Buffer* vb, const Buffer* ib, const Shader* sh,
                        bool cull, bool depthWriteOnly, bool useDepth) {
    UINT off = 0;
    g->ctx->IASetInputLayout(sh->layout);
    g->ctx->IASetVertexBuffers(0, 1, &vb->buf, &vb->stride, &off);
    if (ib && ib->buf) g->ctx->IASetIndexBuffer(ib->buf, DXGI_FORMAT_R32_UINT, 0);
    g->ctx->IASetPrimitiveTopology(ib && ib->buf ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST
                                                 : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g->ctx->RSSetState(cull ? g->rsCull : g->rsNoCull);
    g->ctx->VSSetShader(sh->vs, 0, 0);
    g->ctx->PSSetShader(sh->ps, 0, 0);
    g->ctx->OMSetBlendState(depthWriteOnly ? g->blendNoWrite : g->blendNormal, 0, 0xffffffff);
    g->ctx->OMSetDepthStencilState(useDepth ? (depthWriteOnly ? g->dsWrite : g->dsTestLessEq) : g->dsNone, 0);
    if (ib && ib->buf) g->ctx->DrawIndexed(ib->count, 0, 0);
    else               g->ctx->Draw(vb->count, 0);
}

bool tex_readback_rgba8(Gfx* g, Texture* t, u8* dst) {
    D3D11_TEXTURE2D_DESC d;
    t->tex->GetDesc(&d);
    d.Format = (d.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ? DXGI_FORMAT_R8G8B8A8_UNORM : d.Format;
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;   // source may carry GENERATE_MIPS (tip textures): invalid on staging
    ID3D11Texture2D* stg = 0;
    if (FAILED(g->dev->CreateTexture2D(&d, 0, &stg))) { ts_log(TS_LOG_ERROR, "staging alloc failed"); return false; }
    g->ctx->CopyResource(stg, t->tex);
    D3D11_MAPPED_SUBRESOURCE mp;
    if (FAILED(g->ctx->Map(stg, 0, D3D11_MAP_READ, 0, &mp))) { stg->Release(); ts_log(TS_LOG_ERROR, "map failed"); return false; }
    const u8* s = (const u8*)mp.pData;
    for (u32 y = 0; y < t->h; y++) memcpy(dst + (size_t)y * t->w * 4, s + (size_t)y * mp.RowPitch, (size_t)t->w * 4);
    g->ctx->Unmap(stg, 0);
    stg->Release();
    return true;
}

u64 tex_count_covered(const u8* px, u32 w, u32 h, u32 rowPitch) {
    u64 n = 0;
    for (u32 y = 0; y < h; y++) {
        const u8* row = px + (size_t)y * (rowPitch ? rowPitch : (size_t)w * 4);
        for (u32 x = 0; x < w; x++) {
            const u8* p = row + x * 4;
            if (p[0] || p[1] || p[2] || p[3]) n++;
        }
    }
    return n;
}
