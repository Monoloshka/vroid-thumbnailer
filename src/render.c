/* render.c - software preview of a VRM model.

   The model is drawn in its rest pose with an orthographic camera in front
   of it: base colour texture and factor, alpha modes OPAQUE / MASK / BLEND,
   and a soft light from the front so shapes stay readable. Rendering happens
   at twice the requested size and is box-filtered down for anti-aliasing.

   SPDX-License-Identifier: CC0-1.0 */
#include "render.h"
#include "image.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_NODES     65536
#define MAX_DEPTH     256
#define MAX_TEX_SIZE  1024
#define MAX_TRIANGLES (8u * 1024u * 1024u)
#define MAX_VERTICES  (8u * 1024u * 1024u)   /* ~200 MB of vertex data */
/* Pixels the rasterizer may visit in total (bounding boxes of the drawn
   triangles). Real models stay far below; past it the file is treated as
   having no preview, so a few large triangles repeated millions of times
   cannot keep the thumbnailer busy for hours. */
#define RASTER_BUDGET (1500ull * 1000ull * 1000ull)

typedef struct { float m[16]; } mat4;   /* column-major, like glTF */

typedef struct {
    float x, y, z;      /* view space: x right, y up, z towards the viewer */
    float u, v;
    float light;
} vertex;

typedef struct {
    uint32_t a, b, c;
    int material;
    float depth;        /* centroid depth, for sorting blended triangles */
} triangle;

enum { ALPHA_OPAQUE, ALPHA_MASK, ALPHA_BLEND };

typedef struct {
    float factor[4];
    long image;         /* -1: no texture */
    int alpha_mode;
    float cutoff;
    int double_sided;
    GdkPixbuf *tex;
    int tex_tried;
} material;

typedef struct {
    vertex *v;
    size_t nv, capv;
    triangle *t;
    size_t nt, capt;
} mesh_soup;

/* ---------- matrices ---------- */

static mat4 mat_identity(void) {
    mat4 r;
    memset(&r, 0, sizeof(r));
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1;
    return r;
}

static mat4 mat_mul(const mat4 *a, const mat4 *b) {
    mat4 r;
    int i, j, k;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++) {
            float s = 0;
            for (k = 0; k < 4; k++) s += a->m[k * 4 + j] * b->m[i * 4 + k];
            r.m[i * 4 + j] = s;
        }
    return r;
}

static void mat_point(const mat4 *m, const float *p, float *o) {
    int j;
    for (j = 0; j < 3; j++)
        o[j] = m->m[j] * p[0] + m->m[4 + j] * p[1] + m->m[8 + j] * p[2] + m->m[12 + j];
}

static void mat_dir(const mat4 *m, const float *p, float *o) {
    int j;
    for (j = 0; j < 3; j++)
        o[j] = m->m[j] * p[0] + m->m[4 + j] * p[1] + m->m[8 + j] * p[2];
}

static int read_floats(const json *arr, float *out, int n) {
    int k;
    if (json_len(arr) != n) return 0;
    for (k = 0; k < n; k++) out[k] = (float)json_num(json_at(arr, k), 0);
    return 1;
}

static mat4 node_local(const json *node) {
    mat4 r = mat_identity();
    float t[3] = {0, 0, 0}, q[4] = {0, 0, 0, 1}, s[3] = {1, 1, 1};
    float x, y, z, w;
    if (read_floats(json_get(node, "matrix"), r.m, 16)) return r;
    read_floats(json_get(node, "translation"), t, 3);
    read_floats(json_get(node, "rotation"), q, 4);
    read_floats(json_get(node, "scale"), s, 3);
    x = q[0]; y = q[1]; z = q[2]; w = q[3];
    r.m[0] = (1 - 2 * (y * y + z * z)) * s[0];
    r.m[1] = (2 * (x * y + z * w)) * s[0];
    r.m[2] = (2 * (x * z - y * w)) * s[0];
    r.m[4] = (2 * (x * y - z * w)) * s[1];
    r.m[5] = (1 - 2 * (x * x + z * z)) * s[1];
    r.m[6] = (2 * (y * z + x * w)) * s[1];
    r.m[8] = (2 * (x * z + y * w)) * s[2];
    r.m[9] = (2 * (y * z - x * w)) * s[2];
    r.m[10] = (1 - 2 * (x * x + y * y)) * s[2];
    r.m[12] = t[0]; r.m[13] = t[1]; r.m[14] = t[2];
    return r;
}

