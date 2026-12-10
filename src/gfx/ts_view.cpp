#include "ts_view.h"
#include "../../vendor/stb_image.h"   // declarations only; impl in src/tex/ts_stb.cpp

// ------------------------------------------------------------- camera

void cam_init(Camera* c, const MeshDB* m) {
    ZeroMemory(c, sizeof(*c));
    c->target = v3((f32)((m->bbox[0] + m->bbox[3]) * 0.5),
                   (f32)((m->bbox[1] + m->bbox[4]) * 0.5),
                   (f32)((m->bbox[2] + m->bbox[5]) * 0.5));
    f64 ex = m->bbox[3] - m->bbox[0], ey = m->bbox[4] - m->bbox[1], ez = m->bbox[5] - m->bbox[2];
    f32 ext = (f32)fmax(ex, fmax(ey, ez));
    c->dist = ext * 2.0f;
    c->yaw = 0.7f; c->pitch = 0.42f; c->fov = 0.8f;
    c->home = c->target;
    c->homeDist = c->dist;
    c->homeYaw = c->yaw;
    c->homePitch = c->pitch;
}

// The pan limit is the visible half-extent of the framing plane, not a fixed world
// distance: the vehicle's centre can be dragged to the edge of the frame but never out of
// it, so a pan can always be found again (and the offset stays inside the depth range
// cam_update measures from dist, which is the silent-failure this prevents -- a far plane
// 8*dist away cannot clip what is only 1.09*dist from the eye). Zooming in shrinks the
// range, which is what close-up work wants anyway. Called from cam_pan AND cam_orbit: an
// orbit rotates the saved offset back into the view plane, and a zoom-in can leave a
// previously legal pan outside the new visible extent.
static void cam_clamp_pan(Camera* c) {
    Vec3 off = v3sub(c->target, c->home);
    f32 len = v3len(off);
    f32 maxOff = c->dist * tanf(c->fov * 0.5f);
    if (maxOff < 1e-6f) maxOff = 1e-6f;
    if (len > maxOff) {
        f32 k = maxOff / len;
        c->target = v3(c->home.x + off.x * k, c->home.y + off.y * k, c->home.z + off.z * k);
    }
}

void cam_orbit(Camera* c, i32 dx, i32 dy, i32 wheel) {
    // dx sign deliberately inverted (2026-12, user request): left/right drag now orbits
    // the opposite way than it used to. Pitch (dy) keeps its original direction.
    c->yaw -= (f32)dx * 0.006f;
    c->pitch += (f32)dy * 0.006f;
    if (c->pitch > 1.5f) c->pitch = 1.5f;
    if (c->pitch < -1.5f) c->pitch = -1.5f;
    if (wheel) {
        f32 k = wheel > 0 ? 0.88f : 1.14f;
        for (int i = 0; i < (wheel > 0 ? wheel : -wheel); i++) c->dist *= k;
        if (c->dist < 0.05f) c->dist = 0.05f;
        if (c->dist > 2000.0f) c->dist = 2000.0f;
    }
    cam_clamp_pan(c);
}

// The camera's own screen axes, derived from yaw/pitch alone. cam_update, cam_pan and
// cam_ray all need them; computing them from c->eye instead would break the first two
// for any camera that has not been through cam_update yet (cam_init zeroes eye, so the
// basis would come out of a zero-length vector and a scripted --pan-x screenshot would
// silently move nothing -- the same false-0 family as the paint passes).
static void cam_basis(const Camera* c, Vec3* right, Vec3* up) {
    Vec3 z = v3(cosf(c->pitch) * sinf(c->yaw), sinf(c->pitch), cosf(c->pitch) * cosf(c->yaw)); // target -> eye
    Vec3 x = v3cross(v3(0, 1, 0), z);
    f32 xl = v3len(x);
    if (xl < 1e-6f) { x = v3(1, 0, 0); xl = 1.0f; }   // looking straight down/up: any right works
    x.x /= xl; x.y /= xl; x.z /= xl;
    Vec3 y = v3cross(z, x);                          // already unit-length (z _|_ x)
    *right = x; *up = y;
}

// World units covered by one screen pixel, measured in the plane through the orbit
// centre. This is what makes a pan track the finger instead of sliding at a guess: it is
// the exact inverse of the projection cam_update builds, so a drag of N px moves the
// surface under the cursor by N px. (Selftest lock "cam pan".)
static f32 cam_units_per_pixel(const Camera* c, u32 vpH) {
    if (vpH == 0) vpH = 1;
    return 2.0f * tanf(c->fov * 0.5f) * c->dist / (f32)vpH;
}

