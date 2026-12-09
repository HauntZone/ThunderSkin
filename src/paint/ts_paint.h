// The paint core: strokes, camouflage, the decal brush, compositing and undo.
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

#define TS_MAX_CUSTOM_DECALS 8
#define TS_MAX_LAYERS 8       // user paint layers per target (PS-style stack, bottom=0)

enum TsBlend { TS_BLEND_NORMAL = 0, TS_BLEND_MULTIPLY, TS_BLEND_ADD, TS_BLEND_SCREEN, TS_BLEND_COUNT };

// Brush modes. MASK writes only alpha (in War Thunder the albedo alpha IS the camo
// mask); DECAL turns the brush into a stamp: the tip image (built-in shape or imported
// texture) is projected onto the surface under the cursor at every stamp interval,
// which is what replaced the old "place decal object" paradigm -- a brush follows the
// cursor, so placement can never be ambiguous again.
enum { TS_BRUSH_COLOUR = 0, TS_BRUSH_MASK = 1, TS_BRUSH_DECAL = 2 };

struct Brush {
    f32 radius;         // world units
    f32 hardness;       // 0 soft .. 1 hard edge
    f32 opacity;        // per-stamp alpha
    f32 color[4];       // RGBA as authored (alpha here is the mask value in mask mode)
    int mode;           // TS_BRUSH_*
    int decalShape;     // tip in DECAL mode: built-in shape index, or -1 = custom image
    int decalSlot;      // customTex slot when decalShape == -1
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

struct TargetPaint {
    u32      target;
    u32      w, h;              // atlas resolution: base/paint/paintMask/camo live here
    u32      dw, dh;            // layer/composite resolution = w,h * supersample K: colour
                                // AND decal stamps rasterise here, so an imported tip gets
                                // K times more texels to land on -- the fix for "the stamp
                                // is pixel-starved" when the footprint exceeds the source.
    Texture  base;        // imported diffuse, never modified
    // PS-style layer stack: colour strokes AND decal stamps both rasterise into the
    // ACTIVE layer, at dw x dh so an imported tip keeps its texels (the old separate
    // decal layer is gone -- hiding/opacity/undo now apply to decals too). In War
    // Thunder the albedo alpha IS the camouflage mask, so mask stays its own layer.
    Texture  layer[TS_MAX_LAYERS];
    u32      layerCount;
    i32      activeLayer;
    f32      layerOpacity[TS_MAX_LAYERS];
    bool     layerVisible[TS_MAX_LAYERS];
    Texture  paintMask;   // mask strokes: in War Thunder the albedo alpha IS the
                          // camouflage mask, so it needs its own layer rather than
                          // sharing one with colour
    Texture  camo;        // generated camouflage mask+colour
    Texture  composite;   // what the viewport samples; dw x dh; export downsamples to w x h
    DepthTarget depth;    // ownership depth for the decal/stamp passes, dw x dh
    Buffer   vb;          // (pos, uv, primId) corners of this target
    Buffer   ib;          // sequential indices, so strokes can be submitted in any order
    u32      nCorners;
    bool     ready;
    bool     dirty;       // any stroke/camo/decal wrote here; an untouched target keeps
                          // the byte-identical export promise even at supersample K>1