typedef struct {
    const json *nodes;
    int count;
    int *parent;
    mat4 *world;
    unsigned char *done;
} scene_graph;

static int graph_init(scene_graph *sg, const json *root) {
    int n, c;
    sg->nodes = json_get(root, "nodes");
    sg->count = json_len(sg->nodes);
    if (sg->count <= 0 || sg->count > MAX_NODES) return 0;
    sg->parent = (int *)malloc((size_t)sg->count * sizeof(int));
    sg->world = (mat4 *)malloc((size_t)sg->count * sizeof(mat4));
    sg->done = (unsigned char *)calloc((size_t)sg->count, 1);
    if (!sg->parent || !sg->world || !sg->done) return 0;
    for (n = 0; n < sg->count; n++) sg->parent[n] = -1;
    for (n = 0; n < sg->count; n++) {
        const json *kids = json_get(json_at(sg->nodes, n), "children");
        for (c = 0; c < json_len(kids); c++) {
            long k = json_int(json_at(kids, c), -1);
            if (k >= 0 && k < sg->count && k != n && sg->parent[k] < 0) sg->parent[k] = n;
        }
    }
    return 1;
}

static void graph_free(scene_graph *sg) {
    free(sg->parent);
    free(sg->world);
    free(sg->done);
}

static mat4 node_world(scene_graph *sg, int n) {
    int chain[MAX_DEPTH], depth = 0, k;
    mat4 acc;
    if (n < 0 || n >= sg->count) return mat_identity();
    /* Walk up to the first node with a known world matrix. */
    while (n >= 0 && !sg->done[n] && depth < MAX_DEPTH) {
        chain[depth++] = n;
        n = sg->parent[n];
    }
    acc = (n >= 0 && sg->done[n]) ? sg->world[n] : mat_identity();
    for (k = depth - 1; k >= 0; k--) {
        mat4 local = node_local(json_at(sg->nodes, chain[k]));
        acc = mat_mul(&acc, &local);
        sg->world[chain[k]] = acc;
        sg->done[chain[k]] = 1;
    }
    return acc;
}

/* ---------- humanoid ---------- */

static long bone_node(const json *root, const char *bone) {
    const json *ext = json_get(root, "extensions");
    const json *h1 = json_get(json_get(json_get(ext, "VRMC_vrm"), "humanoid"), "humanBones");
    const json *h0 = json_get(json_get(json_get(ext, "VRM"), "humanoid"), "humanBones");
    int k;
    if (h1) return json_int(json_get(json_get(h1, bone), "node"), -1);
    for (k = 0; k < json_len(h0); k++) {
        const char *name = json_str(json_get(json_at(h0, k), "bone"));
        if (name && strcmp(name, bone) == 0) return json_int(json_get(json_at(h0, k), "node"), -1);
    }
    return -1;
}

static int bone_pos(scene_graph *sg, const json *root, const char *bone, float *out) {
    long n = bone_node(root, bone);
    mat4 w;
    if (n < 0 || n >= sg->count) return 0;
    w = node_world(sg, (int)n);
    out[0] = w.m[12];
    out[1] = w.m[13];
    out[2] = w.m[14];
    return 1;
}

/* +1 when the model looks towards +Z (VRM 1.0 convention), -1 for -Z
   (VRM 0.x). Decided from where the left and right limbs are, so converted
   models that ignore the convention still face the camera. */
static int facing(scene_graph *sg, const json *root) {
    static const char *const pairs[][2] = {
        {"leftUpperArm", "rightUpperArm"}, {"leftHand", "rightHand"},
        {"leftUpperLeg", "rightUpperLeg"}, {"leftFoot", "rightFoot"},
        {"leftShoulder", "rightShoulder"}, {"leftEye", "rightEye"},
    };
    float score = 0, l[3], r[3];
    unsigned k;
    for (k = 0; k < sizeof(pairs) / sizeof(pairs[0]); k++)
        if (bone_pos(sg, root, pairs[k][0], l) && bone_pos(sg, root, pairs[k][1], r))
            score += l[0] - r[0];
    if (score > 1e-6f) return 1;    /* the model's left is on +X: it faces +Z */
    if (score < -1e-6f) return -1;
    return json_get(json_get(root, "extensions"), "VRMC_vrm") ? 1 : -1;
}

