// Triangle picking: ray → triangle, and sphere → candidate triangles.
//
// Hand-written median-split BVH rather than a library: the model is static (verified:
// 0 skins, 0 animations, identity-free but baked node transforms), so one build at
// import time is all we need, and the query shapes we need are exactly two.
//
// Why both queries matter for painting:
//   raycast  -> where did the user click (world point + interpolated UV)
//   sphere   -> which triangles can the brush reach at all. Restricting the paint pass
//               to these is what keeps a stroke from writing through geometry that
//               happens to share UV space but is metres away.
#ifndef TS_BVH_H
#define TS_BVH_H

#include "../core/ts_core.h"
#include "../core/ts_m4.h"

struct Tri {
    Vec3 a, b, c;
    Vec2 uva, uvb, uvc;
    u32  prim;
    i32  target;
};

struct Ray { Vec3 o, d; };

struct BVH {
    Arena   arena;
    Tri*    tris;          // not owned: points into the caller's array
    u32     triCount;

    // nodes: interior stores bounds + split axis + left child; leaf stores a range
    struct Node {
        Vec3 lo, hi;
        // Pre-order allocation makes left == self+1 but right is further away, so both
        // are stored explicitly. right == 0xFFFFFFFF marks a leaf.
        u32  left, right;
        u32  start, count; // leaf range into `order` (interior: count == 0)
    };
    Node* nodes;
    u32   nodeCount;
    u32   nodeCap;
    u32*  order;        // triangle indices, reordered by the build; leaves index into it

    u32   leafTris;        // bucket size
};

// Builds over `tris` (owned memory is allocated internally; freed with bvh_free).
bool bvh_build(BVH* h, const Tri* tris, u32 triCount, u32 leafTris = 8);
void bvh_free(BVH* h);

struct Hit {
    bool hit;
    u32  tri;
    f32  t;
    f32  u, v;             // barycentric of b and c; a-weight = 1-u-v
    Vec3 world;
    Vec2 uv;               // interpolated TEXCOORD_0
    u32  prim;
    i32  target;
};

// Closest hit. `skipUntextured` ignores prims with no paint target.
bool bvh_raycast(const BVH* h, Ray r, f32 maxT, bool skipUntextured, Hit* out);

// All triangles whose bounds come within `radius` of `center`. Writes indices into
// `out` (capacity `outCap`); returns the count (may exceed capacity -> clamped, and
// `outOverflow` is set).
u32 bvh_sphere_query(const BVH* h, Vec3 center, f32 radius, u32* out, u32 outCap, bool* outOverflow);

// Barycentric helpers, shared with the paint code so picking and rasterizing agree.
static inline Vec3 tri_bary(Vec3 p, Vec3 a, Vec3 b, Vec3 c) {
    Vec3 v0 = v3sub(b, a), v1 = v3sub(c, a), v2 = v3sub(p, a);
    f32 d00 = v3dot(v0, v0), d01 = v3dot(v0, v1), d11 = v3dot(v1, v1);
    f32 d20 = v3dot(v2, v0), d21 = v3dot(v2, v1);
    f32 den = d00 * d11 - d01 * d01;
    if (fabsf(den) < 1e-20f) return v3(1, 0, 0);
    f32 v = (d11 * d20 - d01 * d21) / den;
    f32 w = (d00 * d21 - d01 * d20) / den;
    return v3(1 - v - w, v, w);
}

#endif // TS_BVH_H
