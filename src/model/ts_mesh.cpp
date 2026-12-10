#include "ts_mesh.h"
#include "../../vendor/cgltf.h"
#include "../../vendor/stb_image.h"

// ------------------------------------------------------------------- helpers

static i32 target_for_material(const cgltf_data* d, u32 mi, u32* outImage) {
    // A paint target is a distinct diffuse image. Materials without a base color
    // texture (the 4 untextured BLEND slots in V-12D) are not paintable.
    if (outImage) *outImage = 0xFFFFFFFFu;
    if (!d->materials || mi >= d->materials_count) return -1;
    const cgltf_material* m = &d->materials[mi];
    if (!m->has_pbr_metallic_roughness) return -1;
    const cgltf_texture_view* tv = &m->pbr_metallic_roughness.base_color_texture;
    const cgltf_image* img = (tv->texture && tv->texture->image) ? tv->texture->image : 0;
    if (!img) return -1;
    if (outImage) *outImage = (u32)(img - d->images);
    return 0; // placeholder, resolved by caller
}

static void copy_name(char* dst, size_t cap, const char* src) {
    if (!src) { dst[0] = 0; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

// Extract "<part>" from "vehicle#flap9_r" or "china/v-12d/visual/default/vehicle#hatch1".
static bool parse_part(char* dst, size_t cap, const char* name) {
    const char* p = strstr(name, "vehicle#");
    if (!p) return false;
    p += 8;
    size_t n = strlen(p);
    if (n >= cap) n = cap - 1;
    memcpy(dst, p, n);
    dst[n] = 0;
    return true;
}

// ------------------------------------------------------------------- walking

// Node transform -> row-major M4 (see ts_m4.h for why row-major).
static M4 node_local(const cgltf_node* n) {
    if (n->has_matrix) {
        // glTF matrices are column-major; our M4 is row-major AND used as
        // mul(vector, matrix). Those two flips CANCEL: the row-major bytes of M^T
        // are exactly the column-major bytes of M, so the conversion is a DIRECT
        // COPY. Transposing here instead (what an earlier revision did) sends the
        // translation into m[3]/m[7]/m[11] (the w column, silently warping the
        // projection) and leaves m[12..14] = 0 -- every part placed only by its
        // node matrix (propeller, flaps, gear, turret, canopy) collapsed onto the
        // origin, while vertex-baked surfaces (fuse, wings, tail) still looked
        // right. Measured: flap2_r hinge (0.097 -0.004 0) landed at (0,0,0).
        M4 r;
        for (int k = 0; k < 16; k++) r.m[k] = (f32)n->matrix[k];
        return r;
    }
    M4 out = m4ident();
    if (n->has_scale) {
        out.m[0] = (f32)n->scale[0]; out.m[5] = (f32)n->scale[1]; out.m[10] = (f32)n->scale[2];
    }
    if (n->has_rotation) {
        f32 x = (f32)n->rotation[0], y = (f32)n->rotation[1], z = (f32)n->rotation[2], w = (f32)n->rotation[3];
        M4 r = m4ident();
        // Transposed relative to the column-vector form because we use mul(v, M).
        r.m[0] = 1 - 2 * (y * y + z * z); r.m[4] = 2 * (x * y + z * w); r.m[8]  = 2 * (x * z - y * w);
        r.m[1] = 2 * (x * y - z * w);     r.m[5] = 1 - 2 * (x * x + z * z); r.m[9]  = 2 * (y * z + x * w);
        r.m[2] = 2 * (x * z + y * w);     r.m[6] = 2 * (y * z - x * w);     r.m[10] = 1 - 2 * (x * x + y * y);
        out = m4mul(out, r);
    }
    if (n->has_translation) {
        out.m[12] = (f32)n->translation[0];
        out.m[13] = (f32)n->translation[1];
        out.m[14] = (f32)n->translation[2];
    }
    return out;
}

struct MeshInstance { const cgltf_mesh* mesh; M4 world; i32 node; };

struct WalkCtx {
    MeshDB* m;
    const cgltf_data* d;
    u32 nodeIdx;
    MeshInstance inst[TS_MAX_PRIMS];
    u32 instCount;
};

static void walk_node(WalkCtx* w, const cgltf_node* n, M4 parentWorld) {
    // Row-vector chaining: v_world = v * M_local * M_parent.
    M4 world = m4mul(node_local(n), parentWorld);

    i32 thisNode = -1;
    if (w->nodeIdx < 256) {
        thisNode = (i32)w->nodeIdx;
        NodeInfo& ni = w->m->nodes[w->nodeIdx];
        copy_name(ni.name, sizeof(ni.name), n->name);
        ni.isPart = parse_part(ni.part, sizeof(ni.part), ni.name);
        w->nodeIdx++;
        w->m->nodeCount = w->nodeIdx;
    }
    if (n->mesh && w->instCount < TS_MAX_PRIMS) {
        MeshInstance& mi = w->inst[w->instCount++];
        mi.mesh = n->mesh;
        mi.world = world;
        mi.node = thisNode;
    }
    for (u32 i = 0; i < n->children_count; i++) walk_node(w, n->children[i], world);
}

// --------------------------------------------------------------------- paths

// Directory part of a file path, including the separator. "" for a bare name.
static void dir_of(const char* path, char* out, size_t cap) {
    const char* slash = strrchr(path, '/');
    const char* bs = strrchr(path, '\\');
    if (bs > slash) slash = bs;
    if (!slash) { out[0] = 0; return; }
    size_t n = (size_t)(slash - path) + 1;
    if (n >= cap) n = cap - 1;
    memcpy(out, path, n);
    out[n] = 0;
}

static bool path_is_abs(const char* p) {
    return (p[0] && p[1] == ':') || p[0] == '/' || p[0] == '\\';
}

static void path_join(const char* dir, const char* rel, char* out, size_t cap) {
    if (path_is_abs(rel)) snprintf(out, cap, "%s", rel);
    else snprintf(out, cap, "%s%s", dir, rel);
}

// Percent-decode a glTF uri ("my%20texture.png" -> "my texture.png"). Anything after
// '#' or '?' is dropped (fragments/query have no meaning for local files).
static void uri_decode(const char* uri, char* out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; uri[i] && uri[i] != '#' && uri[i] != '?'; i++) {
        char c = uri[i];
        if (c == '%' && uri[i + 1] && uri[i + 2]) {
            auto hex = [](char h) -> int {
                if (h >= '0' && h <= '9') return h - '0';
                if (h >= 'a' && h <= 'f') return h - 'a' + 10;
                if (h >= 'A' && h <= 'F') return h - 'A' + 10;
                return -1;
            };
            int hi = hex(uri[i + 1]), lo = hex(uri[i + 2]);
            if (hi >= 0 && lo >= 0) { c = (char)(hi * 16 + lo); i += 2; }
        }
        if (c == '/') c = '\\';   // Windows-native for ts_create_file
        if (o + 1 >= cap) break;
        out[o++] = c;
    }
    out[o] = 0;
}

// --------------------------------------------------------------------- loading

// cgltf's default file reader calls fopen(), which asks the CRT to resolve the
// UTF-8 bytes through the SYSTEM ANSI CODE PAGE -- an external .bin (or image) whose
// name contains Chinese is "not found" on a GBK machine, silently. Same family as the
// FindFirstFileA trap in AGENTS.md. Route cgltf's buffer loads through the W API.
// malloc/free mirror cgltf_default_alloc/free, so the default release still fits.
static cgltf_result cgltf_utf8_file_read(const cgltf_memory_options* memory_options,
                                         const cgltf_file_options* file_options,
                                         const char* path, cgltf_size* size, void** data) {
    (void)memory_options; (void)file_options;
    HANDLE h = ts_create_file(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL);
    if (h == INVALID_HANDLE_VALUE) return cgltf_result_file_not_found;
    LARGE_INTEGER li;
    if (!GetFileSizeEx(h, &li) || li.QuadPart < 0) { CloseHandle(h); return cgltf_result_io_error; }
    cgltf_size fsz = (cgltf_size)li.QuadPart;
    void* buf = malloc(fsz ? (size_t)fsz : 1);
    if (!buf) { CloseHandle(h); return cgltf_result_out_of_memory; }
    DWORD got = 0;
    bool ok = ReadFile(h, buf, (DWORD)fsz, &got, NULL) != FALSE && got == (DWORD)fsz;
    CloseHandle(h);
    if (!ok) { free(buf); return cgltf_result_io_error; }
    if (size) *size = fsz;
    if (data) *data = buf;
    return cgltf_result_success;
}

bool mesh_load_glb(MeshDB* m, const char* path) {
    ZeroMemory(m, sizeof(*m));
    arena_init(&m->arena, 512u << 20); // 512 MB reserve: 400k corners + staging

    size_t len = 0;
    void* raw = ts_read_file(&m->arena, path, &len);
    if (!raw) return false;

    cgltf_options opt;
    ZeroMemory(&opt, sizeof(opt));
    opt.file.read = cgltf_utf8_file_read;
    cgltf_data* d = 0;
    if (cgltf_parse(&opt, (const uint8_t*)raw, len, &d) != cgltf_result_success) {
        // Name the payload so the UI-side "nothing happened" is self-explanatory: a
        // downloaded-but-not-extracted ZIP ("PK"), a saved 404 page, or a truncated
        // .glb all fail identically here but want different user fixes.
        char head[48] = "";
        const u8* hb = (const u8*)raw;
        for (int i = 0; i < 40 && (size_t)i < len; i++) head[i] = (hb[i] >= 32 && hb[i] < 127) ? (char)hb[i] : '.';
        ts_log(TS_LOG_ERROR, "cgltf_parse failed for %s (%llu bytes, starts '%s')%s", path,
               (unsigned long long)len, head,
               (len >= 2 && hb[0] == 'P' && hb[1] == 'K') ? " -- this is an UNEXTRACTED ZIP, not a model" : "");
        mesh_free(m);
        return false;
    }
    // For .glb this reads chunk 1 out of the same file; the `raw` buffer is not
    // needed afterwards, but the arena must outlive the data (it does).
    if (cgltf_load_buffers(&opt, d, path) != cgltf_result_success) {
        ts_log(TS_LOG_ERROR, "cgltf_load_buffers failed for %s (external .bin missing?)", path);
        cgltf_free(d);
        mesh_free(m);
        return false;
    }
    if (cgltf_validate(d) != cgltf_result_success) {
        ts_log(TS_LOG_WARN, "cgltf_validate reported problems (continuing)");
    }

    // --- nodes (part index)
    WalkCtx w; w.m = m; w.d = d; w.nodeIdx = 0; w.instCount = 0;
    M4 root = m4ident();
    if (d->scene) {
        for (u32 i = 0; i < d->scene->nodes_count; i++) walk_node(&w, d->scene->nodes[i], root);
    } else {
        for (u32 s = 0; s < d->scenes_count; s++)
            for (u32 i = 0; i < d->scenes[s].nodes_count; i++) walk_node(&w, d->scenes[s].nodes[i], root);
        if (!d->scenes_count)          // some exporters omit scene 0
            for (u32 i = 0; i < d->nodes_count; i++)
                if (!d->nodes[i].parent) walk_node(&w, &d->nodes[i], root);
    }
    ts_log(TS_LOG_INFO, "scene graph: %u mesh instances under %u nodes", w.instCount, m->nodeCount);

    // --- which images are *diffuse* targets?
    // V-12D has 15 images but only 5 are used as baseColorTexture; the other 10 are
    // normal/occlusion maps of the same parts. Creating a paint target per image would
    // give 15 targets, 10 of which no triangle ever rasterizes into.
    u32 imgToTarget[64];
    for (int i = 0; i < 64; i++) imgToTarget[i] = 0xFFFFFFFFu;
    u8 isDiffuse[64];
    ZeroMemory(isDiffuse, sizeof(isDiffuse));
    for (u32 mi = 0; mi < d->materials_count; mi++) {
        u32 img = 0xFFFFFFFFu;
        target_for_material(d, mi, &img);
        if (img != 0xFFFFFFFFu && img < 64) isDiffuse[img] = 1;
    }

    char modelDir[512]; dir_of(path, modelDir, sizeof(modelDir));
    for (u32 i = 0; i < d->images_count && i < 64; i++) {
        const cgltf_image* im = &d->images[i];
        if (!isDiffuse[i]) continue;

        // Diffuse bytes live either in the buffer (GLB bin chunk / .gltf external .bin,
        // already loaded by cgltf_load_buffers) or in an external file referenced by
        // the image uri (.gltf sidecar textures). The latter is read into the arena,
        // which outlives the MeshDB.
        const u8* mem = 0; u32 size = 0;
        if (im->buffer_view) {
            const u8* base = (const u8*)(im->buffer_view->data ? im->buffer_view->data
                                                               : im->buffer_view->buffer->data);
            mem = base + im->buffer_view->offset;
            size = (u32)im->buffer_view->size;
        } else if (im->uri && im->uri[0]) {
            char rel[512]; uri_decode(im->uri, rel, sizeof(rel));
            char full[1024]; path_join(modelDir, rel, full, sizeof(full));
            size_t len2 = 0;
            void* b = ts_read_file(&m->arena, full, &len2);
            if (!b) { ts_log(TS_LOG_WARN, "image %u: cannot read %s", i, full); continue; }
            mem = (const u8*)b; size = (u32)len2;
        } else continue;

        u32 t = m->targetCount;
        if (t >= TS_MAX_TARGETS) break;
        int w_ = 0, h_ = 0, ch_ = 0;
        if (!stbi_info_from_memory((const stbi_uc*)mem, (int)size, &w_, &h_, &ch_)) {
            ts_log(TS_LOG_WARN, "image %u: not readable by stb", i);
            continue;
        }
        TargetInfo& ti = m->targets[t];
        ti.res = (u32)w_; ti.h = (u32)h_;
        ti.imageIndex = (i32)i;
        ti.imgMem = mem;
        ti.imgSize = size;
        copy_name(ti.mtlName, sizeof(ti.mtlName), im->name);
        imgToTarget[i] = t;
        m->targetCount = t + 1;
    }

    // --- first pass: count, and stash per-prim triangle counts + world transform
    u32 totalTris = 0;
    for (u32 mi = 0; mi < w.instCount; mi++) {
        const cgltf_mesh* mesh = w.inst[mi].mesh;
        for (u32 pi = 0; pi < mesh->primitives_count; pi++) {
            const cgltf_primitive* p = &mesh->primitives[pi];
            if (p->type != cgltf_primitive_type_triangles) continue;
            const cgltf_accessor* pos = cgltf_find_accessor(p, cgltf_attribute_type_position, 0);
            const cgltf_accessor* uv0 = cgltf_find_accessor(p, cgltf_attribute_type_texcoord, 0);
            if (!pos) continue;
            u32 tris = p->indices ? p->indices->count / 3 : pos->count / 3;
            if (m->primCount >= TS_MAX_PRIMS) break;
            PrimInfo& pr = m->prims[m->primCount];
            pr.triCount = tris;
            pr.material = p->material ? (i32)(p->material - d->materials) : -1;
            pr.node = w.inst[mi].node;
            pr.xform = w.inst[mi].world;
            u32 img = 0xFFFFFFFFu;
            if (pr.material >= 0) target_for_material(d, (u32)pr.material, &img);
            // A prim only becomes a paint target if it actually carries UVs; otherwise
            // pass 2 would skip it and leave an unfilled hole in the target's corner range.
            pr.target = (uv0 && img != 0xFFFFFFFFu && img < 64) ? (i32)imgToTarget[img] : -1;

            // Base color factor: what an untextured prim should be drawn with. The
            // V-12D's 4 untextured materials are the canopy glass and lamps -- real
            // geometry that the old code dropped entirely, which is why the airframe
            // looked like it was missing its cockpit.
            pr.color[0] = pr.color[1] = pr.color[2] = 0.55f;
            pr.color[3] = 1.0f;
            if (pr.material >= 0 && d->materials[pr.material].has_pbr_metallic_roughness) {
                const cgltf_pbr_metallic_roughness* pbr = &d->materials[pr.material].pbr_metallic_roughness;
                pr.color[0] = (f32)pbr->base_color_factor[0];
                pr.color[1] = (f32)pbr->base_color_factor[1];
                pr.color[2] = (f32)pbr->base_color_factor[2];
                pr.color[3] = (f32)pbr->base_color_factor[3];
            }

            if (pr.target < 0) { m->flatTris += tris; m->flatPrims++; }
            totalTris += tris;
            m->primCount++;
        }
    }

    m->triAuthored = totalTris;

    // --- lay out target-contiguous corner blocks
    for (u32 i = 0; i < m->targetCount; i++) m->targets[i].triCount = 0;
    for (u32 i = 0; i < m->primCount; i++)
        if (m->prims[i].target >= 0) m->targets[m->prims[i].target].triCount += m->prims[i].triCount;

    u32 acc = 0;
    for (u32 t = 0; t < m->targetCount; t++) {
        m->targets[t].triStart = acc;
        m->targets[t].cornerStart = acc * 3;
        acc += m->targets[t].triCount;
    }
    m->triTotal = acc;
    m->cornerCount = acc * 3;
    m->corners = (Corner*)arena_push(&m->arena, sizeof(Corner) * (m->cornerCount ? m->cornerCount : 1));
    m->indices = (u32*)arena_push(&m->arena, sizeof(u32) * (m->cornerCount ? m->cornerCount : 1));
    ZeroMemory(m->corners, sizeof(Corner) * m->cornerCount);
    for (u32 i = 0; i < m->cornerCount; i++) m->indices[i] = i;

    m->flat = (Corner*)arena_push(&m->arena, sizeof(Corner) * (m->flatTris ? m->flatTris * 3 : 1));
    m->flatCount = m->flatTris * 3;
    ZeroMemory(m->flat, sizeof(Corner) * m->flatCount);
    u32 flatNext = 0;

    u32 nextTri[TS_MAX_TARGETS];
    for (u32 i = 0; i < TS_MAX_TARGETS; i++) nextTri[i] = 0;

    // --- second pass: copy attribute data
    f32 tmpPos[3], tmpNrm[3], tmpUv[2];
    m->bbox[0] = m->bbox[1] = m->bbox[2] = 1e30f;
    m->bbox[3] = m->bbox[4] = m->bbox[5] = -1e30f;

    u32 primIdx = 0;
    for (u32 mi = 0; mi < w.instCount; mi++) {
        const cgltf_mesh* mesh = w.inst[mi].mesh;
        const M4 xf = w.inst[mi].world;
        for (u32 pi = 0; pi < mesh->primitives_count; pi++, primIdx++) {
            const cgltf_primitive* p = &mesh->primitives[pi];
            if (p->type != cgltf_primitive_type_triangles) continue;
            const cgltf_accessor* pos = cgltf_find_accessor(p, cgltf_attribute_type_position, 0);
            const cgltf_accessor* uv  = cgltf_find_accessor(p, cgltf_attribute_type_texcoord, 0);
            const cgltf_accessor* nrm = cgltf_find_accessor(p, cgltf_attribute_type_normal, 0);
            if (!pos) continue;
            const cgltf_accessor* idx = p->indices;
            u32 tris = idx ? idx->count / 3 : pos->count / 3;
            if (primIdx >= m->primCount) break;
            PrimInfo& pr = m->prims[primIdx];
            pr.triStart = (pr.target >= 0) ? m->targets[pr.target].triStart + nextTri[pr.target] : 0xFFFFFFFFu;
            m->storedVerts += pos->count;
            if (pr.target < 0 || !uv) {
                // Untextured geometry (canopy glass, lamps, ...) is not paintable, but it
                // must still be VISIBLE: dropping it left the airframe looking like its
                // cockpit was missing. Emitted into its own flat list, drawn with the
                // material's base color factor.
                Corner* fd = m->flat + flatNext;
                for (u32 t = 0; t < tris; t++) {
                    for (int c = 0; c < 3; c++) {
                        u32 vi = idx ? (u32)cgltf_accessor_read_index(idx, t * 3 + c) : (t * 3 + c);
                        cgltf_accessor_read_float(pos, vi, tmpPos, 3);
                        if (nrm) cgltf_accessor_read_float(nrm, vi, tmpNrm, 3);
                        else { tmpNrm[0] = 0; tmpNrm[1] = 1; tmpNrm[2] = 0; }
                        Vec4 wp = m4xform(xf, tmpPos[0], tmpPos[1], tmpPos[2], 1.0f);
                        Corner& o = fd[t * 3 + c];
                        o.pos = v3(wp.x, wp.y, wp.z);
                        Vec3 wn = v3(xf.m[0] * tmpNrm[0] + xf.m[4] * tmpNrm[1] + xf.m[8] * tmpNrm[2],
                                     xf.m[1] * tmpNrm[0] + xf.m[5] * tmpNrm[1] + xf.m[9] * tmpNrm[2],
                                     xf.m[2] * tmpNrm[0] + xf.m[6] * tmpNrm[1] + xf.m[10] * tmpNrm[2]);
                        f32 nl = v3len(wn);
                        o.nrm = (nl > 1e-8f) ? v3(wn.x / nl, wn.y / nl, wn.z / nl) : v3(0, 0, 1);
                        o.uv = Vec2{ 0, 0 };
                        o.prim = primIdx;
                        f32 pv[3] = { o.pos.x, o.pos.y, o.pos.z };
                        for (int k = 0; k < 3; k++) {
                            if (pv[k] < m->bbox[k]) m->bbox[k] = pv[k];
                            if (pv[k] > m->bbox[3 + k]) m->bbox[3 + k] = pv[k];
                        }
                    }
                }
                flatNext += tris * 3;
                m->referencedVerts += tris * 3;
                continue;
            }

            TargetInfo& ti = m->targets[pr.target];
            Corner* dst = m->corners + (ti.triStart + nextTri[pr.target]) * 3;

            for (u32 t = 0; t < tris; t++) {
                for (int c = 0; c < 3; c++) {
                    u32 vi = idx ? (u32)cgltf_accessor_read_index(idx, t * 3 + c) : (t * 3 + c);
                    cgltf_accessor_read_float(pos, vi, tmpPos, 3);
                    cgltf_accessor_read_float(uv, vi, tmpUv, 2);
                    if (nrm) cgltf_accessor_read_float(nrm, vi, tmpNrm, 3);
                    else { tmpNrm[0] = 0; tmpNrm[1] = 1; tmpNrm[2] = 0; }
                    Corner& o = dst[t * 3 + c];
                    // Bake the node transform in at import: everything downstream
                    // (BVH picking, world-space brush, bbox, export) then works on the
                    // assembled airframe rather than parts collapsed at their origins.
                    Vec4 wp = m4xform(xf, tmpPos[0], tmpPos[1], tmpPos[2], 1.0f);
                    o.pos = v3(wp.x, wp.y, wp.z);
                    Vec3 wn = v3(xf.m[0] * tmpNrm[0] + xf.m[4] * tmpNrm[1] + xf.m[8] * tmpNrm[2],
                                 xf.m[1] * tmpNrm[0] + xf.m[5] * tmpNrm[1] + xf.m[9] * tmpNrm[2],
                                 xf.m[2] * tmpNrm[0] + xf.m[6] * tmpNrm[1] + xf.m[10] * tmpNrm[2]);
                    f32 nl = v3len(wn);
                    if (nl > 1e-8f) { wn.x /= nl; wn.y /= nl; wn.z /= nl; }
                    else wn = v3(0, 0, 1);
                    o.nrm = wn;
                    o.uv = Vec2{ tmpUv[0], tmpUv[1] };
                    o.prim = primIdx;
                    f32 pv[3] = { o.pos.x, o.pos.y, o.pos.z };
                    for (int k = 0; k < 3; k++) {
                        f32 v = pv[k];
                        if (v < m->bbox[k]) m->bbox[k] = v;
                        if (v > m->bbox[3 + k]) m->bbox[3 + k] = v;
                    }
                }
            }
            m->referencedVerts += tris * 3;
            nextTri[pr.target] += tris;
        }
    }

    // TEXCOORD_1 is identical to TEXCOORD_0 on every prim of this file (measured),
    // so it is deliberately not imported. If a future model differs, warn.
    ts_log(TS_LOG_INFO, "loaded %s: %u tris / %u targets / %u prims / %u nodes",
           path, m->triTotal, m->targetCount, m->primCount, m->nodeCount);
    cgltf_free(d);
    return true;
}

// ------------------------------------------------------------------ wavefront
//
// .obj + .mtl + texture files. Measured against the same-source GLB (docs/M0-results.md):
//   * positions are world-baked and agree per part -- no node transforms to apply;
//   * face counts per material partition exactly into the GLB's 5 targets + flat set
//     (60647+27374+22728+13246+5844 = 129839 textured, 1281+72+72+112 = 1537 flat);
//   * the exporter writes NO vn lines (normals computed per face) and vt v in [-1,0]
//     -- the exact negative of the GLB's top-down v, restored by the -v rule below;
//   * object names carry a trailing "_<index>" ("vehicle#prop01_1_35") that the GLB's
//     mesh-node names lack -- stripped so part names match across importers.

struct ObjMtl {
    char name[72];
    char tex[512];        // resolved map_Kd path; empty = untextured
    f32 kd[3]; f32 d;
};
struct ObjFace { u32 v[3], t[3], n[3]; u32 prim; };   // 0xFFFFFFFF = attribute absent
struct ObjRun  { u32 obj, mtl, tris; u8 hasUv; };

static const char* obj_skip_ws(const char* p) { while (*p == ' ' || *p == '\t') p++; return p; }

// Parse one face-vertex token "v[/vt[/vn]]"; indices are 1-based, negative = relative
// to the count parsed so far (standard Wavefront semantics).
static bool obj_parse_vtok(const char** pp, u32& vi, u32& ti, u32& ni,
                           u32 nV, u32 nVt, u32 nVn) {
    const char* p = obj_skip_ws(*pp);
    if (!*p || *p == '\r' || *p == '\n') return false;
    auto readIdx = [&](u32 count, u32& out) -> bool {
        bool neg = (*p == '-');
        if (neg) p++;
        if (!(*p >= '0' && *p <= '9')) return false;
        long long v = 0;
        while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
        if (neg) { if ((long long)count < v) return false; out = count - (u32)v; }
        else { if (v == 0 || (unsigned long long)v > count) return false; out = (u32)v - 1; }
        return true;
    };
    if (!readIdx(nV, vi)) return false;
    ti = 0xFFFFFFFFu; ni = 0xFFFFFFFFu;
    if (*p == '/') {
        p++;
        if (*p != '/' && !readIdx(nVt, ti)) return false;
        if (*p == '/') { p++; if (!readIdx(nVn, ni)) return false; }
    }
    *pp = p;
    return true;
}

// Material name -> index, -1 if absent. Used by BOTH passes so run splits agree.
static i32 obj_mtl_find(const ObjMtl* mtls, u32 nMtl, const char* nm) {
    for (u32 mi = 0; mi < nMtl; mi++) if (!strcmp(mtls[mi].name, nm)) return (i32)mi;
    return -1;
}

static bool obj_parse_mtl(MeshDB* m, const char* path, ObjMtl* mtls, u32 maxMtls, u32& outCount) {
    size_t len = 0;
    void* raw = ts_read_file(&m->arena, path, &len);
    if (!raw) { ts_log(TS_LOG_ERROR, "obj: cannot read mtl %s", path); return false; }
    char* text = (char*)arena_push(&m->arena, len + 1);
    memcpy(text, raw, len); text[len] = 0;

    char dir[512]; dir_of(path, dir, sizeof(dir));
    u32 n = 0;
    const char* p = text;
    while (*p) {
        const char* e = strchr(p, '\n'); if (!e) e = p + strlen(p);
        const char* s = obj_skip_ws(p);
        if (!strncmp(s, "newmtl", 6) && s[6] == ' ') {
            if (n >= maxMtls) { ts_log(TS_LOG_WARN, "obj: >%u materials, truncating", maxMtls); break; }
            ObjMtl& mm = mtls[n++];
            ZeroMemory(&mm, sizeof(mm));
            mm.kd[0] = mm.kd[1] = mm.kd[2] = 1.0f; mm.d = 1.0f;
            s = obj_skip_ws(s + 7);
            size_t k = 0;
            while (s[k] && s[k] != '\r' && s[k] != '\n' && k < sizeof(mm.name) - 1) { mm.name[k] = s[k]; k++; }
            mm.name[k] = 0;
        } else if (!strncmp(s, "map_Kd", 6) && s[6] == ' ') {
            if (n) {
                ObjMtl& mm = mtls[n - 1];
                s = obj_skip_ws(s + 7);
                const char* q = s;
                while (*q && *q != '\r' && *q != '\n') q++;
                while (q > s && (q[-1] == ' ' || q[-1] == '\t')) q--;
                if (q > s) {
                    char rel[512]; size_t rl = (size_t)(q - s); if (rl >= sizeof(rel)) rl = sizeof(rel) - 1;
                    memcpy(rel, s, rl); rel[rl] = 0;
                    if (rel[0] == '"') { char* end2 = strrchr(rel + 1, '"'); if (end2) *end2 = 0;
                        path_join(dir, rel + 1, mm.tex, sizeof(mm.tex)); }
                    else path_join(dir, rel, mm.tex, sizeof(mm.tex));
                }
            }
        } else if (!strncmp(s, "Kd", 2) && s[2] == ' ') {
            if (n) { float r, g, b; if (sscanf(s + 3, "%f %f %f", &r, &g, &b) == 3) {
                mtls[n - 1].kd[0] = r; mtls[n - 1].kd[1] = g; mtls[n - 1].kd[2] = b; } }
        } else if (s[0] == 'd' && s[1] == ' ') {
            if (n) { float d; if (sscanf(s + 2, "%f", &d) == 1) mtls[n - 1].d = d; }
        }
        p = e + 1;
    }
    outCount = n;
    return n > 0;
}

// Shared per-line scan state for the two passes. Pass 1 counts; pass 2 fills.
struct ObjScan {
    const char* p;
    i32 curObj, curMtl;
    u32 lastObj, lastMtl;
    bool runOpen;
    u32 run;          // runs seen so far
};
static void obj_scan_reset(ObjScan& sc, const char* text) {
    sc.p = text; sc.curObj = -1; sc.curMtl = -1;
    sc.lastObj = 0xFFFFFFFFu; sc.lastMtl = 0xFFFFFFFFu; sc.runOpen = false; sc.run = 0;
}

bool mesh_load_obj(MeshDB* m, const char* path) {
    ZeroMemory(m, sizeof(*m));
    arena_init(&m->arena, 512u << 20);

    size_t len = 0;
    void* raw = ts_read_file(&m->arena, path, &len);
    if (!raw) { ts_log(TS_LOG_ERROR, "obj: cannot read %s", path); mesh_free(m); return false; }
    char* text = (char*)arena_push(&m->arena, len + 1);
    memcpy(text, raw, len); text[len] = 0;

    char objDir[512]; dir_of(path, objDir, sizeof(objDir));

    // Materials first: both passes resolve usemtl to an index so their run-split
    // decisions are identical (a name-hash in pass 1 could diverge from pass 2).
    ObjMtl* mtls = (ObjMtl*)arena_push(&m->arena, sizeof(ObjMtl) * 64);
    u32 nMtl = 0;
    {
        const char* s = strstr(text, "mtllib ");
        if (s) {
            char rel[512]; sscanf(s + 7, "%511s", rel);
            char full[1024]; path_join(objDir, rel, full, sizeof(full));
            if (!obj_parse_mtl(m, full, mtls, 64, nMtl)) { mesh_free(m); return false; }
        }
    }
    if (!nMtl) { ts_log(TS_LOG_ERROR, "obj: no usable .mtl (mtllib line or file missing)"); mesh_free(m); return false; }

    // ---- pass 1: exact counts (allocation sizes must be final before pass 2)
    u32 nV = 0, nVt = 0, nVn = 0, nTri = 0, nRun = 0, nObj = 0;
    {
        ObjScan sc; obj_scan_reset(sc, text);
        while (*sc.p) {
            const char* e = strchr(sc.p, '\n'); if (!e) e = sc.p + strlen(sc.p);
            const char* s = obj_skip_ws(sc.p);
            if (s[0] == 'o' && s[1] == ' ') { sc.curObj = (i32)nObj++; sc.curMtl = -1; }
            else if (s[0] == 'v' && s[1] == ' ') nV++;
            else if (s[0] == 'v' && s[1] == 't') nVt++;
            else if (s[0] == 'v' && s[1] == 'n') nVn++;
            else if (!strncmp(s, "usemtl", 6) && s[6] == ' ') {
                char nm[72]; size_t k = 0;
                const char* q = obj_skip_ws(s + 7);
                while (q[k] && q[k] != '\r' && q[k] != '\n' && k < sizeof(nm) - 1) { nm[k] = q[k]; k++; }
                nm[k] = 0;
                sc.curMtl = obj_mtl_find(mtls, nMtl, nm);
            }
            else if (s[0] == 'f' && (s[1] == ' ' || s[1] == '\t')) {
                u32 verts = 0;
                const char* q = s + 1;
                while (verts < 64) {
                    u32 a, b, c;
                    const char* before = q;
                    if (!obj_parse_vtok(&q, a, b, c, nV + 1, nVt + 1, nVn + 1)) break;
                    if (q == before) break;
                    verts++;
                }
                if (verts >= 3) {
                    nTri += verts - 2;
                    u32 o = (sc.curObj < 0) ? 0xFFFFFFFFu : (u32)sc.curObj;
                    u32 mm = (sc.curMtl < 0) ? 0xFFFFFFFFu : (u32)sc.curMtl;
                    if (!sc.runOpen || o != sc.lastObj || mm != sc.lastMtl) {
                        if (nRun >= TS_MAX_PRIMS) { ts_log(TS_LOG_ERROR, "obj: >%u prims", TS_MAX_PRIMS); mesh_free(m); return false; }
                        sc.lastObj = o; sc.lastMtl = mm; sc.runOpen = true; nRun++;
                    }
                }
            }
            sc.p = e + 1;
        }
    }
    if (!nV || !nTri) { ts_log(TS_LOG_ERROR, "obj: no geometry in %s", path); mesh_free(m); return false; }
    ts_log(TS_LOG_INFO, "obj: v=%u vt=%u vn=%u tris=%u groups=%u objects=%u materials=%u",
           nV, nVt, nVn, nTri, nRun, nObj, nMtl);

    // ---- targets: one per distinct map_Kd TEXTURE, in material order. Two newmtl
    // blocks that reference the same image must share one target -- the GLB contract is
    // one texture = one atlas = one layer set. The 122 sample's MTL has exactly that
    // (turret and headlight each appear under two UUID names); grouping per-material
    // would rasterize the same baseColor into two atlases that never sync on screen.
    u32 mtlToTarget[64];
    for (u32 i = 0; i < 64; i++) mtlToTarget[i] = 0xFFFFFFFFu;
    for (u32 mi = 0; mi < nMtl; mi++) {
        if (!mtls[mi].tex[0]) continue;
        bool dupe = false;
        for (u32 mj = 0; mj < mi && !dupe; mj++)
            if (mtls[mj].tex[0] && mtlToTarget[mj] != 0xFFFFFFFFu &&
                !strcmp(mtls[mj].tex, mtls[mi].tex)) { mtlToTarget[mi] = mtlToTarget[mj]; dupe = true; }
        if (dupe) continue;
        u32 t = m->targetCount;
        if (t >= TS_MAX_TARGETS) break;
        size_t tlen = 0;
        void* b = ts_read_file(&m->arena, mtls[mi].tex, &tlen);
        if (!b) { ts_log(TS_LOG_WARN, "obj: cannot read texture %s", mtls[mi].tex); continue; }
        int w_ = 0, h_ = 0, ch_ = 0;
        if (!stbi_info_from_memory((const stbi_uc*)b, (int)tlen, &w_, &h_, &ch_)) {
            ts_log(TS_LOG_WARN, "obj: texture not readable by stb: %s", mtls[mi].tex); continue;
        }
        TargetInfo& ti = m->targets[t];
        ti.res = (u32)w_; ti.h = (u32)h_;
        ti.imageIndex = -1;
        ti.imgMem = (const u8*)b; ti.imgSize = (u32)tlen;
        const char* base = strrchr(mtls[mi].tex, '\\'); if (!base) base = strrchr(mtls[mi].tex, '/');
        copy_name(ti.mtlName, sizeof(ti.mtlName), base ? base + 1 : mtls[mi].tex);
        ti.texName[0] = 0;
        mtlToTarget[mi] = t;
        m->targetCount = t + 1;
    }

    // ---- pass 2: attribute tables + faces
    f32* pos = (f32*)arena_push(&m->arena, sizeof(f32) * 3 * nV);
    f32* uvs = (f32*)arena_push(&m->arena, sizeof(f32) * 2 * (nVt ? nVt : 1));
    f32* nrs = (f32*)arena_push(&m->arena, sizeof(f32) * 3 * (nVn ? nVn : 1));
    ObjFace* faces = (ObjFace*)arena_push(&m->arena, sizeof(ObjFace) * nTri);
    ObjRun* runs = (ObjRun*)arena_push(&m->arena, sizeof(ObjRun) * nRun);
    ZeroMemory(runs, sizeof(ObjRun) * nRun);

    u32 iV = 0, iT = 0, iN = 0, iF = 0, iObj = 0;
    f32 vTmin = 1e30f;
    {
        ObjScan sc; obj_scan_reset(sc, text);
        while (*sc.p) {
            const char* e = strchr(sc.p, '\n'); if (!e) e = sc.p + strlen(sc.p);
            const char* s = obj_skip_ws(sc.p);
            if (s[0] == 'o' && s[1] == ' ') { sc.curObj = (i32)iObj++; sc.curMtl = -1; }
            else if (s[0] == 'v' && s[1] == ' ') {
                if (iV < nV && sscanf(s + 2, "%f %f %f", &pos[iV*3], &pos[iV*3+1], &pos[iV*3+2]) == 3) iV++;
            }
            else if (s[0] == 'v' && s[1] == 't') {
                if (iT < nVt) { float u, vv, w = 0; int got = sscanf(s + 3, "%f %f %f", &u, &vv, &w);
                    if (got >= 2) { uvs[iT*2] = u; uvs[iT*2+1] = vv; if (vv < vTmin) vTmin = vv; iT++; } }
            }
            else if (s[0] == 'v' && s[1] == 'n') {
                if (iN < nVn && sscanf(s + 3, "%f %f %f", &nrs[iN*3], &nrs[iN*3+1], &nrs[iN*3+2]) == 3) iN++;
            }
            else if (!strncmp(s, "usemtl", 6) && s[6] == ' ') {
                char nm[72]; size_t k = 0;
                const char* q = obj_skip_ws(s + 7);
                while (q[k] && q[k] != '\r' && q[k] != '\n' && k < sizeof(nm) - 1) { nm[k] = q[k]; k++; }
                nm[k] = 0;
                sc.curMtl = obj_mtl_find(mtls, nMtl, nm);
                if (sc.curMtl < 0) ts_log(TS_LOG_WARN, "obj: material '%s' not in .mtl", nm);
            }
            else if (s[0] == 'f' && (s[1] == ' ' || s[1] == '\t')) {
                u32 va[64], ta[64], na[64]; u32 nv = 0;
                const char* q = s + 1;
                while (nv < 64) {
                    u32 a, b, c;
                    if (!obj_parse_vtok(&q, a, b, c, iV, iT, iN)) break;
                    va[nv] = a; ta[nv] = b; na[nv] = c; nv++;
                    while (*q == ' ' || *q == '\t') q++;
                }
                if (nv >= 3) {
                    u32 o = (sc.curObj < 0) ? 0xFFFFFFFFu : (u32)sc.curObj;
                    u32 mm = (sc.curMtl < 0) ? 0xFFFFFFFFu : (u32)sc.curMtl;
                    if (!sc.runOpen || o != sc.lastObj || mm != sc.lastMtl) {
                        sc.lastObj = o; sc.lastMtl = mm; sc.runOpen = true;
                        if (sc.run < nRun) { runs[sc.run].obj = o; runs[sc.run].mtl = mm; }
                        sc.run++;
                    }
                    if (sc.run >= 1 && sc.run - 1 < nRun) {
                        ObjRun& rr = runs[sc.run - 1];
                        for (u32 k = 1; k + 1 < nv && iF < nTri; k++) {
                            ObjFace& fc = faces[iF++];
                            fc.v[0] = va[0]; fc.v[1] = va[k]; fc.v[2] = va[k + 1];
                            fc.t[0] = ta[0]; fc.t[1] = ta[k]; fc.t[2] = ta[k + 1];
                            fc.n[0] = na[0]; fc.n[1] = na[k]; fc.n[2] = na[k + 1];
                            fc.prim = sc.run - 1;
                            if (ta[0] != 0xFFFFFFFFu) rr.hasUv = 1;
                            rr.tris++;
                        }
                    }
                }
            }
            sc.p = e + 1;
        }
    }
    if (iF != nTri) { ts_log(TS_LOG_ERROR, "obj: face count drift pass1=%u pass2=%u", nTri, iF); mesh_free(m); return false; }

    // UV rule (measured): this exporter writes v exactly as -v_gltf (parity probe:
    // -v restores the GLB's top-down coordinates per texel). A standard bottom-up
    // file (v in [0,1]) needs 1-v. Distinguish by the sign of the parsed range.
    bool negativeV = (vTmin < -0.01f);
    ts_log(TS_LOG_INFO, "obj: vt v starts at %.3f -> %s",
           vTmin, negativeV ? "-v rule (this exporter writes -v_gltf)" : "1-v rule (standard bottom-up)");

    // ---- nodes: object names, GLB-aligned (strip trailing _<digits>)
    {
        const char* p = text;
        u32 oi = 0;
        while (*p && oi < nObj && oi < 256) {
            const char* e = strchr(p, '\n'); if (!e) e = p + strlen(p);
            const char* s = obj_skip_ws(p);
            if (s[0] == 'o' && s[1] == ' ') {
                NodeInfo& ni = m->nodes[oi];
                char raw2[96]; size_t k = 0;
                const char* q = obj_skip_ws(s + 2);
                while (q[k] && q[k] != '\r' && q[k] != '\n' && k < sizeof(raw2) - 1) { raw2[k] = q[k]; k++; }
                raw2[k] = 0;
                for (;;) {
                    char* us = strrchr(raw2, '_'); if (!us || us == raw2) break;
                    bool digits = true;
                    for (const char* r2 = us + 1; *r2; r2++) if (!(*r2 >= '0' && *r2 <= '9')) { digits = false; break; }
                    if (!digits) break;
                    *us = 0;
                }
                copy_name(ni.name, sizeof(ni.name), raw2);
                ni.isPart = parse_part(ni.part, sizeof(ni.part), ni.name);
                oi++;
                m->nodeCount = oi;
            }
            p = e + 1;
        }
    }

    // ---- prims
    m->primCount = nRun;
    u32 totalTris = 0;
    for (u32 r = 0; r < nRun; r++) {
        PrimInfo& pr = m->prims[r];
        ZeroMemory(&pr, sizeof(pr));
        pr.triCount = runs[r].tris;
        pr.material = -1;
        pr.node = (runs[r].obj == 0xFFFFFFFFu) ? -1 : (i32)runs[r].obj;
        pr.xform = m4ident();   // OBJ positions are world-baked (measured vs GLB)
        u32 mi = runs[r].mtl;
        i32 tgt = -1;
        if (mi < nMtl && runs[r].hasUv && mtlToTarget[mi] != 0xFFFFFFFFu) tgt = (i32)mtlToTarget[mi];
        pr.target = tgt;
        if (mi < nMtl) {
            pr.color[0] = mtls[mi].kd[0]; pr.color[1] = mtls[mi].kd[1]; pr.color[2] = mtls[mi].kd[2];
            pr.color[3] = mtls[mi].d;
        } else { pr.color[0] = pr.color[1] = pr.color[2] = 0.55f; pr.color[3] = 1.0f; }
        if (tgt < 0) { m->flatTris += pr.triCount; m->flatPrims++; }
        totalTris += pr.triCount;
    }
    m->triAuthored = totalTris;

    // ---- layout (same scheme as the GLB loader)
    for (u32 i = 0; i < m->targetCount; i++) m->targets[i].triCount = 0;
    for (u32 i = 0; i < m->primCount; i++)
        if (m->prims[i].target >= 0) m->targets[m->prims[i].target].triCount += m->prims[i].triCount;
    u32 acc = 0;
    for (u32 t = 0; t < m->targetCount; t++) {
        m->targets[t].triStart = acc;
        m->targets[t].cornerStart = acc * 3;
        acc += m->targets[t].triCount;
    }
    m->triTotal = acc;
    m->cornerCount = acc * 3;
    m->corners = (Corner*)arena_push(&m->arena, sizeof(Corner) * (m->cornerCount ? m->cornerCount : 1));
    m->indices = (u32*)arena_push(&m->arena, sizeof(u32) * (m->cornerCount ? m->cornerCount : 1));
    for (u32 i = 0; i < m->cornerCount; i++) m->indices[i] = i;
    m->flat = (Corner*)arena_push(&m->arena, sizeof(Corner) * (m->flatTris ? m->flatTris * 3 : 1));
    m->flatCount = m->flatTris * 3;

    u32 nextTri[TS_MAX_TARGETS];
    for (u32 i = 0; i < TS_MAX_TARGETS; i++) nextTri[i] = 0;
    u32 flatNext = 0;

    // ---- emit. Faces are in file order, NOT grouped by target, so each triangle
    // takes the next slot of ITS OWN target (running counter), mirroring the GLB pass.
    m->storedVerts = nV;   // OBJ reuses v across faces; referenced corners can EXCEED this
    for (u32 f = 0; f < iF; f++) {
        const ObjFace& fc = faces[f];
        PrimInfo& pr = m->prims[fc.prim];
        Corner* dst;
        if (pr.target >= 0) {
            TargetInfo& ti = m->targets[pr.target];
            dst = m->corners + (ti.triStart + nextTri[pr.target]) * 3;
            nextTri[pr.target]++;
        } else {
            dst = m->flat + flatNext;
            flatNext += 3;
        }
        Vec3 fn = v3(0, 1, 0);
        {
            const f32* a = pos + 3 * fc.v[0]; const f32* b = pos + 3 * fc.v[1]; const f32* c = pos + 3 * fc.v[2];
            Vec3 e1 = v3(b[0]-a[0], b[1]-a[1], b[2]-a[2]);
            Vec3 e2 = v3(c[0]-a[0], c[1]-a[1], c[2]-a[2]);
            fn = v3cross(e1, e2);
            f32 l = v3len(fn);
            if (l > 1e-9f) fn = v3(fn.x / l, fn.y / l, fn.z / l);
        }
        for (int k = 0; k < 3; k++) {
            const f32* a = pos + 3 * fc.v[k];
            Corner& o = dst[k];
            o.pos = v3(a[0], a[1], a[2]);
            if (fc.n[k] != 0xFFFFFFFFu && iN) {
                const f32* nn = nrs + 3 * fc.n[k];
                f32 l = sqrtf(nn[0]*nn[0] + nn[1]*nn[1] + nn[2]*nn[2]);
                o.nrm = (l > 1e-9f) ? Vec3{ nn[0]/l, nn[1]/l, nn[2]/l } : fn;
            } else o.nrm = fn;
            if (fc.t[k] != 0xFFFFFFFFu && iT) {
                f32 u = uvs[2 * fc.t[k]];
                f32 v = uvs[2 * fc.t[k] + 1];
                o.uv = Vec2{ u, negativeV ? -v : 1.0f - v };
            } else o.uv = Vec2{ 0, 0 };
            o.prim = fc.prim;
            for (int ax = 0; ax < 3; ax++) {
                f32 pv = (&o.pos.x)[ax];
                if (pv < (f32)m->bbox[ax]) m->bbox[ax] = pv;
                if (pv > (f32)m->bbox[3 + ax]) m->bbox[3 + ax] = pv;
            }
        }
        m->referencedVerts += 3;
    }

    ts_log(TS_LOG_INFO, "loaded %s: %u tris / %u targets / %u prims / %u nodes",
           path, m->triTotal, m->targetCount, m->primCount, m->nodeCount);
    return true;
}

// --------------------------------------------------------------------- dispatch

bool mesh_load_any(MeshDB* m, const char* path) {
    const char* dot = strrchr(path, '.');
    if (dot) {
        char ext[16]; size_t k = 0;
        for (; dot[1 + k] && k < 15; k++) {
            char c = dot[1 + k];
            ext[k] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
        }
        ext[k] = 0;
        if (!strcmp(ext, "stl")) {
            ts_log(TS_LOG_ERROR, "%s: STL is a triangle soup -- no UVs, no materials, so it can never "
                   "produce a paint target, and exporting against it would produce a skin the game "
                   "cannot use. Export .glb/.gltf/.obj instead (gamemodels3d offers all three).", path);
            return false;
        }
        if (!strcmp(ext, "obj")) return mesh_load_obj(m, path);
    }
    return mesh_load_glb(m, path);   // .glb and .gltf (cgltf parses both; uri buffers/images resolved)
}
void mesh_free(MeshDB* m) { arena_free(&m->arena); ZeroMemory(m, sizeof(*m)); }

u32 mesh_target_tri_count(const MeshDB* m, u32 t) {
    return (t < m->targetCount) ? m->targets[t].triCount : 0;
}

void mesh_report(const MeshDB* m) {
    ts_log(TS_LOG_INFO, "triangles: %u authored, %u paintable, %u untextured (%u prims)",
           m->triAuthored, m->triTotal, m->flatTris, m->flatPrims);
    // Which parts are untextured matters: those are the ones a user will perceive as
    // "missing skin". Print them by part name.
    for (u32 i = 0; i < m->primCount; i++) {
        if (m->prims[i].target >= 0) continue;
        const char* part = (m->prims[i].node >= 0 && m->prims[i].node < 256 && m->nodes[m->prims[i].node].isPart)
                             ? m->nodes[m->prims[i].node].part : "(unnamed)";
        ts_log(TS_LOG_INFO, "  untextured prim %u: node part '%s', %u tris, color (%.2f %.2f %.2f / a %.2f)",
               i, part, m->prims[i].triCount, m->prims[i].color[0], m->prims[i].color[1],
               m->prims[i].color[2], m->prims[i].color[3]);
    }
    if (m->referencedVerts > m->storedVerts) {
        // Wavefront files share v across faces, so corners legitimately exceed stored
        // vertices; the "dead %" metric only applies to the GLB's per-corner authoring.
        ts_log(TS_LOG_INFO, "stored verts %u -> referenced corners %u (shared-vertex file)",
               m->storedVerts, m->referencedVerts);
    } else {
        ts_log(TS_LOG_INFO, "stored verts %u -> referenced corners %u (%.1f%% dead)",
               m->storedVerts, m->referencedVerts,
               m->storedVerts ? 100.0 * (1.0 - (f64)m->referencedVerts / m->storedVerts) : 0.0);
    }
    ts_log(TS_LOG_INFO, "bbox [%.2f %.2f %.2f] .. [%.2f %.2f %.2f]",
           m->bbox[0], m->bbox[1], m->bbox[2], m->bbox[3], m->bbox[4], m->bbox[5]);
    u32 parts = 0;
    for (u32 i = 0; i < m->nodeCount; i++) if (m->nodes[i].isPart) parts++;
    ts_log(TS_LOG_INFO, "nodes with vehicle#<part> names: %u / %u", parts, m->nodeCount);
    for (u32 t = 0; t < m->targetCount; t++) {
        // how many distinct primitives feed this target? that is the shared-atlas degree
        u32 primHits[TS_MAX_PRIMS]; u32 nPrim = 0;
        for (u32 i = 0; i < m->primCount; i++) {
            if ((i32)t != m->prims[i].target) continue;
            bool seen = false;
            for (u32 k = 0; k < nPrim; k++) if (primHits[k] == i) { seen = true; break; }
            if (!seen && nPrim < TS_MAX_PRIMS) primHits[nPrim++] = i;
        }
        ts_log(TS_LOG_INFO, "  target %u: %ux%u  tris %7u  prims %u  img %d  %s",
               t, m->targets[t].res, m->targets[t].h, m->targets[t].triCount, nPrim,
               m->targets[t].imageIndex, m->targets[t].mtlName);
    }
}