/* ---------- materials and textures ---------- */

static material *load_materials(const json *root, int *count) {
    const json *mats = json_get(root, "materials"), *textures = json_get(root, "textures");
    int n = json_len(mats), k;
    material *out = (material *)calloc((size_t)n + 1, sizeof(material));
    if (!out) return NULL;
    for (k = 0; k <= n; k++) {   /* the extra last one is the glTF default material */
        const json *m = k < n ? json_at(mats, k) : NULL;
        const json *pbr = json_get(m, "pbrMetallicRoughness");
        const char *mode = json_str(json_get(m, "alphaMode"));
        long tex = json_int(json_get(json_get(pbr, "baseColorTexture"), "index"), -1);
        material *o = &out[k];
        o->factor[0] = o->factor[1] = o->factor[2] = o->factor[3] = 1;
        read_floats(json_get(pbr, "baseColorFactor"), o->factor, 4);
        o->image = json_int(json_get(json_at(textures, tex), "source"), -1);
        o->alpha_mode = !mode ? ALPHA_OPAQUE : !strcmp(mode, "MASK") ? ALPHA_MASK
                      : !strcmp(mode, "BLEND") ? ALPHA_BLEND : ALPHA_OPAQUE;
        o->cutoff = (float)json_num(json_get(m, "alphaCutoff"), 0.5);
        o->double_sided = json_num(json_get(m, "doubleSided"), 0) != 0;
    }
    *count = n;
    return out;
}

static GdkPixbuf *decode_texture(const gltf *g, long image) {
    blob b;
    GdkPixbuf *dec, *pix = NULL;
    if (!gltf_image(g, image, &b)) return NULL;
    dec = image_decode(b.data, b.len, MAX_TEX_SIZE);
    free(b.data);
    if (dec) {
        pix = gdk_pixbuf_add_alpha(dec, FALSE, 0, 0, 0);   /* own RGBA copy */
        g_object_unref(dec);
    }
    if (pix && (gdk_pixbuf_get_n_channels(pix) != 4 || gdk_pixbuf_get_bits_per_sample(pix) != 8)) {
        g_object_unref(pix);
        pix = NULL;
    }
    return pix;
}

/* The same image is often used by several materials: decode it once. */
static GdkPixbuf *material_texture(const gltf *g, material *mats, int nmat, int k) {
    material *m = &mats[k];
    int j;
    if (m->tex_tried) return m->tex;
    m->tex_tried = 1;
    if (m->image < 0) return NULL;
    for (j = 0; j <= nmat; j++)
        if (j != k && mats[j].tex_tried && mats[j].image == m->image && mats[j].tex) {
            m->tex = (GdkPixbuf *)g_object_ref(mats[j].tex);
            return m->tex;
        }
    m->tex = decode_texture(g, m->image);
    return m->tex;
}

static void sample(GdkPixbuf *tex, float u, float v, float *rgba) {
    int w = gdk_pixbuf_get_width(tex), h = gdk_pixbuf_get_height(tex);
    int stride = gdk_pixbuf_get_rowstride(tex), x0, y0, x1, y1, c;
    const guchar *px = gdk_pixbuf_read_pixels(tex);
    float fx, fy, ax, ay;
    if (!isfinite(u) || !isfinite(v)) u = v = 0;
    fx = (u - floorf(u)) * (float)w - 0.5f;
    fy = (v - floorf(v)) * (float)h - 0.5f;
    x0 = (int)floorf(fx);
    y0 = (int)floorf(fy);
    ax = fx - (float)x0;
    ay = fy - (float)y0;
    x1 = (x0 + 1) % w; y1 = (y0 + 1) % h;
    x0 = (x0 % w + w) % w; y0 = (y0 % h + h) % h;
    x1 = (x1 + w) % w; y1 = (y1 + h) % h;
    for (c = 0; c < 4; c++) {
        float a = px[y0 * stride + x0 * 4 + c], b = px[y0 * stride + x1 * 4 + c];
        float d = px[y1 * stride + x0 * 4 + c], e = px[y1 * stride + x1 * 4 + c];
        rgba[c] = ((a + (b - a) * ax) * (1 - ay) + (d + (e - d) * ax) * ay) / 255.0f;
    }
}

