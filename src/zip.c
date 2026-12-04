/* zip.c - preview image from ZIP based VRoid containers.

   .vroid / .vroidcustomitem store a ready thumbnail (thumbnails/thumbnail.*).
   .xwear / .xavatar store none; for them XItem.json is read and the base
   colour (_MainTex) texture of a clothing, hair, face or body material is
   used instead. Textures that serve as normal map, MatCap, emission and the
   like anywhere in the file are never picked.

   SPDX-License-Identifier: CC0-1.0 */
#include "source.h"
#include "json.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

#define MAX_ENTRIES   65535u
#define MAX_CDIR      (16u * 1024u * 1024u)
#define EOCD_SEARCH   (65535u + 22u)

typedef struct {
    char *name;
    unsigned method;
    uint64_t csize, usize, header;
} entry;

typedef struct {
    entry *e;
    unsigned count;
} zipdir;

static uint32_t le16(const unsigned char *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t le32(const unsigned char *p) { return le16(p) | (le16(p + 2) << 16); }
static uint64_t le64(const unsigned char *p) { return le32(p) | ((uint64_t)le32(p + 4) << 32); }

static int ends_with_ci(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcasecmp(s + a - b, suffix) == 0;
}

static int contains_ci(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    for (; *hay; hay++)
        if (strncasecmp(hay, needle, n) == 0) return 1;
    return 0;
}

static void dir_free(zipdir *d) {
    unsigned k;
    for (k = 0; k < d->count; k++) free(d->e[k].name);
    free(d->e);
    d->e = NULL;
    d->count = 0;
}

/* ZIP64 extra field: replaces the 32-bit values that are 0xFFFFFFFF. */
static void apply_zip64(entry *e, const unsigned char *x, unsigned xlen,
                        int need_u, int need_c, int need_h) {
    unsigned p = 0;
    while (p + 4 <= xlen) {
        unsigned id = le16(x + p), sz = le16(x + p + 2), q = p + 4;
        if (p + 4 + sz > xlen) return;
        if (id == 1) {
            if (need_u && q + 8 <= p + 4 + sz) { e->usize = le64(x + q); q += 8; }
            if (need_c && q + 8 <= p + 4 + sz) { e->csize = le64(x + q); q += 8; }
            if (need_h && q + 8 <= p + 4 + sz) { e->header = le64(x + q); }
            return;
        }
        p += 4 + sz;
    }
}

static int read_dir(const source *src, zipdir *d) {
    unsigned char *tail, *cd;
    size_t taillen;
    long eocd = -1, k;
    uint64_t cdoff, cdsize, nent;
    unsigned pos = 0;

    d->e = NULL;
    d->count = 0;
    if (src->size < 22) return 0;
    taillen = src->size < EOCD_SEARCH ? (size_t)src->size : EOCD_SEARCH;
    tail = (unsigned char *)malloc(taillen);
    if (!tail) return 0;
    if (!source_read(src, src->size - taillen, tail, taillen)) { free(tail); return 0; }
    for (k = (long)taillen - 22; k >= 0; k--)
        if (le32(tail + k) == 0x06054b50u) { eocd = k; break; }
    if (eocd < 0) { free(tail); return 0; }

    nent = le16(tail + eocd + 10);
    cdsize = le32(tail + eocd + 12);
    cdoff = le32(tail + eocd + 16);
    if (nent == 0xFFFF || cdsize == 0xFFFFFFFFu || cdoff == 0xFFFFFFFFu) {
        unsigned char rec[56];
        uint64_t recoff;
        if (eocd < 20 || le32(tail + eocd - 20) != 0x07064b50u) { free(tail); return 0; }
        recoff = le64(tail + eocd - 20 + 8);
        if (!source_read(src, recoff, rec, sizeof(rec)) || le32(rec) != 0x06064b50u) {
            free(tail);
            return 0;
        }
        nent = le64(rec + 32);
        cdsize = le64(rec + 40);
        cdoff = le64(rec + 48);
    }
    free(tail);
    if (!cdsize || cdsize > MAX_CDIR || nent > MAX_ENTRIES) return 0;

    cd = (unsigned char *)malloc((size_t)cdsize);
    if (!cd) return 0;
    if (!source_read(src, cdoff, cd, (size_t)cdsize)) { free(cd); return 0; }
    d->e = (entry *)calloc((size_t)nent + 1, sizeof(entry));
    if (!d->e) { free(cd); return 0; }

    while (pos + 46 <= cdsize && d->count < nent && le32(cd + pos) == 0x02014b50u) {
        unsigned nlen = le16(cd + pos + 28), xlen = le16(cd + pos + 30), clen = le16(cd + pos + 32);
        entry *e = &d->e[d->count];
        if (pos + 46 + nlen + xlen + clen > cdsize) break;
        e->method = le16(cd + pos + 10);
        e->csize = le32(cd + pos + 20);
        e->usize = le32(cd + pos + 24);
        e->header = le32(cd + pos + 42);
        apply_zip64(e, cd + pos + 46 + nlen, xlen, e->usize == 0xFFFFFFFFu,
                    e->csize == 0xFFFFFFFFu, e->header == 0xFFFFFFFFu);
        e->name = (char *)malloc(nlen + 1);
        if (!e->name) break;
        memcpy(e->name, cd + pos + 46, nlen);
        e->name[nlen] = 0;
        if (strlen(e->name) == nlen) d->count++;   /* skip names with NUL bytes */
        else { free(e->name); e->name = NULL; }
        pos += 46 + nlen + xlen + clen;
    }
    free(cd);
    if (!d->count) { dir_free(d); return 0; }
    return 1;
}

static int extract(const source *src, const entry *e, size_t limit, blob *out) {
    unsigned char lh[30], *comp, *plain;
    uint64_t data;

    if (!e->usize || e->usize > limit || e->csize > limit) return 0;
    if (e->method != 0 && e->method != 8) return 0;
    if (!source_read(src, e->header, lh, 30) || le32(lh) != 0x04034b50u) return 0;
    data = e->header + 30 + le16(lh + 26) + le16(lh + 28);

    if (e->method == 0) {
        if (e->csize != e->usize) return 0;
        plain = (unsigned char *)malloc((size_t)e->usize);
        if (!plain) return 0;
        if (!source_read(src, data, plain, (size_t)e->usize)) { free(plain); return 0; }
        out->data = plain;
        out->len = (size_t)e->usize;
        return 1;
    }

    comp = (unsigned char *)malloc(e->csize ? (size_t)e->csize : 1);
    plain = (unsigned char *)malloc((size_t)e->usize);
    if (!comp || !plain || !source_read(src, data, comp, (size_t)e->csize)) {
        free(comp);
        free(plain);
        return 0;
    }
    {
        z_stream zs;
        int r;
        memset(&zs, 0, sizeof(zs));
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) { free(comp); free(plain); return 0; }
        zs.next_in = comp;
        zs.avail_in = (uInt)e->csize;
        zs.next_out = plain;
        zs.avail_out = (uInt)e->usize;
        r = inflate(&zs, Z_FINISH);
        out->len = zs.total_out;
        inflateEnd(&zs);
        free(comp);
        if (r != Z_STREAM_END || out->len == 0) { free(plain); return 0; }
    }
    out->data = plain;
    return 1;
}