void cam_pan(Camera* c, i32 dx, i32 dy, u32 vpW, u32 vpH) {
    (void)vpW;   // one units_per_pixel covers both axes: projection scales x by 1/aspect
                 // while the viewport scales it back by aspect, so the factors cancel.
    if (!dx && !dy) return;
    Vec3 x, y;
    cam_basis(c, &x, &y);
    f32 upp = cam_units_per_pixel(c, vpH);
    // Dragging right moves the MODEL right, i.e. the camera left; dragging down moves the
    // model down, i.e. the camera up. That is the grab-the-surface convention every DCC
    // uses and the only one that does not need a thought.
    c->target.x += -x.x * ((f32)dx * upp) + y.x * ((f32)dy * upp);
    c->target.y += -x.y * ((f32)dx * upp) + y.y * ((f32)dy * upp);
    c->target.z += -x.z * ((f32)dx * upp) + y.z * ((f32)dy * upp);
    cam_clamp_pan(c);
}

void cam_reset(Camera* c) {
    c->target = c->home;
    c->dist = c->homeDist;
    c->yaw = c->homeYaw;
    c->pitch = c->homePitch;
}

void cam_update(Camera* c, f32 aspect) {
    // Up axis is Y, measured after node transforms are applied: the assembled V-12D
    // bbox is X -7.61..7.61 (wingspan), Y -1.12..2.08 (height), Z -6.98..4.06 (length,
    // nose at +Z). (Before the transforms were applied the bbox looked Z-up; that was
    // the collapsed parts, not the airframe. The earlier "Z -3.50..7.17" reading was
    // taken with the root matrix transposed -- nose and tail were swapped.
    // See docs/M0-results.md.)
    c->eye = v3(c->target.x + c->dist * cosf(c->pitch) * sinf(c->yaw),
                c->target.y + c->dist * sinf(c->pitch),
                c->target.z + c->dist * cosf(c->pitch) * cosf(c->yaw));
    c->view = m4lookAt(c->eye, c->target, v3(0, 1, 0));
    // Depth range follows the ORBIT RADIUS, not the pan: m4perspective's zn/zf are
    // distances along the view axis, and cam_clamp_pan holds the offset below
    // dist*tan(fov/2), so the vehicle stays within ~1.1*dist of the eye however far the
    // user drags.
    c->proj = m4perspective(c->fov, aspect, c->dist * 0.01f, c->dist * 8.0f);
    c->viewProj = m4mul(c->view, c->proj);
}

void cam_ray(const Camera* c, f32 aspect, i32 px, i32 py, u32 w, u32 h, Ray* out) {
    // Same basis as cam_update (see cam_basis), so the ray matches what is drawn after a
    // pan as well as after an orbit: the origin is the eye, which cam_update moved with
    // the target.
    Vec3 x, y;
    cam_basis(c, &x, &y);
    Vec3 z = v3sub(c->eye, c->target);
    f32 zl = v3len(z);
    if (zl < 1e-6f) z = v3(cosf(c->pitch) * sinf(c->yaw), sinf(c->pitch), cosf(c->pitch) * cosf(c->yaw));
    else { z.x /= zl; z.y /= zl; z.z /= zl; }

    f32 ndx = 2.0f * ((f32)px + 0.5f) / (f32)w - 1.0f;
    f32 ndy = 1.0f - 2.0f * ((f32)py + 0.5f) / (f32)h;      // row 0 is the top of the window
    f32 th = tanf(c->fov * 0.5f);

    // View-space direction, then into world via the basis.
    f32 vx = ndx * th * aspect, vy = ndy * th, vz = -1.0f;
    out->o = c->eye;
    out->d = v3(x.x * vx + y.x * vy + z.x * vz,
                x.y * vx + y.y * vy + z.y * vz,
                x.z * vx + y.z * vy + z.z * vz);
    f32 dl = v3len(out->d);
    if (dl > 1e-9f) { out->d.x /= dl; out->d.y /= dl; out->d.z /= dl; }
}

// ------------------------------------------------------------- beauty pass

struct BVert { f32 pos[3]; f32 nrm[3]; f32 uv[2]; };   // 32 bytes

struct VSC { M4 viewProj; f32 pad[8]; };               // 96 bytes, 16-aligned