/* ---------- geometry ---------- */

static int soup_reserve(mesh_soup *s, size_t nv, size_t nt) {
    if (s->nv + nv > s->capv) {
        size_t cap = (s->nv + nv) * 2;
        if (cap > MAX_VERTICES && s->nv + nv <= MAX_VERTICES) cap = MAX_VERTICES;
        vertex *p = (vertex *)realloc(s->v, cap * sizeof(vertex));
        if (!p) return 0;
        s->v = p;
        s->capv = cap;
    }
    if (s->nt + nt > s->capt) {
        size_t cap = (s->nt + nt) * 2;
        if (cap > MAX_TRIANGLES && s->nt + nt <= MAX_TRIANGLES) cap = MAX_TRIANGLES;
        triangle *p = (triangle *)realloc(s->t, cap * sizeof(triangle));
        if (!p) return 0;
        s->t = p;
        s->capt = cap;
    }
    return 1;
}

static void add_primitive(const gltf *g, const json *prim, const mat4 *model, int face,
                          int nmat, mesh_soup *s) {
    const json *attr = json_get(prim, "attributes");
    long mode = json_int(json_get(prim, "mode"), 4), mat = json_int(json_get(prim, "material"), -1);
    size_t npos = 0, nnorm = 0, nuv = 0, nidx = 0, k, base;
    float *pos, *norm = NULL, *uv = NULL;
    uint32_t *idx = NULL;
    static const float light_dir[3] = {0.25f, 0.45f, 0.86f};

    long apos = json_int(json_get(attr, "POSITION"), -1), anorm = json_int(json_get(attr, "NORMAL"), -1);
    long auv = json_int(json_get(attr, "TEXCOORD_0"), -1), aidx = json_int(json_get(prim, "indices"), -1);
    size_t want;

    if (mode != 4 || json_get(json_get(prim, "extensions"), "KHR_draco_mesh_compression")) return;
    /* Check the limits from the declared counts before reading anything, so
       a file cannot make us read large accessors over and over for nothing. */
    want = gltf_accessor_count(g, apos);
    if (!want || s->nv + want > MAX_VERTICES) return;
    if (json_get(prim, "indices") && s->nt + gltf_accessor_count(g, aidx) / 3 > MAX_TRIANGLES) return;
    pos = gltf_floats(g, apos, 3, &npos);
    if (!pos) return;
    if (gltf_accessor_count(g, anorm) == npos) norm = gltf_floats(g, anorm, 3, &nnorm);
    if (gltf_accessor_count(g, auv) == npos) uv = gltf_floats(g, auv, 2, &nuv);
    if (json_get(prim, "indices")) {
        idx = gltf_indices(g, aidx, &nidx);
        if (!idx) goto out;
    } else {
        nidx = npos - npos % 3;
    }
    if (nnorm != npos) { free(norm); norm = NULL; }
    if (nuv != npos) { free(uv); uv = NULL; }
    if (mat < 0 || mat >= nmat) mat = nmat;   /* default material */
    if (s->nt + nidx / 3 > MAX_TRIANGLES || s->nv + npos > MAX_VERTICES ||
        !soup_reserve(s, npos, nidx / 3))
        goto out;

    base = s->nv;
    for (k = 0; k < npos; k++) {
        float p[3], n[3] = {0, 0, 1}, len;
        vertex *v = &s->v[base + k];
        mat_point(model, pos + k * 3, p);
        v->x = p[0] * (float)face;
        v->y = p[1];
        v->z = p[2] * (float)face;
        v->u = uv ? uv[k * 2] : 0;
        v->v = uv ? uv[k * 2 + 1] : 0;
        if (norm) {
            mat_dir(model, norm + k * 3, n);
            n[0] *= (float)face;
            n[2] *= (float)face;
            len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (len > 1e-8f) { n[0] /= len; n[1] /= len; n[2] /= len; }
        }
        v->light = n[0] * light_dir[0] + n[1] * light_dir[1] + n[2] * light_dir[2];
    }
    s->nv += npos;
    for (k = 0; k + 2 < nidx; k += 3) {
        uint32_t a = idx ? idx[k] : (uint32_t)k, b = idx ? idx[k + 1] : (uint32_t)k + 1,
                 c = idx ? idx[k + 2] : (uint32_t)k + 2;
        triangle *t;
        if (a >= npos || b >= npos || c >= npos) continue;
        t = &s->t[s->nt++];
        t->a = (uint32_t)base + a;
        t->b = (uint32_t)base + b;
        t->c = (uint32_t)base + c;
        t->material = (int)mat;
        t->depth = (s->v[t->a].z + s->v[t->b].z + s->v[t->c].z) / 3;
    }
out:
    free(pos);
    free(norm);
    free(uv);
    free(idx);
}

