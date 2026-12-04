#include "ts_bvh.h"

// Median-split BVH over triangle centroid bounds. Build reorders h->order in place, so
// a leaf's triangles are contiguous there. Interior nodes are pre-order allocated:
// children are left = self+1 and right = returned index, which is what rec_build gives us.

static bool node_grow(BVH* h) {
    if (h->nodeCount < h->nodeCap) return true;
    u32 nc = h->nodeCap ? h->nodeCap * 2 : 512;
    BVH::Node* nn = (BVH::Node*)arena_push(&h->arena, sizeof(BVH::Node) * nc);
    if (!nn) return false;
    if (h->nodeCount) memcpy(nn, h->nodes, sizeof(BVH::Node) * h->nodeCount);
    h->nodes = nn;
    h->nodeCap = nc;
    return true;
}

static void tri_bounds(const Tri& t, Vec3* lo, Vec3* hi) {
    *lo = v3(fminf(t.a.x, fminf(t.b.x, t.c.x)), fminf(t.a.y, fminf(t.b.y, t.c.y)),
             fminf(t.a.z, fminf(t.b.z, t.c.z)));
    *hi = v3(fmaxf(t.a.x, fmaxf(t.b.x, t.c.x)), fmaxf(t.a.y, fmaxf(t.b.y, t.c.y)),
             fmaxf(t.a.z, fmaxf(t.b.z, t.c.z)));
}

static void centroid(const Tri& t, Vec3* c) {
    c->x = (t.a.x + t.b.x + t.c.x) * (1.0f / 3.0f);
    c->y = (t.a.y + t.b.y + t.c.y) * (1.0f / 3.0f);
    c->z = (t.a.z + t.b.z + t.c.z) * (1.0f / 3.0f);
}

static u32 rec_build(BVH* h, u32 start, u32 count) {
    u32 self = h->nodeCount++;
    BVH::Node* n = &h->nodes[self];

    Vec3 lo = { 1e30f, 1e30f, 1e30f }, hi = { -1e30f, -1e30f, -1e30f };
    Vec3 csum = { 0, 0, 0 };
    for (u32 i = 0; i < count; i++) {
        Vec3 l, g, c;
        const Tri& t = h->tris[h->order[start + i]];
        tri_bounds(t, &l, &g);
        centroid(t, &c);
        lo.x = fminf(lo.x, l.x); lo.y = fminf(lo.y, l.y); lo.z = fminf(lo.z, l.z);
        hi.x = fmaxf(hi.x, g.x); hi.y = fmaxf(hi.y, g.y); hi.z = fmaxf(hi.z, g.z);
        csum.x += c.x; csum.y += c.y; csum.z += c.z;
    }
    n->lo = lo; n->hi = hi;
    n->start = start; n->count = count;
    n->left = n->right = 0xFFFFFFFFu;

    if (count <= h->leafTris) return self;

    f32 ext[3] = { hi.x - lo.x, hi.y - lo.y, hi.z - lo.z };
    int axis = (ext[0] >= ext[1] && ext[0] >= ext[2]) ? 0 : (ext[1] >= ext[2] ? 1 : 2);
    f32 mid = (&csum.x)[axis] / (f32)count;

    u32 l = start, r = start + count;
    while (l < r) {
        Vec3 c;
        centroid(h->tris[h->order[l]], &c);
        if ((&c.x)[axis] < mid) l++;
        else { r--; u32 tmp = h->order[l]; h->order[l] = h->order[r]; h->order[r] = tmp; }
    }
    if (l == start || l == start + count) l = start + count / 2;   // guard degenerate split

    if (!node_grow(h)) return self;
    u32 left = rec_build(h, start, l - start);
    if (!node_grow(h)) return self;
    u32 right = rec_build(h, l, start + count - l);
    h->nodes[self].left = left;
    h->nodes[self].right = right;
    h->nodes[self].count = 0;        // marks interior
    return self;
}

bool bvh_build(BVH* h, const Tri* tris, u32 triCount, u32 leafTris) {
    ZeroMemory(h, sizeof(*h));
    arena_init(&h->arena, 64u << 20);
    h->tris = (Tri*)tris;
    h->triCount = triCount;
    h->leafTris = leafTris ? leafTris : 8;
    if (!triCount) return true;

    h->order = (u32*)arena_push(&h->arena, sizeof(u32) * triCount);
    if (!h->order) return false;
    for (u32 i = 0; i < triCount; i++) h->order[i] = i;

    node_grow(h);
    rec_build(h, 0, triCount);
    ts_log(TS_LOG_INFO, "bvh: %u tris / %u nodes", triCount, h->nodeCount);
    return true;
}

void bvh_free(BVH* h) { arena_free(&h->arena); ZeroMemory(h, sizeof(*h)); }

// ------------------------------------------------------------------ ray cast

static bool ray_tri(const Ray& r, const Tri& t, f32* outT, f32* outU, f32* outV) {
    Vec3 e1 = v3sub(t.b, t.a), e2 = v3sub(t.c, t.a);
    Vec3 p = v3cross(r.d, e2);
    f32 det = v3dot(e1, p);
    if (fabsf(det) < 1e-12f) return false;
    f32 inv = 1.0f / det;
    Vec3 s = v3sub(r.o, t.a);
    f32 u = v3dot(s, p) * inv;
    if (u < -1e-6f || u > 1.0f + 1e-6f) return false;
    Vec3 q = v3cross(s, e1);
    f32 v = v3dot(r.d, q) * inv;
    if (v < -1e-6f || u + v > 1.0f + 1e-6f) return false;
    f32 tt = v3dot(e2, q) * inv;
    if (tt <= 0.0f) return false;
    *outT = tt; *outU = u; *outV = v;
    return true;
}