static const char* SHADER_BEAUTY =
"cbuffer VSC : register(b0) { float4x4 viewProj; float4 lightDir; float3 padA; float padB; };\n"
"struct VIn { float3 pos : POSITION; float3 nrm : NORMAL; float2 uv : TEXCOORD0; };\n"
"struct PIn { float4 clip : SV_POSITION; float3 nrm : NORMAL; float2 uv : TEXCOORD0; };\n"
// Diagnostic build: bypass the constant buffer entirely. If this renders a sane airframe
// while the cbuffer path does not, the fault is in cbuffer plumbing, not vertex data.
"PIn VSMain(VIn i) {\n"
"    PIn o;\n"
#ifdef TS_HARDCODED_MATRIX
"    o.clip = float4(i.pos.x / 16.0, i.pos.y / 16.0, 0.5, 1.0);\n"
#else
"    o.clip = mul(float4(i.pos, 1.0), viewProj);\n"
#endif
"    o.nrm = i.nrm; o.uv = i.uv;\n"
"    return o;\n"
"}\n"
"Texture2D tex : register(t0);\n"
"SamplerState samp : register(s0);\n"
"float4 PSMain(PIn i) : SV_TARGET {\n"
"    float4 c = tex.Sample(samp, i.uv);\n"
"    float3 n = normalize(i.nrm);\n"
"    float3 l = normalize(lightDir.xyz);\n"
"    // Two-light rig: a key light plus a fill from the opposite side, so the inside of\n"
"    // concave parts is not pure black. Lighting is applied in encoded (sRGB byte) space\n"
"    // on purpose -- the paint targets are UNORM per spike2, and converting to linear here\n"
"    // would make the viewport disagree with the exported bytes.\n"
"    float d = max(dot(n, l), 0.0) * 0.75 + max(dot(n, -l), 0.0) * 0.25;\n"
"    float3 rgb = c.rgb * (0.50 + 0.75 * d);\n"
"    return float4(rgb, 1.0);\n"
"}\n";

// Untextured geometry (canopy glass, lamps): drawn with the material's base color
// factor. Alpha is intentionally ignored for now -- blending transparent parts would
// need sorted submission, and for a paint tool seeing the part is more useful than
// seeing through it.
struct FVert { f32 pos[3]; f32 nrm[3]; f32 col[4]; };   // 40 bytes

static const char* SHADER_FLAT =
"cbuffer VSC : register(b0) { float4x4 viewProj; float4 lightDir; float3 padA; float padB; };\n"
"struct VIn { float3 pos : POSITION; float3 nrm : NORMAL; float4 col : COLOR0; };\n"
"struct PIn { float4 clip : SV_POSITION; float3 nrm : NORMAL; float4 col : COLOR0; };\n"
"PIn VSMain(VIn i) {\n"
"    PIn o;\n"
"    o.clip = mul(float4(i.pos, 1.0), viewProj);\n"
"    o.nrm = i.nrm; o.col = i.col;\n"
"    return o;\n"
"}\n"
"float4 PSMain(PIn i) : SV_TARGET {\n"
"    float3 n = normalize(i.nrm);\n"
"    float3 l = normalize(lightDir.xyz);\n"
"    float d = max(dot(n, l), 0.0) * 0.75 + max(dot(n, -l), 0.0) * 0.25;\n"
"    return float4(i.col.rgb * (0.50 + 0.75 * d), 1.0);\n"
"}\n";

static const D3D11_INPUT_ELEMENT_DESC FLAYOUT[] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
};

static const D3D11_INPUT_ELEMENT_DESC BLAYOUT[] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
};