/* Skinned meshes are drawn in their bind pose: joint world * inverse bind. */
static mat4 skinned_model(const gltf *g, scene_graph *sg, long skin_index, int fallback_node) {
    const json *skin = json_at(json_get(g->root, "skins"), skin_index);
    long joint = json_int(json_at(json_get(skin, "joints"), 0), -1);
    long ibm_acc = json_int(json_get(skin, "inverseBindMatrices"), -1);
    size_t n = 0;
    float *ibm;
    mat4 jw, inv, r;
    if (joint < 0 || joint >= sg->count) return node_world(sg, fallback_node);
    jw = node_world(sg, (int)joint);
    ibm = ibm_acc >= 0 ? gltf_floats_n(g, ibm_acc, 16, 1, &n) : NULL;   /* joint 0 only */
    if (!ibm || !n) { free(ibm); return jw; }
    memcpy(inv.m, ibm, sizeof(inv.m));
    free(ibm);
    r = mat_mul(&jw, &inv);
    return r;
}

static void collect(const gltf *g, scene_graph *sg, int face, int nmat, mesh_soup *s) {
    const json *meshes = json_get(g->root, "meshes");
    int n, p;
    for (n = 0; n < sg->count; n++) {
        const json *node = json_at(sg->nodes, n);
        const json *mesh = json_at(meshes, json_int(json_get(node, "mesh"), -1));
        const json *prims = json_get(mesh, "primitives");
        long skin = json_int(json_get(node, "skin"), -1);
        mat4 model;
        if (!mesh) continue;
        model = skin >= 0 ? skinned_model(g, sg, skin, n) : node_world(sg, n);
        for (p = 0; p < json_len(prims); p++)
            add_primitive(g, json_at(prims, p), &model, face, nmat, s);
    }
}

/* ---------- framing ---------- */

static int cmp_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

/* Bounds that ignore the outermost 0.2 % of vertices, so a stray far-away
   vertex does not shrink the model to a dot. */
static void robust_bounds(const mesh_soup *s, float *lo, float *hi, int axis) {
    size_t n = s->nv, step = n > 200000 ? n / 200000 : 1, m = 0, k, cut;
    float *vals = (float *)malloc((n / step + 1) * sizeof(float));
    if (!vals) { *lo = -1; *hi = 1; return; }
    for (k = 0; k < n; k += step) vals[m++] = axis ? s->v[k].y : s->v[k].x;
    qsort(vals, m, sizeof(float), cmp_float);
    cut = m / 500;
    *lo = vals[cut];
    *hi = vals[m - 1 - cut];
    free(vals);
}

/* ---------- rasterizer ---------- */

typedef struct {
    int size;
    float *rgba;    /* premultiplied */
    float *depth;
    uint64_t work;  /* pixels visited so far, see RASTER_BUDGET */
} target;

