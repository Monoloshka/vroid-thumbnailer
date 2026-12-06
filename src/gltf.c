/* gltf.c - binary glTF (.glb / .vrm) access.
   SPDX-License-Identifier: CC0-1.0 */
#include "gltf.h"

#include <stdlib.h>
#include <string.h>

#define CHUNK_JSON 0x4E4F534Au
#define CHUNK_BIN  0x004E4942u
#define MAX_ELEMENTS (32u * 1024u * 1024u)

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int gltf_open(gltf *g, const source *src) {
    unsigned char hdr[12], ch[8];
    uint64_t off, end, json_off = 0, json_len = 0;
    char *text;

    memset(g, 0, sizeof(*g));
    g->src = src;
    if (!source_read(src, 0, hdr, 12) || memcmp(hdr, "glTF", 4) != 0 || le32(hdr + 4) != 2)
        return 0;
    end = le32(hdr + 8);
    if (end > src->size || end < 20) end = src->size;

    for (off = 12; off + 8 <= end;) {
        uint32_t len, type;
        if (!source_read(src, off, ch, 8)) return 0;
        len = le32(ch);
        type = le32(ch + 4);
        if (off + 8 + len > end) break;
        if (type == CHUNK_JSON && !json_len) { json_off = off + 8; json_len = len; }
        else if (type == CHUNK_BIN && !g->bin_len) { g->bin_off = off + 8; g->bin_len = len; }
        off += 8 + (uint64_t)len;
        off = (off + 3) & ~(uint64_t)3;   /* chunks are 4-byte aligned */
    }
    if (!json_len || json_len > LIMIT_JSON) return 0;
    text = (char *)malloc((size_t)json_len);
    if (!text) return 0;
    if (!source_read(src, json_off, text, (size_t)json_len)) { free(text); return 0; }
    g->root = json_parse(text, (size_t)json_len);
    free(text);
    return g->root != NULL;
}

void gltf_close(gltf *g) {
    json_free(g->root);
    g->root = NULL;
}

/* Absolute file range of bufferViews[index] inside the BIN chunk. */
static int buffer_view(const gltf *g, long index, uint64_t *off, uint64_t *len, uint64_t *stride) {
    const json *bv = json_at(json_get(g->root, "bufferViews"), index);
    long buf, boff, blen;
    if (!bv || !g->bin_len) return 0;
    buf = json_int(json_get(bv, "buffer"), -1);
    boff = json_int(json_get(bv, "byteOffset"), 0);
    blen = json_int(json_get(bv, "byteLength"), -1);
    /* The GLB BIN chunk is buffer 0, the one without a uri. */
    if (buf != 0 || json_get(json_at(json_get(g->root, "buffers"), 0), "uri")) return 0;
    if (boff < 0 || blen <= 0 || (uint64_t)boff + (uint64_t)blen > g->bin_len) return 0;
    *off = g->bin_off + (uint64_t)boff;
    *len = (uint64_t)blen;
    if (stride) {
        /* glTF allows 4..252 (absent: packed). A negative value would wrap to
           a huge stride and overflow the span computed from it. */
        long s = json_int(json_get(bv, "byteStride"), 0);
        if (s < 0 || s > 252) return 0;
        *stride = (uint64_t)s;
    }
    return 1;
}

int gltf_image(const gltf *g, long index, blob *out) {
    const json *img = json_at(json_get(g->root, "images"), index);
    uint64_t off, len;
    out->data = NULL;
    out->len = 0;
    if (!img || !buffer_view(g, json_int(json_get(img, "bufferView"), -1), &off, &len, NULL))
        return 0;
    if (len > LIMIT_IMAGE) return 0;
    out->data = (unsigned char *)malloc((size_t)len);
    if (!out->data) return 0;
    if (!source_read(g->src, off, out->data, (size_t)len)) {
        free(out->data);
        out->data = NULL;
        return 0;
    }
    out->len = (size_t)len;
    return 1;
}

int gltf_vrm_thumbnail(const gltf *g, blob *out) {
    const json *ext = json_get(g->root, "extensions");
    long image = json_int(json_get(json_get(json_get(ext, "VRMC_vrm"), "meta"), "thumbnailImage"), -1);
    if (image < 0) {
        long tex = json_int(json_get(json_get(json_get(ext, "VRM"), "meta"), "texture"), -1);
        image = json_int(json_get(json_at(json_get(g->root, "textures"), tex), "source"), -1);
    }
    out->data = NULL;
    out->len = 0;
    return image >= 0 && gltf_image(g, image, out);
}

static int type_components(const char *t) {
    if (!t) return 0;
    if (!strcmp(t, "SCALAR")) return 1;
    if (!strcmp(t, "VEC2")) return 2;
    if (!strcmp(t, "VEC3")) return 3;
    if (!strcmp(t, "VEC4")) return 4;
    if (!strcmp(t, "MAT4")) return 16;
    return 0;
}