bool view_create(View* v, Gfx* g, MeshDB* m) {
    ZeroMemory(v, sizeof(*v));
    v->gfx = g;
    v->shBeauty = shader_compile(g, SHADER_BEAUTY, "VSMain", "PSMain", BLAYOUT, 3);
    if (!v->shBeauty.ps) { ts_log(TS_LOG_ERROR, "beauty shader failed"); return false; }

    v->tv = (TargetView*)arena_push(&m->arena, sizeof(TargetView) * m->targetCount);
    if (!v->tv) return false;
    ZeroMemory(v->tv, sizeof(TargetView) * m->targetCount);
    v->tvCount = m->targetCount;

    for (u32 t = 0; t < m->targetCount; t++) {
        TargetInfo* ti = &m->targets[t];
        TargetView& tv = v->tv[t];
        tv.target = t;
        tv.tris = ti->triCount;
        if (ti->triCount == 0 || !ti->imgMem) continue;

        // Diffuse texture, decoded straight out of the GLB bin chunk.
        int iw = 0, ih = 0, ic = 0;
        stbi_uc* px = stbi_load_from_memory(ti->imgMem, (int)ti->imgSize, &iw, &ih, &ic, 4);
        if (!px) { ts_log(TS_LOG_WARN, "target %u: image decode failed", t); continue; }
        // UNORM, never _SRGB: spike2 measured a 73-level shift from implicit conversion.
        if (!tex_create_rgba8(g, &tv.tex, (u32)iw, (u32)ih, false, false, false, (const u8*)px, (u32)iw * 4)) {
            stbi_image_free(px);
            continue;
        }
        stbi_image_free(px);

        u32 nC = ti->triCount * 3;
        BVert* verts = (BVert*)arena_push(&m->arena, sizeof(BVert) * nC);
        if (!verts) continue;
        for (u32 i = 0; i < nC; i++) {
            const Corner& c = m->corners[ti->cornerStart + i];
            verts[i].pos[0] = c.pos.x; verts[i].pos[1] = c.pos.y; verts[i].pos[2] = c.pos.z;
            verts[i].nrm[0] = c.nrm.x; verts[i].nrm[1] = c.nrm.y; verts[i].nrm[2] = c.nrm.z;
            verts[i].uv[0] = c.uv.x; verts[i].uv[1] = c.uv.y;
        }
        // Measure what actually goes to the GPU. If this disagrees with the model bbox,
        // the bug is in how corners are indexed, not in the camera.
        {
            f32 lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
            f32 ulo = 1e30f, uhi = -1e30f;
            for (u32 i = 0; i < nC; i++) {
                for (int k = 0; k < 3; k++) {
                    if (verts[i].pos[k] < lo[k]) lo[k] = verts[i].pos[k];
                    if (verts[i].pos[k] > hi[k]) hi[k] = verts[i].pos[k];
                }
                if (verts[i].uv[0] < ulo) ulo = verts[i].uv[0];
                if (verts[i].uv[0] > uhi) uhi = verts[i].uv[0];
            }
            ts_log(TS_LOG_INFO, "  target %u VB pos x[%.2f..%.2f] y[%.2f..%.2f] z[%.2f..%.2f] u[%.3f..%.3f]",
                   t, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], ulo, uhi);
        }
        tv.vb = buf_create(g, verts, sizeof(BVert) * nC, sizeof(BVert), nC, false);
        arena_pop(&m->arena, sizeof(BVert) * nC);
        ts_log(TS_LOG_INFO, "target %u ready: %ux%u texture, %u tris", t, iw, ih, ti->triCount);
    }
    // Untextured parts get their own buffer + shader.
    v->shFlat = shader_compile(g, SHADER_FLAT, "VSMain", "PSMain", FLAYOUT, 3);
    if (m->flatTris && v->shFlat.ps) {
        u32 nC = m->flatCount;
        FVert* fv = (FVert*)arena_push(&m->arena, sizeof(FVert) * nC);
        if (fv) {
            for (u32 i = 0; i < nC; i++) {
                const Corner& c = m->flat[i];
                const PrimInfo& pr = m->prims[c.prim < m->primCount ? c.prim : 0];
                fv[i].pos[0] = c.pos.x; fv[i].pos[1] = c.pos.y; fv[i].pos[2] = c.pos.z;
                fv[i].nrm[0] = c.nrm.x; fv[i].nrm[1] = c.nrm.y; fv[i].nrm[2] = c.nrm.z;
                fv[i].col[0] = pr.color[0]; fv[i].col[1] = pr.color[1];
                fv[i].col[2] = pr.color[2];
                // Keep the material's opacity: the canopy is alpha 0.10 and the nav lights
                // 0.5-0.7. Forcing 1.0 turned glazing into grey slabs.
                fv[i].col[3] = pr.color[3];
            }
            v->flatVb = buf_create(g, fv, sizeof(FVert) * nC, sizeof(FVert), nC, false);
            v->flatTris = m->flatTris;
            arena_pop(&m->arena, sizeof(FVert) * nC);
            ts_log(TS_LOG_INFO, "untextured geometry ready: %u tris", m->flatTris);
        }
    }
    return true;
}

void view_destroy(View* v) {
    for (u32 i = 0; i < v->tvCount; i++) {
        buf_destroy(v->gfx, &v->tv[i].vb);
        tex_destroy(v->gfx, &v->tv[i].tex);
    }
    shader_destroy(v->gfx, &v->shBeauty);
    shader_destroy(v->gfx, &v->shFlat);
    buf_destroy(v->gfx, &v->flatVb);
    cbuf_destroy(v->gfx, &v->cb);
    depth_destroy(v->gfx, &v->ds);
    v->dsW = v->dsH = 0;
    v->tvCount = 0;
}

