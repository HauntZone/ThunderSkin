// Viewport: orbit/pan camera + the beauty pass that draws the loaded vehicle with its
// own diffuse textures. This is the "can I actually see the model" milestone; the paint
// passes live in src/paint and render into the same textures this pass samples.
#ifndef TS_VIEW_H
#define TS_VIEW_H

#include "../core/ts_core.h"
#include "../core/ts_m4.h"
#include "ts_d3d.h"
#include "../model/ts_mesh.h"
#include "../paint/ts_bvh.h"   // Ray

struct Camera {
    Vec3 target;
    f32  yaw, pitch, dist;
    f32  fov;
    // Framing baseline, captured by cam_init from the model bbox: the anchor a pan is
    // measured against (the clamp that keeps the vehicle inside the frame is expressed as
    // an offset from it, and it scales with the zoom rather than with a fixed world
    // distance -- "30 units" would be a wall on a Sherman and a joke on a 64x256 lamp
    // atlas), and the state "reset view" returns to, because reloading the model to
    // recentre is not a fix.
    Vec3 home;
    f32  homeDist, homeYaw, homePitch;
    M4   view, proj, viewProj;
    Vec3 eye;
};

void cam_init(Camera* c, const MeshDB* m);
void cam_orbit(Camera* c, i32 dx, i32 dy, i32 wheel);
// Slides the camera sideways/up in its own view plane, i.e. "move what is under the
// cursor", without changing the look direction or the zoom. `dx/dy` are mouse PIXEL
// deltas and `vpW/vpH` the viewport in pixels, because the only scale that feels right
// to a hand dragging a model is 1:1 with the screen. The offset is clamped to the visible
// half-extent, so the vehicle can reach the edge of the frame but never leave it.
void cam_pan(Camera* c, i32 dx, i32 dy, u32 vpW, u32 vpH);
// Undo every orbit/pan/zoom back to the framing cam_init computed.
void cam_reset(Camera* c);
void cam_update(Camera* c, f32 aspect);

// Mouse pixel -> world ray. Built from the camera basis rather than by inverting the
// projection: fewer moving parts, and it stays correct if the projection changes.
void cam_ray(const Camera* c, f32 aspect, i32 px, i32 py, u32 w, u32 h, Ray* out);

// One GPU-side paint target: its corners as a vertex buffer, plus its diffuse texture.
struct TargetView {
    u32     target;    // index into MeshDB::targets
    Buffer  vb;
    Texture tex;
    // When painting is active, the viewport samples the painter's composited texture
    // instead of the imported copy -- otherwise strokes would be invisible.
    ID3D11ShaderResourceView* paintSrv;
    u32     tris;
};

struct View {
    Gfx*         gfx;
    Shader       shBeauty;
    TargetView*  tv;
    u32          tvCount;
    CBuf         cb;      // per-frame view constants (see view_render: now immutable/frame)
    Shader       shFlat;  // untextured geometry: canopy glass, lamps -- visible, not paintable
    Buffer       flatVb;
    u32          flatTris;
    DepthTarget  ds;      // REQUIRED: without a depth buffer the 130k triangles simply
                          // overwrite each other in submission order and the airframe
                          // reads as shredded panels (verified by screenshot)
    u32          dsW, dsH;
};

bool view_create(View* v, Gfx* g, MeshDB* m);
void view_destroy(View* v);

// Renders into whatever RTV is bound by the caller (swapchain backbuffer, or an
// offscreen texture for --screenshot). Clears first.
void view_render(View* v, const Camera* cam, ID3D11RenderTargetView* rtv, u32 w, u32 h);

#endif // TS_VIEW_H