    // --- stroke amortisation (ts_paint.cpp) ---------------------------------
    // The ownership depth map depends only on (geometry, camera, viewport size), and
    // the camera cannot orbit while LMB is held. Recomputing it per stamp was the
    // stroke-cost driver that dropped fps and thinned samples into gaps; it also ran
    // with the PREVIOUS stamp's scissor rect still set, so the new stamp's region kept
    // cleared depth (1.0) and LESS_EQUAL let far-side surfaces paint through shared
    // UVs. Cache it: valid until viewProj or the layer kind changes.
    bool     ownValid;
    u32      ownKind;     // 0 = atlas-res viewport (paint/mask/camo), 1 = decal-res
    M4       ownVP;
    bool     sceneValid;  // dScale/dBias cache for fill_scene, keyed on viewProj
    M4       sceneVP;
    f32      dScale, dBias;
};

struct UndoEntry {
    u32  target;
    u32  x, y, w, h;      // dirty rect in texels
    u8*  prev;            // paint texture contents before the operation
    u32  kind;            // TS_BRUSH_* mode whose layer this snapshot restores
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
    u8*         shapePx[8];   // CPU copies: the decal stamp rasterises on the CPU now
    u32         shapeCount;
    // User-imported decal images (png/jpg/tga/bmp via stb). A decal with shape == -1
    // samples customTex[texSlot] instead of a built-in shape.
    Texture     customTex[TS_MAX_CUSTOM_DECALS];
    u8*         customPx[TS_MAX_CUSTOM_DECALS];
    char        customName[TS_MAX_CUSTOM_DECALS][64];
    u32         customW[TS_MAX_CUSTOM_DECALS], customH[TS_MAX_CUSTOM_DECALS];
    u32         customCount;

    Brush       brush;
    CamoParams  camo[TS_MAX_TARGETS];

    i32         activeTarget;
    u32         decalResK;      // decal/composite supersample factor (1, 2 or 4)
    bool        strokeOpen;
    u32         liveDirtyMask;  // targets stamped since the last painter_stroke_live():
                                // the viewport samples `composite`, and composite only
                                // refreshed at stroke_end -- so a drag showed NOTHING
                                // until release (the 2026-12 "落笔没效果，抬笔才出现"
                                // report). Live strokes must composite per frame.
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
// Decal-layer supersample factor (1/2/4; each target caps so the layer edge stays
// <= 4096). Switching mid-session rebuilds decal/composite/depth, drops decal stamps
// and clears undo (paint/camo/base survive). Must be called before
// painter_build_picking to take effect without a rebuild.
u32 painter_set_decal_res(Painter* p, u32 k);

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
// Composite every target stamped since the last call. The windowed loop must run this
// each frame a stroke is open, or the drag is invisible until stroke_end.
void painter_stroke_live(Painter* p);
void painter_stroke_end(Painter* p);

// --- layers (PS-style stack per paint target) -------------------------------
// Layer 0 always exists. Adding caps at TS_MAX_LAYERS; deleting shifts the layers
// above down and CLEARS undo/redo (snapshots point at layer slots). Returns the new
// layer index, or -1 when full / unknown target.
i32  painter_layer_add(Painter* p, u32 target);
bool painter_layer_delete(Painter* p, u32 target, i32 idx);
void painter_layer_set_active(Painter* p, u32 target, i32 idx);
void painter_layer_set_opacity(Painter* p, u32 target, i32 idx, f32 op);
void painter_layer_set_visible(Painter* p, u32 target, i32 idx, bool vis);

// --- history ---------------------------------------------------------------
bool painter_undo(Painter* p);
bool painter_redo(Painter* p);

// --- layers ----------------------------------------------------------------
void painter_set_active_target(Painter* p, u32 target);
// `viewProj` is the CURRENT camera: the ownership pass that makes overlapping UVs
// deterministic must measure depth from the side the user is looking at. An identity
// matrix degenerates "nearest" into "smallest world Z", which handed shared texels to
// whichever surface sits farthest aft (bug #17).
void painter_regen_camo(Painter* p, u32 target, const M4& viewProj);
// Loads png/jpg/tga/bmp from disk into a decal-brush tip slot; returns the slot or -1.
// `resampleEdge` = 0 keeps the file's native size; otherwise the longer edge is
// bilinearly resampled to it before the mip chain is built.
i32  painter_import_decal_tex(Painter* p, const char* pathUtf8, u32 resampleEdge);
void painter_composite(Painter* p, u32 target);
void painter_composite_all(Painter* p);

// --- readback / export ------------------------------------------------------
// Copies the composited texture out as tightly packed RGBA8. `out` must be w*h*4.
bool painter_readback(Painter* p, u32 target, u8* out);
u32  painter_target_res(Painter* p, u32 target);

const char* painter_shape_name(int shape);

#endif // TS_PAINT_H
