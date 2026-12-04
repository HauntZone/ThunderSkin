// 4x4 float math, ROW-MAJOR storage: m[row*4 + col].
//
// This matches what HLSL does when a float4x4 is uploaded into a constant buffer and
// used as mul(vector, matrix). Getting this backwards does not crash -- it silently
// feeds the rasterizer a transposed matrix, so only the depth range is wrong and you
// get "almost nothing renders" instead of an error. (That is exactly the bug this
// comment exists for; spike4 reported 427 covered texels where spike1 measured 3.24M.)
//
// Right-handed, D3D depth range [0,1].
#ifndef TS_M4_H
#define TS_M4_H

#include "ts_core.h"
#include <math.h>

struct M4 { f32 m[16]; };   // m[row*4 + col]

static inline M4 m4ident() {
    M4 r; ZeroMemory(&r, sizeof(r));
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
    return r;
}

static inline M4 m4mul(M4 a, M4 b) {
    M4 r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            f32 s = 0;
            for (int k = 0; k < 4; k++) s += a.m[i * 4 + k] * b.m[k * 4 + j];
            r.m[i * 4 + j] = s;
        }
    return r;
}

// Row-vector transform: v' = v * M.
static inline Vec4 m4xform(M4 a, f32 x, f32 y, f32 z, f32 w) {
    Vec4 o;
    o.x = a.m[0] * x + a.m[4] * y + a.m[8]  * z + a.m[12] * w;
    o.y = a.m[1] * x + a.m[5] * y + a.m[9]  * z + a.m[13] * w;
    o.z = a.m[2] * x + a.m[6] * y + a.m[10] * z + a.m[14] * w;
    o.w = a.m[3] * x + a.m[7] * y + a.m[11] * z + a.m[15] * w;
    return o;
}

static inline Vec3 m4point(M4 a, Vec3 p) {
    Vec4 q = m4xform(a, p.x, p.y, p.z, 1.0f);
    return v3(q.x, q.y, q.z);
}

// Rows are the camera basis vectors; last row carries the negative eye projection.
static inline M4 m4lookAt(Vec3 eye, Vec3 at, Vec3 up) {
    Vec3 z = v3sub(eye, at);                      // RH: camera looks down -z
    f32 zl = v3len(z); if (zl < 1e-6f) zl = 1.0f;
    z.x /= zl; z.y /= zl; z.z /= zl;
    Vec3 x = v3cross(up, z);
    f32 xl = v3len(x);
    if (xl < 1e-6f) { x = v3(1, 0, 0); xl = 1.0f; }
    x.x /= xl; x.y /= xl; x.z /= xl;
    Vec3 y = v3cross(z, x);

    M4 r; ZeroMemory(&r, sizeof(r));
    r.m[0] = x.x; r.m[1] = y.x; r.m[2] = z.x; r.m[3] = 0;
    r.m[4] = x.y; r.m[5] = y.y; r.m[6] = z.y; r.m[7] = 0;
    r.m[8] = x.z; r.m[9] = y.z; r.m[10] = z.z; r.m[11] = 0;
    r.m[12] = -v3dot(x, eye); r.m[13] = -v3dot(y, eye); r.m[14] = -v3dot(z, eye); r.m[15] = 1;
    return r;
}

// RH perspective mapping z in [zn, zf] to depth [0,1].
static inline M4 m4perspective(f32 fovYRad, f32 aspect, f32 zn, f32 zf) {
    f32 y = 1.0f / tanf(fovYRad * 0.5f);
    M4 r; ZeroMemory(&r, sizeof(r));
    r.m[0] = y / aspect;
    r.m[5] = y;
    r.m[10] = zf / (zn - zf);
    r.m[11] = -1.0f;                    // row 2, col 3 -> w = -z_view
    r.m[14] = zn * zf / (zn - zf);      // row 3, col 2
    return r;
}

#endif // TS_M4_H