static inline bool box_hit(const BVH::Node& n, const Ray& r, f32 maxT) {
    f32 t1x = (n.lo.x - r.o.x) / r.d.x, t2x = (n.hi.x - r.o.x) / r.d.x;
    f32 t1y = (n.lo.y - r.o.y) / r.d.y, t2y = (n.hi.y - r.o.y) / r.d.y;
    f32 t1z = (n.lo.z - r.o.z) / r.d.z, t2z = (n.hi.z - r.o.z) / r.d.z;
    f32 tmin = fmaxf(fmaxf(fminf(t1x, t2x), fminf(t1y, t2y)), fminf(t1z, t2z));
    f32 tmax = fminf(fminf(fmaxf(t1x, t2x), fmaxf(t1y, t2y)), fmaxf(t1z, t2z));
    return !(tmax < 0.0f || tmin > tmax || tmin > maxT);
}

bool bvh_raycast(const BVH* h, Ray r, f32 maxT, bool skipUntextured, Hit* out) {
    ZeroMemory(out, sizeof(*out));
    out->t = 1e30f;
    if (!h->nodeCount) return false;

    u32 stack[96]; u32 sp = 0;
    stack[sp++] = 0;
    while (sp) {
        u32 ni = stack[--sp];
        const BVH::Node& n = h->nodes[ni];
        if (!box_hit(n, r, maxT)) continue;
        if (n.right == 0xFFFFFFFFu) {                      // leaf
            for (u32 i = 0; i < n.count; i++) {
                u32 ti = h->order[n.start + i];
                const Tri& t = h->tris[ti];
                if (skipUntextured && t.target < 0) continue;
                f32 tt, u, v;
                if (ray_tri(r, t, &tt, &u, &v) && tt < out->t) {
                    out->hit = true; out->t = tt; out->tri = ti; out->u = u; out->v = v;
                    out->prim = t.prim; out->target = t.target;
                    out->world = v3(r.o.x + r.d.x * tt, r.o.y + r.d.y * tt, r.o.z + r.d.z * tt);
                    f32 w = 1.0f - u - v;
                    out->uv.x = t.uva.x * w + t.uvb.x * u + t.uvc.x * v;
                    out->uv.y = t.uva.y * w + t.uvb.y * u + t.uvc.y * v;
                }
            }
        } else {
            if (sp + 2 < 96) { stack[sp++] = n.left; stack[sp++] = n.right; }
        }
    }
    return out->hit;
}

// ------------------------------------------------------------------ sphere query

static inline bool box_sphere(const BVH::Node& n, Vec3 c, f32 rad) {
    f32 dx = fmaxf(fmaxf(n.lo.x - c.x, 0.0f), c.x - n.hi.x);
    f32 dy = fmaxf(fmaxf(n.lo.y - c.y, 0.0f), c.y - n.hi.y);
    f32 dz = fmaxf(fmaxf(n.lo.z - c.z, 0.0f), c.z - n.hi.z);
    return dx * dx + dy * dy + dz * dz <= rad * rad;
}

static inline f32 tri_closest_t2(Vec3 c, const Tri& t) {
    // Cheap conservative test: distance from the sphere centre to the triangle's
    // bounding box. Exact enough for candidate gathering, which only needs no false
    // negatives (the paint pass then decides per fragment with the real distance).
    Vec3 lo, hi;
    tri_bounds(t, &lo, &hi);
    f32 dx = fmaxf(fmaxf(lo.x - c.x, 0.0f), c.x - hi.x);
    f32 dy = fmaxf(fmaxf(lo.y - c.y, 0.0f), c.y - hi.y);
    f32 dz = fmaxf(fmaxf(lo.z - c.z, 0.0f), c.z - hi.z);
    return dx * dx + dy * dy + dz * dz;
}

u32 bvh_sphere_query(const BVH* h, Vec3 center, f32 radius, u32* out, u32 outCap, bool* outOverflow) {
    if (outOverflow) *outOverflow = false;
    u32 n = 0;
    if (!h->nodeCount) return 0;
    f32 r2 = radius * radius;

    u32 stack[96]; u32 sp = 0;
    stack[sp++] = 0;
    while (sp) {
        u32 ni = stack[--sp];
        const BVH::Node& nd = h->nodes[ni];
        if (!box_sphere(nd, center, radius)) continue;
        if (nd.right == 0xFFFFFFFFu) {
            for (u32 i = 0; i < nd.count; i++) {
                u32 ti = h->order[nd.start + i];
                if (tri_closest_t2(center, h->tris[ti]) > r2) continue;
                if (n < outCap) out[n++] = ti;
                else if (outOverflow) { *outOverflow = true; return n; }
            }
        } else if (sp + 2 < 96) {
            stack[sp++] = nd.left; stack[sp++] = nd.right;
        }
    }
    return n;
}