static int is_image_name(const char *n) {
    return ends_with_ci(n, ".png") || ends_with_ci(n, ".jpg") || ends_with_ci(n, ".jpeg");
}

/* Lower is better, 0 means "not a thumbnail". */
static int thumbnail_rank(const char *name) {
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    if (!is_image_name(name)) return 0;
    if (ends_with_ci(name, "thumbnails/thumbnail.png")) return 1;
    if (ends_with_ci(name, "thumbnails/thumbnail.jpg")) return 2;
    if (ends_with_ci(name, "thumbnails/thumbnail.jpeg")) return 3;
    if (base != name) {
        size_t dl = (size_t)(base - name) - 1;
        if ((dl >= 10 && strncasecmp(base - 1 - 10, "thumbnails", 10) == 0) ||
            (dl >= 9 && strncasecmp(base - 1 - 9, "thumbnail", 9) == 0))
            return 4;
    }
    if (contains_ci(base, "thumb") || contains_ci(base, "preview") || contains_ci(base, "icon"))
        return 5;
    return 0;
}

/* ---------- .xwear / .xavatar ---------- */

static const char *const non_base_slots[] = {
    "_BumpMap", "_NormalMap", "_SphereAdd", "_MatcapTex", "_MatCap", "_EmissionMap",
    "_EmissiveTex", "_RimTexture", "_RimMap", "_OutlineWidthTexture",
    "_UvAnimMaskTexture", "_ShadingGradeTexture", NULL
};

static int in_list(const char *s, const char *const *list) {
    for (; *list; list++)
        if (strcmp(s, *list) == 0) return 1;
    return 0;
}

/* 0 clothing, 1 hair, 2 face, 3 body; -1 for anything else. */
static int material_tier(const char *name) {
    static const char *const cloth[] = {
        "CLOTH", "Onepiece", "Tops", "Bottoms", "Dress", "Skirt", "Costume",
        "Outfit", "Shoes", "Socks", NULL
    };
    const char *const *c;
    for (c = cloth; *c; c++)
        if (contains_ci(name, *c)) return 0;
    if (contains_ci(name, "HAIR")) return 1;
    if (contains_ci(name, "FACE")) return 2;
    if (contains_ci(name, "SKIN") || contains_ci(name, "Body")) return 3;
    return -1;
}

