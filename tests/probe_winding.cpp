// probe_winding -- measurement-only probe for the "clicked outside, paint landed inside"
// wing report. CPU-only (no D3D), does not touch product code.
//
// The beauty pass renders with rsCull = CULL_BACK and a rasterizer state whose
// FrontCounterClockwise is FALSE (makeRS ZeroMemorys the desc). Under D3D defaults a
// triangle is FRONT when it winds CLOCKWISE on screen, so a triangle is VISIBLE from the
// side its geometric normal (cross(b-a,c-a), RH) points AWAY from -- the exact opposite
// of the glTF/OBJ convention (CCW = front = visible from the normal side).
//
// Consequence per triangle, with n_geo = cross(b-a,c-a) and n_stored = the normal the
// file carried (or, for OBJ without vn, the winding-derived normal the loader computed):
//   dot(n_geo, n_stored) < 0  ->  beauty shows this face from the stored-normal side
//                                 (what the V-12D screenshots verified as "correct")
//   dot(n_geo, n_stored) > 0  ->  beauty CULLS this face from its own normal side:
//                                 looking at the surface from outside, the user sees the
//                                 FAR side of the shell instead, while two-sided BVH
//                                 picking still hits the near face -> a stroke paints
//                                 the (invisible) outside and the mark "appears inside".
//
// Usage: build/probe_winding.exe [model]   (default samples/122_三_机.glb)

#include "../src/core/ts_core.h"
#include "../src/core/ts_m4.h"
#include "../src/model/ts_mesh.h"
#include "../src/paint/ts_bvh.h"   // Ray
#include <stdio.h>
#include <stdlib.h>

// Two-sided Moller-Trumbore, same math as ts_bvh ray_tri.
static bool ray_tri(const Ray& r, Vec3 a, Vec3 b, Vec3 c, f32* outT) {
    Vec3 e1 = v3sub(b, a), e2 = v3sub(c, a);
    Vec3 p = v3cross(r.d, e2);
    f32 det = v3dot(e1, p);
    if (fabsf(det) < 1e-12f) return false;
    f32 inv = 1.0f / det;
    Vec3 s = v3sub(r.o, a);
    f32 u = v3dot(s, p) * inv;
    if (u < -1e-6f || u > 1.0f + 1e-6f) return false;
    Vec3 q = v3cross(s, e1);
    f32 v = v3dot(r.d, q) * inv;
    if (v < -1e-6f || u + v > 1.0f + 1e-6f) return false;
    f32 tt = v3dot(e2, q) * inv;
    if (tt <= 0.0f) return false;
    *outT = tt;
    return true;
}

