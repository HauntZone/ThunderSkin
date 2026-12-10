// Model import from gamemodels3d exports into a corner-split mesh grouped by
// *paint target* (one per distinct diffuse texture), not per node.
//
// Formats (measured on the same-source V-12D exports, see docs/M0-results.md):
//   .glb   -- primary; textures live in the bin chunk.
//   .gltf  -- same loader (cgltf parses JSON); external .bin + image files by uri.
//   .obj   -- +.mtl + textures/ folder. Positions are world-baked and agree with the
//             GLB per part; NO vertex normals (computed per face); the exporter writes
//             v in [-1,0] (bottom-up flipped), normalized to our top-down convention.
//   .stl   -- REFUSED: triangle soup with no UVs and no materials, so it can never
//             produce a paint target. Not a missing feature, a missing dimension.
//
// Measured on the former V-12D sample: 79 primitives but only 5 textured material
// slots. Painting targets are therefore the textures, and a single texture is
// commonly shared by dozens of primitives (60,647 triangles live on tex0). The
// current sample (122_三_机, 14 targets / 91 prims) adds the reverse hazard: TWO
// .mtl material names can reference the SAME baseColor image -- targets group by
// image, never by material name, in either loader.
//
// The GLB stores every face corner as its own vertex (622,432 stored vs 396,471
// referenced), so no welding is needed to look up UVs -- but it does mean ~36%
// of the stored vertices are never indexed. We emit only referenced corners.
#ifndef TS_MESH_H
#define TS_MESH_H

#include "../core/ts_core.h"
#include "../core/ts_m4.h"

#define TS_MAX_TARGETS 16
#define TS_MAX_PRIMS   512

// One vertex per face corner: no sharing, which matches how the file is authored.
struct Corner {
    Vec3 pos;
    Vec3 nrm;
    Vec2 uv;
    u32  prim;      // index into MeshDB::prims
    u32  _pad;
};

struct PrimInfo {
    u32 triStart;    // first triangle index (triangle i uses corners 3i..3i+2)
    u32 triCount;
    i32 material;    // glTF material index, -1 if none
    i32 target;      // paint target this prim rasterizes into, -1 if untextured
    i32 node;        // index into MeshDB::nodes
    f32 color[4];    // base color factor, used for prims that have no diffuse texture
                     // (canopy glass, lamps). Without these the airframe reads as missing
                     // its cockpit: they are real geometry, just not paintable.
    // World transform for this primitive. The GLB stores each articulated part as its
    // own node with a matrix (e.g. vehicle#flap9_r is rotated + offset); ignoring them
    // collapses every part onto its local origin, which is what the first M1 screenshot
    // showed. Positions and normals are baked through this at import.
    M4  xform;
};

struct NodeInfo {
    char  name[96];
    bool  isPart;    // name contains "vehicle#<part>"
    char  part[64];  // the "<part>" piece when isPart
};

// A paint target = one texture atlas that strokes write into.
struct TargetInfo {
    u32  res;              // width (assumed square-ish; h below)
    u32  h;
    u32  triStart;         // triangles regrouped by target
    u32  triCount;
    u32  cornerStart;      // corners regrouped by target (3 per tri)
    i32  imageIndex;       // glTF image index, -1 unknown
    const u8* imgMem;      // encoded jpg/png bytes inside the GLB bin chunk
    u32  imgSize;
    char texName[128];     // source image name if the exporter kept one
    char mtlName[64];
};

struct MeshDB {
    Arena    arena;
    Corner*  corners;      // regrouped so each target's triangles are contiguous
    u32      cornerCount;
    Corner*  flat;         // untextured prims: visible but not paintable
    u32      flatCount;
    u32      flatTris;
    u32      flatPrims;
    u32*     indices;      // 0..cornerCount-1 after regrouping
    u32      triTotal;

    PrimInfo prims[TS_MAX_PRIMS];
    u32      primCount;
    u32      triAuthored;   // every triangle in the file, textured or not

    TargetInfo targets[TS_MAX_TARGETS];
    u32      targetCount;

    NodeInfo nodes[256];
    u32      nodeCount;

    u32      storedVerts;      // as authored in the file
    u32      referencedVerts;  // corners actually emitted
    f64      bbox[6];
};

bool mesh_load_glb(MeshDB* m, const char* path);
// Loads .glb/.gltf via cgltf, .obj via the Wavefront importer below; refuses .stl with
// an explicit reason. Everything else (UI, --load, selftest) should call this.
bool mesh_load_any(MeshDB* m, const char* path);
bool mesh_load_obj(MeshDB* m, const char* path);
void mesh_free(MeshDB* m);

// Reports the number of distinct paint targets, largest resolution, and the
// per-target triangle counts -- the numbers the plan's M0 assertions check.
void mesh_report(const MeshDB* m);

// Sum of triangles per target, and (for a given target) how many of its
// triangles come from *different* primitives sharing an overlapping texel.
u32 mesh_target_tri_count(const MeshDB* m, u32 target);

#endif // TS_MESH_H