static const json *texture_by_guid(const json *root, const char *guid) {
    const json *t = json_get(root, "XResourceTextures");
    int k;
    for (k = 0; k < json_len(t); k++) {
        const char *g = json_str(json_get(json_at(t, k), "Guid"));
        if (g && strcmp(g, guid) == 0) return json_at(t, k);
    }
    return NULL;
}

/* A texture is refused when any material binds it to a non-colour slot, when
   it is flagged as a normal map, or when its own name says what it is. */
static int texture_is_base_colour(const json *root, const char *guid) {
    static const char *const bad_names[] = {
        "matcap", "sphere", "normal", "bump", "emission", "outline", NULL
    };
    const json *mats = json_get(root, "XResourceMaterials"), *tex;
    const char *const *b;
    int m, p;
    for (m = 0; m < json_len(mats); m++) {
        const json *props = json_get(json_at(mats, m), "ShaderProperties");
        for (p = 0; p < json_len(props); p++) {
            const json *prop = json_at(props, p);
            const char *slot = json_str(json_get(prop, "PropertyName"));
            const char *g = json_str(json_get(prop, "TextureGuid"));
            if (slot && g && strcmp(g, guid) == 0 && in_list(slot, non_base_slots)) return 0;
        }
    }
    tex = texture_by_guid(root, guid);
    if (tex) {
        const char *name = json_str(json_get(tex, "Name"));
        const json *normal = json_get(json_get(tex, "TextureImportSettings"), "isNormal");
        if (normal && normal->type == JSON_BOOL && normal->number) return 0;
        if (name) {
            if (name[0] == '_' && name[1] == '_') return 0;   /* __white__ and the like */
            for (b = bad_names; *b; b++)
                if (contains_ci(name, *b)) return 0;
        }
    }
    return 1;
}

static int pick_xitem_texture(const source *src, const zipdir *d, unsigned *chosen) {
    const json *mats;
    json *root;
    blob js = {0};
    unsigned k;
    int m, best = -1, best_tier = 99;
    uint64_t best_size = 0;

    for (k = 0; k < d->count; k++)
        if (ends_with_ci(d->e[k].name, "XItem.json")) break;
    if (k == d->count || !extract(src, &d->e[k], LIMIT_JSON, &js)) return 0;
    root = json_parse((const char *)js.data, js.len);
    free(js.data);
    if (!root) return 0;

    mats = json_get(root, "XResourceMaterials");
    for (m = 0; m < json_len(mats); m++) {
        const json *mat = json_at(mats, m), *props = json_get(mat, "ShaderProperties");
        const char *name = json_str(json_get(mat, "Name"));
        const char *guid = NULL;
        int tier = material_tier(name ? name : ""), p;
        if (tier < 0) continue;
        for (p = 0; p < json_len(props) && !guid; p++) {
            const char *slot = json_str(json_get(json_at(props, p), "PropertyName"));
            if (slot && strcmp(slot, "_MainTex") == 0)
                guid = json_str(json_get(json_at(props, p), "TextureGuid"));
        }
        if (!guid || !*guid || !texture_is_base_colour(root, guid)) continue;
        for (k = 0; k < d->count; k++) {
            const entry *e = &d->e[k];
            if (!is_image_name(e->name) || !strstr(e->name, guid)) continue;
            if (tier < best_tier || (tier == best_tier && e->usize > best_size)) {
                best = (int)k;
                best_tier = tier;
                best_size = e->usize;
            }
        }
    }
    json_free(root);
    if (best < 0) return 0;
    *chosen = (unsigned)best;
    return 1;
}

int zip_find_preview(const source *src, blob *out) {
    zipdir d;
    unsigned k, chosen = 0;
    int best_rank = 0, ok;

    out->data = NULL;
    out->len = 0;
    if (!read_dir(src, &d)) return 0;
    for (k = 0; k < d.count; k++) {
        int r = thumbnail_rank(d.e[k].name);
        if (r && d.e[k].usize && d.e[k].usize <= LIMIT_IMAGE && (!best_rank || r < best_rank)) {
            best_rank = r;
            chosen = k;
        }
    }
    ok = best_rank || pick_xitem_texture(src, &d, &chosen);
    if (ok) ok = extract(src, &d.e[chosen], LIMIT_IMAGE, out);
    dir_free(&d);
    return ok;
}