void view_render(View* v, const Camera* cam, ID3D11RenderTargetView* rtv, u32 w, u32 h) {
    Gfx* g = v->gfx;
    if (v->dsW != w || v->dsH != h) {
        depth_destroy(v->gfx, &v->ds);
        if (!depth_create(v->gfx, &v->ds, w, h)) ts_log(TS_LOG_ERROR, "depth target %ux%u failed", w, h);
        v->dsW = w; v->dsH = h;
    }

    g->ctx->OMSetRenderTargets(1, &rtv, v->ds.dsv);
    const float bg[4] = { 0.11f, 0.12f, 0.14f, 1.0f };
    g->ctx->ClearRenderTargetView(rtv, bg);
    if (v->ds.dsv) g->ctx->ClearDepthStencilView(v->ds.dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);

    D3D11_VIEWPORT vp;
    ZeroMemory(&vp, sizeof(vp));
    vp.Width = (f32)w; vp.Height = (f32)h; vp.MaxDepth = 1.0f;
    g->ctx->RSSetViewports(1, &vp);

    VSC c;
    c.viewProj = cam->viewProj;
    // Key light from above-front-left in world space (Z-up model), so the top surfaces
    // the user will paint are lit.
    Vec3 l = v3(0.35f, 0.82f, 0.45f);
    f32 ll = v3len(l);
    c.pad[0] = l.x / ll; c.pad[1] = l.y / ll; c.pad[2] = l.z / ll; c.pad[3] = 0;
    c.pad[4] = c.pad[5] = c.pad[6] = 0; c.pad[7] = 0;
    // The cbuffer lives on the View (see view_create); creating one per frame would
    // churn a device resource 60 times a second for no reason.
    // IMMUTABLE per frame: the dynamic-upload path was observed to leave the shader
    // reading stale data (projection changes had zero effect on the image). One small
    // buffer per frame is negligible next to a 130k-triangle draw.
    CBuf cbv = cbuf_create_immutable(g, &c, sizeof(VSC));
    CBuf* cb = &cbv;


    PassState ps;
    ZeroMemory(&ps, sizeof(ps));
    // CULL_NONE is mandatory here too, not only in the paint passes (measured 2026-12,
    // bug #15): makeRS leaves FrontCounterClockwise=FALSE, so D3D treats CLOCKWISE-on-screen
    // as the front face, while glTF/OBJ wind CCW around the outward normal (probe_winding:
    // 129824/129839 V-12D tris, 119225/119225 Sherman OBJ tris agree with their normals).
    // Under CULL_BACK every spec-wound face is culled from its own outside: the model
    // renders inside-out (screenshots showed wing rib interiors instead of wing skin), and
    // because BVH picking is two-sided the stroke lands on the near face the user never
    // sees -- the reported "clicked outside, painted inside". probe_cull proves the
    // convention on this driver: rsCull draws 0 px of a spec-front triangle, rsNoCull 465.
    // With CULL_NONE the depth test shows the nearest surface from either side, which is
    // exactly what picking hits: what you see is what you paint.
    ps.rs = g->rsNoCull;
    ps.bs = g->blendNormal;
    ps.ds = g->dsTestLess;        // nearest triangle wins; the airframe is opaque
    ps.vsConst = cb;
    ps.samp = g->samplerLinear;

    UINT off = 0;
    g->ctx->IASetInputLayout(v->shBeauty.layout);
    g->ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    for (u32 i = 0; i < v->tvCount; i++) {
        TargetView& tv = v->tv[i];
        if (!tv.vb.buf || !tv.tex.srv) continue;
        ps.srv = tv.paintSrv ? tv.paintSrv : tv.tex.srv;
        g->ctx->IASetVertexBuffers(0, 1, &tv.vb.buf, &tv.vb.stride, &off);
        gfx_draw(g, &v->shBeauty, &tv.vb, 0, &ps);
    }

    // Untextured parts last: they share the depth buffer, so ordering only matters for
    // the handful of canopy/lamp triangles.
    if (v->flatTris && v->flatVb.buf && v->shFlat.ps) {
        PassState fp;
        ZeroMemory(&fp, sizeof(fp));
        fp.rs = g->rsNoCull;        // these parts are often single-sided shells
        fp.bs = g->blendAlpha;      // glazing and nav lights are translucent
        // No depth WRITE: glass that writes depth would punch a hole in whatever is
        // drawn after it, and these triangles overlap each other heavily.
        fp.ds = g->dsTestLessNoWrite;
        fp.vsConst = cb;
        gfx_draw(g, &v->shFlat, &v->flatVb, 0, &fp);
    }

    ID3D11ShaderResourceView* null0 = 0;
    g->ctx->PSSetShaderResources(0, 1, &null0);
    cbuf_destroy(g, cb);
}