static float edge(float ax, float ay, float bx, float by, float px, float py) {
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

static void draw_triangle(target *tg, const gltf *g, material *mats, int nmat,
                          const vertex *va, const vertex *vb, const vertex *vc, int mi,
                          float ox, float oy, float scale, int blend) {
    material *m = &mats[mi];
    GdkPixbuf *tex = material_texture(g, mats, nmat, mi);
    float ax = (va->x - ox) * scale, ay = (oy - va->y) * scale;
    float bx = (vb->x - ox) * scale, by = (oy - vb->y) * scale;
    float cx = (vc->x - ox) * scale, cy = (oy - vc->y) * scale;
    float area = edge(ax, ay, bx, by, cx, cy);
    int x0, x1, y0, y1, x, y;
    float la, lb, lc;

    if (fabsf(area) < 1e-12f || !isfinite(area)) return;
    /* Screen y points down, so a front face (counter-clockwise) has area < 0. */
    if (!m->double_sided && area > 0) return;
    x0 = (int)floorf(fminf(ax, fminf(bx, cx)));
    x1 = (int)ceilf(fmaxf(ax, fmaxf(bx, cx)));
    y0 = (int)floorf(fminf(ay, fminf(by, cy)));
    y1 = (int)ceilf(fmaxf(ay, fmaxf(by, cy)));
    if (x1 < 0 || y1 < 0 || x0 >= tg->size || y0 >= tg->size) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= tg->size) x1 = tg->size - 1;
    if (y1 >= tg->size) y1 = tg->size - 1;
    tg->work += (uint64_t)(x1 - x0 + 1) * (uint64_t)(y1 - y0 + 1);
    if (tg->work > RASTER_BUDGET) return;

    /* Toon-like soft light: mostly flat colour, slightly darker away from the light. */
    la = 0.78f + 0.22f * (m->double_sided ? fabsf(va->light) : fmaxf(0, va->light));
    lb = 0.78f + 0.22f * (m->double_sided ? fabsf(vb->light) : fmaxf(0, vb->light));
    lc = 0.78f + 0.22f * (m->double_sided ? fabsf(vc->light) : fmaxf(0, vc->light));

    for (y = y0; y <= y1; y++) {
        float py = (float)y + 0.5f;
        for (x = x0; x <= x1; x++) {
            float px = (float)x + 0.5f, w0, w1, w2, z, c[4], l, *dst;
            size_t at = (size_t)y * (size_t)tg->size + (size_t)x;
            w0 = edge(bx, by, cx, cy, px, py) / area;
            w1 = edge(cx, cy, ax, ay, px, py) / area;
            w2 = 1 - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            z = w0 * va->z + w1 * vb->z + w2 * vc->z;
            if (z <= tg->depth[at]) continue;
            if (tex) sample(tex, w0 * va->u + w1 * vb->u + w2 * vc->u,
                            w0 * va->v + w1 * vb->v + w2 * vc->v, c);
            else c[0] = c[1] = c[2] = c[3] = 1;
            c[0] *= m->factor[0];
            c[1] *= m->factor[1];
            c[2] *= m->factor[2];
            c[3] *= m->factor[3];
            if (m->alpha_mode == ALPHA_MASK) {
                if (c[3] < m->cutoff) continue;
                c[3] = 1;
            } else if (m->alpha_mode == ALPHA_OPAQUE) {
                c[3] = 1;
            }
            if (c[3] <= 0.004f) continue;
            l = w0 * la + w1 * lb + w2 * lc;
            dst = tg->rgba + at * 4;
            if (blend) {
                float a = c[3];
                dst[0] = c[0] * l * a + dst[0] * (1 - a);
                dst[1] = c[1] * l * a + dst[1] * (1 - a);
                dst[2] = c[2] * l * a + dst[2] * (1 - a);
                dst[3] = a + dst[3] * (1 - a);
            } else {
                dst[0] = c[0] * l;
                dst[1] = c[1] * l;
                dst[2] = c[2] * l;
                dst[3] = 1;
                tg->depth[at] = z;
            }
        }
    }
}

static int cmp_depth(const void *a, const void *b) {
    float x = ((const triangle *)a)->depth, y = ((const triangle *)b)->depth;
    return (x > y) - (x < y);
}

static GdkPixbuf *downsample(const target *tg, int out_size) {
    GdkPixbuf *pix = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, out_size, out_size);
    int f = tg->size / out_size, x, y, i, j, c, stride;
    guchar *px;
    if (!pix) return NULL;
    px = gdk_pixbuf_get_pixels(pix);
    stride = gdk_pixbuf_get_rowstride(pix);
    for (y = 0; y < out_size; y++)
        for (x = 0; x < out_size; x++) {
            float acc[4] = {0, 0, 0, 0};
            guchar *o = px + y * stride + x * 4;
            for (j = 0; j < f; j++)
                for (i = 0; i < f; i++) {
                    const float *s = tg->rgba + ((size_t)(y * f + j) * (size_t)tg->size + (size_t)(x * f + i)) * 4;
                    for (c = 0; c < 4; c++) acc[c] += s[c];
                }
            for (c = 0; c < 4; c++) acc[c] /= (float)(f * f);
            for (c = 0; c < 3; c++) {
                float v = acc[3] > 0 ? acc[c] / acc[3] : 0;
                o[c] = (guchar)(fminf(1, fmaxf(0, v)) * 255 + 0.5f);
            }
            o[3] = (guchar)(fminf(1, acc[3]) * 255 + 0.5f);
        }
    return pix;
}

