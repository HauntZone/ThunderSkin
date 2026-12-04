// The paint core: strokes, camouflage, decals, compositing and undo.
//
// Everything here follows what M0 measured, not what a generic texture painter does:
//   - paint rasterizes in UV space with CULLING OFF (culling would drop 87.5% of the
//     atlas because the Y-flip that matches DDS row order also flips winding)
//   - an ownership pass runs first so a stroke on overlapping UVs is deterministic
//     (measured: 207,395/207,395 texels flip without it, 2 with it)
//   - depth is biased by prim id so exact ties never depend on submission order
//   - layer textures are NOT one-per-layer: per target we keep base/paint/camo/decal/
//     composite, because 6 layers x 5 maps x 16.8MB was the memory blowup we moved to
//     native to avoid
//   - alpha of an albedo is War Thunder's camouflage mask, so "paint colour" and
//     "paint mask" are separate modes rather than an afterthought
#ifndef TS_PAINT_H
#define TS_PAINT_H

#include "../core/ts_core.h"
#include "../core/ts_m4.h"
#include "../gfx/ts_d3d.h"
#include "../model/ts_mesh.h"
#include "ts_bvh.h"

#define TS_MAX_DECALS 128

enum TsBlend { TS_BLEND_NORMAL = 0, TS_BLEND_MULTIPLY, TS_BLEND_ADD, TS_BLEND_SCREEN, TS_BLEND_COUNT };

struct Brush {
    f32 radius;         // world units
    f32 hardness;       // 0 soft .. 1 hard edge
    f32 opacity;        // per-stamp alpha
    f32 color[4];       // RGBA as authored (alpha here is the mask value in mask mode)
    bool maskMode;      // write only the alpha channel (WT camouflage mask semantics)
};

struct CamoParams {
    bool visible;
    f32  opacity;
    int  colorCount;              // 2..4
    f32  color[4][4];
    f32  scale;                   // world units per pattern cell
    f32  feather;                 // 0 hard .. 1 very soft
    f32  seed;
    f32  coverage[3];             // thresholds between colours
};

struct Decal {
    bool  used;
    i32   target;                 // which paint target it writes into
    int   shape;                  // index into the built-in shape set, or -1 = imported
    int   texSlot;                // imported texture slot when shape == -1
    M4    xform;                  // decal-local -> world
    f32   sizeW, sizeH;           // world extents
    f32   depth;                  // slab half-thickness along the projection axis
    f32   opacity;
    f32   rotation;               // roll about the projection axis
    TsBlend blend;
    char  name[64];
};

struct TargetPaint {
    u32      target;
    u32      w, h;
    Texture  base;        // imported diffuse, never modified
    Texture  paint;       // colour strokes accumulate here
    Texture  paintMask;   // mask strokes: in War Thunder the albedo alpha IS the
                          // camouflage mask, so it needs its own layer rather than
                          // sharing one with colour
    Texture  camo;        // generated camouflage mask+colour
    Texture  decal;       // generated from the decal list
    Texture  composite;   // what the viewport samples and what export reads
    DepthTarget depth;
    Buffer   vb;          // (pos, uv, primId) corners of this target
    Buffer   ib;          // sequential indices, so strokes can be submitted in any order
    u32      nCorners;
    bool     ready;
};

struct UndoEntry {
    u32  target;
    u32  x, y, w, h;      // dirty rect in texels
    u8*  prev;            // paint texture contents before the operation
    u32  kind;            // 0 = stroke, 1 = camo regen, 2 = decal op
};

struct Painter {
    Gfx*        gfx;
    MeshDB*     mesh;
    BVH         bvh;
    Tri*        tris;
    u32         triCount;

    TargetPaint tp[TS_MAX_TARGETS];
    u32         tpCount;

    Shader      shOwnership, shPaint, shCamo, shDecal, shComposite;
    CBuf        cbScene;      // viewProj + depth remap for the paint passes
    CBuf        cbBrush;      // brush parameters, PS b1, read only by the paint shader
    Texture     shapeTex[8];  // built-in decal shapes (alpha in A)
    u32         shapeCount;

    Brush       brush;
    CamoParams  camo[TS_MAX_TARGETS];
    Decal       decals[TS_MAX_DECALS];
    u32         decalCount;

    i32         activeTarget;
    bool        strokeOpen;
    Vec3        lastWorld;
    f32         lastU, lastV;
    u32         lastTri;      // triangle the last sample hit: gives local texel density
    bool        lastTriValid;
    Hit         lastHit;      // kept for "place decal here" without another raycast
    bool        lastHitValid;

    UndoEntry   undo[128]; u32 undoCount;
    UndoEntry   redo[128]; u32 redoCount;
    Arena       scratch;

    u64         strokesApplied;
    u64         texelsPainted;
};

bool painter_init(Painter* p, Gfx* g, MeshDB* m);
void painter_destroy(Painter* p);

// Builds the triangle array + BVH from the mesh. Separate from init so the cost is
// visible and can be repeated if we ever import a second model.
bool painter_build_picking(Painter* p);

// --- strokes ---------------------------------------------------------------
// Returns false when the ray misses the model or hits untextured geometry.
bool painter_pick(Painter* p, Ray r, Hit* out);
// `viewProj` is needed because the paint rasterizer borrows the camera's depth to
// decide which surface owns a shared texel.
bool painter_stroke_begin(Painter* p, const Hit& h);
bool painter_stroke_move(Painter* p, const M4& viewProj, const Hit& h);   // interpolates between samples
void painter_stroke_end(Painter* p);

// --- history ---------------------------------------------------------------
bool painter_undo(Painter* p);
bool painter_redo(Painter* p);

// --- layers ----------------------------------------------------------------
void painter_set_active_target(Painter* p, u32 target);
void painter_regen_camo(Painter* p, u32 target);
void painter_regen_decals(Painter* p, u32 target);
i32  painter_add_decal(Painter* p, u32 target, int shape, const Hit& placeAt);
bool painter_update_decal(Painter* p, i32 id, const Hit& placeAt);
bool painter_delete_decal(Painter* p, i32 id);
void painter_composite(Painter* p, u32 target);
void painter_composite_all(Painter* p);

// --- readback / export ------------------------------------------------------
// Copies the composited texture out as tightly packed RGBA8. `out` must be w*h*4.
bool painter_readback(Painter* p, u32 target, u8* out);
u32  painter_target_res(Painter* p, u32 target);

const char* painter_shape_name(int shape);

#endif // TS_PAINT_H