struct PrimProbe {
    u32 prim;
    u32 tris;
    f32 fracGeoOutward;   // fraction of triangles with dot(n_geo, n_stored) > 0
    f32 bbox[6];
};

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "samples/122_三_机.glb";
    printf("probe_winding: %s\n", path);
    MeshDB m;
    if (!mesh_load_any(&m, path)) { printf("load FAILED\n"); return 1; }

    // ------------------------------------------------------- per-prim winding sign
    // Walk every target's corners once; accumulate per prim.
    static PrimProbe pp[TS_MAX_PRIMS];
    u32 ppn = 0;
    for (u32 i = 0; i < TS_MAX_PRIMS; i++) { pp[i].prim = 0xFFFFFFFFu; pp[i].tris = 0; pp[i].fracGeoOutward = 0; }

    u64 triOutward = 0, triInward = 0;   // model-wide: dot(n_geo, n_stored) > 0 vs <= 0
    for (u32 t = 0; t < m.targetCount; t++) {
        const TargetInfo& ti = m.targets[t];
        for (u32 i = 0; i < ti.triCount; i++) {
            const Corner* c = m.corners + ti.cornerStart + i * 3;
            Vec3 ng = v3cross(v3sub(c[1].pos, c[0].pos), v3sub(c[2].pos, c[0].pos));
            Vec3 ns = v3((c[0].nrm.x + c[1].nrm.x + c[2].nrm.x) / 3.0f,
                         (c[0].nrm.y + c[1].nrm.y + c[2].nrm.y) / 3.0f,
                         (c[0].nrm.z + c[1].nrm.z + c[2].nrm.z) / 3.0f);
            bool outward = v3dot(ng, ns) > 0.0f;   // winding agrees with normals (spec)
            if (outward) triOutward++; else triInward++;

            u32 k = 0;
            for (; k < ppn; k++) if (pp[k].prim == c->prim) break;
            if (k == ppn && ppn < TS_MAX_PRIMS) {
                ppn++;
                pp[k].prim = c->prim; pp[k].tris = 0; pp[k].fracGeoOutward = 0;
                for (int a = 0; a < 3; a++) { pp[k].bbox[a] = 1e30f; pp[k].bbox[3 + a] = -1e30f; }
            }
            if (k < ppn) {
                PrimProbe& q = pp[k];
                q.tris++;
                if (outward) q.fracGeoOutward += 1.0f;
                for (int v = 0; v < 3; v++) {
                    f32 p[3] = { c[v].pos.x, c[v].pos.y, c[v].pos.z };
                    for (int a = 0; a < 3; a++) {
                        if (p[a] < q.bbox[a]) q.bbox[a] = p[a];
                        if (p[a] > q.bbox[3 + a]) q.bbox[3 + a] = p[a];
                    }
                }
            }
        }
    }
    for (u32 k = 0; k < ppn; k++) if (pp[k].tris) pp[k].fracGeoOutward /= (f32)pp[k].tris;

    printf("\n== model-wide winding vs stored normals ==\n");
    printf("tris with winding agreeing with normals (spec CCW-out, dot>0): %llu\n",
           (unsigned long long)triOutward);
    printf("tris with winding opposite  to normals (dot<=0):               %llu\n",
           (unsigned long long)triInward);
    printf("=> with FrontCounterClockwise=FALSE + CULL_BACK, the %s convention renders\n"
           "   OUTSIDE-IN: those faces are culled from their own normal side.\n",
           triOutward > triInward ? "MINORITY" : "MAJORITY(minority side)");

    // Per-prim table, sorted by target. Flag prims that deviate from the model majority.
    bool majorityOutward = triOutward > triInward;
    printf("\n== per-prim (target, prim, node, tris, frac dot>0, bbox, DEVIANT?) ==\n");
    for (u32 t = 0; t < m.targetCount; t++) {
        for (u32 k = 0; k < ppn; k++) {
            u32 pi = pp[k].prim;
            if (pi >= m.primCount || m.prims[pi].target != (i32)t || !pp[k].tris) continue;
            const PrimInfo& pr = m.prims[pi];
            const NodeInfo& nd = (pr.node >= 0 && (u32)pr.node < m.nodeCount) ? m.nodes[pr.node] : m.nodes[0];
            bool deviant = majorityOutward ? (pp[k].fracGeoOutward < 0.5f) : (pp[k].fracGeoOutward > 0.5f);
            printf("tgt %2u prim %3u %-28s tris %6u frac_out %5.2f x[%6.2f,%6.2f] y[%5.2f,%5.2f] z[%6.2f,%6.2f]%s\n",
                   t, pi, nd.name, pp[k].tris, pp[k].fracGeoOutward,
                   pp[k].bbox[0], pp[k].bbox[3], pp[k].bbox[1], pp[k].bbox[4], pp[k].bbox[2], pp[k].bbox[5],
                   deviant ? "   <<< DEVIANT (renders inside-out vs the rest)" : "");
        }
    }

    // ------------------------------------------------------- ray visibility probe
    // Fire rays at every prim bbox centre from +Y (above) and -Y (below) and report,
    // for the NEAREST hit: does the beauty pass actually show this face from that side?
    // Visible-from-eye  <=>  dot(n_geo, toEye) < 0   (D3D keeps screen-CW = the -n_geo side).
    printf("\n== ray probe: nearest hit from above/below, beauty-visible? ==\n");
    for (u32 k = 0; k < ppn && k < 400; k++) {
        u32 pi = pp[k].prim;
        if (pi >= m.primCount || !pp[k].tris) continue;
        const PrimInfo& pr = m.prims[pi];
        if (pr.target < 0) continue;
        f32 cx = (pp[k].bbox[0] + pp[k].bbox[3]) * 0.5f;
        f32 cy = (pp[k].bbox[1] + pp[k].bbox[4]) * 0.5f;
        f32 cz = (pp[k].bbox[2] + pp[k].bbox[5]) * 0.5f;
        for (int dir = 0; dir < 2; dir++) {
            f32 sy = dir ? -1.0f : 1.0f;                 // start above (dir 0) or below
            Ray r; r.o = v3(cx, cy + sy * 50.0f, cz); r.d = v3(0, -sy, 0);
            f32 bestT = 1e30f; u32 bestTri = 0xFFFFFFFFu; i32 bestTarget = -1; Vec3 bestNg = v3(0,0,0);
            for (u32 t = 0; t < m.targetCount; t++) {
                const TargetInfo& ti = m.targets[t];
                for (u32 i = 0; i < ti.triCount; i++) {
                    const Corner* c = m.corners + ti.cornerStart + i * 3;
                    f32 tt;
                    if (ray_tri(r, c[0].pos, c[1].pos, c[2].pos, &tt) && tt < bestT) {
                        bestT = tt; bestTri = i; bestTarget = (i32)t;
                        bestNg = v3cross(v3sub(c[1].pos, c[0].pos), v3sub(c[2].pos, c[0].pos));
                        u32 bprim = c[0].prim;
                        bestTri = bprim;   // report the prim, more useful than the local tri
                    }
                }
            }
            if (bestTarget < 0) continue;
            // toEye = -r.d ; visible when n_geo points AWAY from the eye.
            Vec3 toEye = v3(-r.d.x, -r.d.y, -r.d.z);
            bool visible = v3dot(bestNg, toEye) < 0.0f;
            const NodeInfo& nd = (m.prims[bestTri].node >= 0 && (u32)m.prims[bestTri].node < m.nodeCount)
                                     ? m.nodes[m.prims[bestTri].node] : m.nodes[0];
            printf("prim %3u (%-20s) from %s: nearest = prim %3u %-20s t=%6.2f  beauty shows it: %s\n",
                   pi, m.nodes[(pr.node >= 0 && (u32)pr.node < m.nodeCount) ? pr.node : 0].name,
                   dir ? "BELOW" : "ABOVE", bestTri, nd.name, bestT,
                   visible ? "YES" : "NO -- CULLED, user sees the FAR side instead");
        }
    }

    // ------------------------------------------------------- UV sharing per target
    printf("\n== UV texel sharing (512x512 raster of each target, prim pairs) ==\n");
    const u32 R = 512;
    u16* first = (u16*)malloc(sizeof(u16) * R * R);
    u16* second = (u16*)malloc(sizeof(u16) * R * R);
    for (u32 t = 0; t < m.targetCount; t++) {
        const TargetInfo& ti = m.targets[t];
        if (!ti.triCount) continue;
        for (u32 i = 0; i < R * R; i++) { first[i] = 0xFFFF; second[i] = 0xFFFF; }
        u64 covered = 0, shared = 0;
        for (u32 i = 0; i < ti.triCount; i++) {
            const Corner* c = m.corners + ti.cornerStart + i * 3;
            u16 pr = (u16)c->prim;
            f32 x0 = c[0].uv.x * R, y0 = c[0].uv.y * R;
            f32 x1 = c[1].uv.x * R, y1 = c[1].uv.y * R;
            f32 x2 = c[2].uv.x * R, y2 = c[2].uv.y * R;
            f32 lo = fminf(x0, fminf(x1, x2)), hi = fmaxf(x0, fmaxf(x1, x2));
            f32 tb = fminf(y0, fminf(y1, y2)), bb = fmaxf(y0, fmaxf(y1, y2));
            int ix0 = (int)fmaxf(0, floorf(lo)), ix1 = (int)fminf((f32)R - 1, ceilf(hi));
            int iy0 = (int)fmaxf(0, floorf(tb)), iy1 = (int)fminf((f32)R - 1, ceilf(bb));
            if (ix1 - ix0 > 600 || iy1 - iy0 > 600) continue;   // guard degenerate huge boxes
            f32 d = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
            if (fabsf(d) < 1e-9f) continue;
            for (int y = iy0; y <= iy1; y++) {
                for (int x = ix0; x <= ix1; x++) {
                    f32 px = x + 0.5f, py = y + 0.5f;
                    f32 w1 = ((x1 - x0) * (py - y0) - (px - x0) * (y1 - y0)) / d;
                    f32 w2 = ((px - x0) * (y2 - y0) - (x2 - x0) * (py - y0)) / d;
                    if (w1 < 0 || w2 < 0 || w1 + w2 > 1) continue;
                    u32 idx = (u32)y * R + (u32)x;
                    if (first[idx] == 0xFFFF) { first[idx] = pr; covered++; }
                    else if (first[idx] != pr && second[idx] == 0xFFFF) { second[idx] = pr; shared++; }
                    else if (second[idx] != 0xFFFF && second[idx] != pr) second[idx] = pr; // 3+ prims
                }
            }
        }
        printf("target %2u (%s): covered %llu/%u texels (%.1f%%), shared by 2+ prims %llu (%.1f%% of covered)\n",
               t, ti.mtlName[0] ? ti.mtlName : ti.texName,
               (unsigned long long)covered, R * R, 100.0 * covered / (R * R),
               (unsigned long long)shared, covered ? 100.0 * shared / covered : 0.0);
    }
    free(first); free(second);
    mesh_free(&m);
    return 0;
}