GdkPixbuf *vrm_render(const gltf *g, int size, frame_mode mode) {
    scene_graph sg;
    mesh_soup s;
    material *mats = NULL;
    target tg = {0, NULL, NULL, 0};
    GdkPixbuf *out = NULL;
    int nmat = 0, face, ss = size <= 256 ? 3 : 2, k;
    float xlo, xhi, ylo, yhi, span, ox, oy, scale, head[3];
    size_t t, npix;

    memset(&sg, 0, sizeof(sg));
    memset(&s, 0, sizeof(s));
    if (size < 1 || !graph_init(&sg, g->root)) goto out;
    face = facing(&sg, g->root);
    mats = load_materials(g->root, &nmat);
    if (!mats) goto out;
    collect(g, &sg, face, nmat, &s);
    if (!s.nt) goto out;

    robust_bounds(&s, &xlo, &xhi, 0);
    robust_bounds(&s, &ylo, &yhi, 1);
    if (!(xhi > xlo) || !(yhi > ylo)) goto out;
    if (mode == FRAME_PORTRAIT && bone_pos(&sg, g->root, "head", head) && head[1] < yhi &&
        head[1] > ylo) {
        /* Head and shoulders: from the top of the model down to a bit
           below the neck, centred on the head. */
        float top = yhi, h = (top - head[1]) * 2.6f;
        if (h > yhi - ylo) h = yhi - ylo;
        span = h * 1.04f;
        ox = head[0] * (float)face - span / 2;
        oy = top + h * 0.03f;
    } else {
        float w = xhi - xlo, h = yhi - ylo;
        span = (w > h ? w : h) * 1.04f;
        ox = (xlo + xhi) / 2 - span / 2;
        oy = (ylo + yhi) / 2 + span / 2;
    }

    while (ss > 1 && size * ss > 2048) ss--;   /* keep the buffers under ~80 MB */
    tg.size = size * ss;
    npix = (size_t)tg.size * (size_t)tg.size;
    tg.rgba = (float *)calloc(npix * 4, sizeof(float));
    tg.depth = (float *)malloc(npix * sizeof(float));
    if (!tg.rgba || !tg.depth) goto out;
    for (t = 0; t < npix; t++) tg.depth[t] = -INFINITY;
    scale = (float)tg.size / span;

    for (t = 0; t < s.nt && tg.work <= RASTER_BUDGET; t++) {
        const triangle *tr = &s.t[t];
        if (mats[tr->material].alpha_mode == ALPHA_BLEND) continue;
        draw_triangle(&tg, g, mats, nmat, &s.v[tr->a], &s.v[tr->b], &s.v[tr->c],
                      tr->material, ox, oy, scale, 0);
    }
    /* Blended surfaces last, far to near, without writing depth. */
    {
        size_t nb = 0;
        for (t = 0; t < s.nt; t++)
            if (mats[s.t[t].material].alpha_mode == ALPHA_BLEND) s.t[nb++] = s.t[t];
        qsort(s.t, nb, sizeof(triangle), cmp_depth);
        for (t = 0; t < nb && tg.work <= RASTER_BUDGET; t++)
            draw_triangle(&tg, g, mats, nmat, &s.v[s.t[t].a], &s.v[s.t[t].b], &s.v[s.t[t].c],
                          s.t[t].material, ox, oy, scale, 1);
    }

    for (t = 0; t < npix; t++)
        if (tg.rgba[t * 4 + 3] > 0) break;
    if (tg.work > RASTER_BUDGET) goto out;   /* see RASTER_BUDGET */
    if (t < npix) out = downsample(&tg, size);

out:
    if (mats)
        for (k = 0; k <= nmat; k++)
            if (mats[k].tex) g_object_unref(mats[k].tex);
    free(mats);
    free(s.v);
    free(s.t);
    free(tg.rgba);
    free(tg.depth);
    graph_free(&sg);
    return out;
}