static int component_size(long ct) {
    switch (ct) {
    case 5120: case 5121: return 1;
    case 5122: case 5123: return 2;
    case 5125: case 5126: return 4;
    default: return 0;
    }
}

static double component_value(const unsigned char *p, long ct, int normalized) {
    switch (ct) {
    case 5120: { signed char v = (signed char)p[0]; return normalized ? (v < -127 ? -1.0 : v / 127.0) : v; }
    case 5121: return normalized ? p[0] / 255.0 : p[0];
    case 5122: { short v = (short)(p[0] | (p[1] << 8)); return normalized ? (v < -32767 ? -1.0 : v / 32767.0) : v; }
    case 5123: { unsigned v = (unsigned)(p[0] | (p[1] << 8)); return normalized ? v / 65535.0 : v; }
    case 5125: return (double)le32(p);
    case 5126: { float f; uint32_t u = le32(p); memcpy(&f, &u, 4); return f; }
    default: return 0;
    }
}

/* Reads the raw bytes of an accessor. *stride is the distance between
   elements, *esize the size of one element. */
size_t gltf_accessor_count(const gltf *g, long index) {
    long n = json_int(json_get(json_at(json_get(g->root, "accessors"), index), "count"), 0);
    return n > 0 ? (size_t)n : 0;
}

/* Only the first `max` elements are read; the whole range is still checked. */
static unsigned char *accessor_bytes(const gltf *g, long index, size_t max, int *ncomp, long *ctype,
                                     int *normalized, size_t *count, size_t *stride) {
    const json *acc = json_at(json_get(g->root, "accessors"), index);
    uint64_t off, len, bstride, aoff, cnt, esize, span;
    unsigned char *buf;
    int cs;

    if (!acc) return NULL;
    *ncomp = type_components(json_str(json_get(acc, "type")));
    *ctype = json_int(json_get(acc, "componentType"), 0);
    *normalized = json_num(json_get(acc, "normalized"), 0) != 0;
    cs = component_size(*ctype);
    cnt = (uint64_t)json_int(json_get(acc, "count"), 0);
    aoff = (uint64_t)json_int(json_get(acc, "byteOffset"), 0);
    if (!*ncomp || !cs || !cnt || cnt > MAX_ELEMENTS) return NULL;
    if (!buffer_view(g, json_int(json_get(acc, "bufferView"), -1), &off, &len, &bstride)) return NULL;
    esize = (uint64_t)*ncomp * (uint64_t)cs;
    if (!bstride) bstride = esize;
    if (bstride < esize) return NULL;
    span = bstride * (cnt - 1) + esize;
    if (aoff > len || span > len - aoff) return NULL;
    if (cnt > max) {
        cnt = max;
        span = bstride * (cnt - 1) + esize;
    }
    buf = (unsigned char *)malloc((size_t)span);
    if (!buf) return NULL;
    if (!source_read(g->src, off + aoff, buf, (size_t)span)) { free(buf); return NULL; }
    *count = (size_t)cnt;
    *stride = (size_t)bstride;
    return buf;
}

float *gltf_floats(const gltf *g, long index, int want, size_t *count) {
    return gltf_floats_n(g, index, want, MAX_ELEMENTS, count);
}

float *gltf_floats_n(const gltf *g, long index, int want, size_t max, size_t *count) {
    int ncomp, norm, cs, c;
    long ct;
    size_t n, stride, i;
    unsigned char *raw;
    if (!max) return NULL;
    raw = accessor_bytes(g, index, max, &ncomp, &ct, &norm, &n, &stride);
    float *out;
    if (!raw) return NULL;
    if (ncomp != want) { free(raw); return NULL; }
    cs = component_size(ct);
    out = (float *)malloc(n * (size_t)want * sizeof(float));
    if (!out) { free(raw); return NULL; }
    for (i = 0; i < n; i++)
        for (c = 0; c < want; c++)
            out[i * (size_t)want + (size_t)c] =
                (float)component_value(raw + i * stride + (size_t)c * (size_t)cs, ct, norm);
    free(raw);
    *count = n;
    return out;
}

uint32_t *gltf_indices(const gltf *g, long index, size_t *count) {
    int ncomp, norm;
    long ct;
    size_t n, stride, i;
    unsigned char *raw = accessor_bytes(g, index, MAX_ELEMENTS, &ncomp, &ct, &norm, &n, &stride);
    uint32_t *out;
    if (!raw) return NULL;
    if (ncomp != 1 || (ct != 5121 && ct != 5123 && ct != 5125)) { free(raw); return NULL; }
    out = (uint32_t *)malloc(n * sizeof(uint32_t));
    if (!out) { free(raw); return NULL; }
    for (i = 0; i < n; i++)
        out[i] = (uint32_t)component_value(raw + i * stride, ct, 0);
    free(raw);
    *count = n;
    return out;
}
