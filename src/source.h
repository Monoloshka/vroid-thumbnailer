/* source.h - random-access input shared by the container readers.
   SPDX-License-Identifier: CC0-1.0 */
#ifndef SOURCE_H
#define SOURCE_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    void *ctx;
    /* Reads exactly len bytes at off. Returns 1 on success, 0 on failure. */
    int (*read)(void *ctx, uint64_t off, void *buf, size_t len);
    uint64_t size;
} source;

static inline int source_read(const source *s, uint64_t off, void *buf, size_t len) {
    if (off > s->size || len > s->size - off) return 0;
    return len == 0 || s->read(s->ctx, off, buf, len);
}

/* Hard limits so a broken or hostile file never makes us allocate wildly. */
#define LIMIT_IMAGE (64u * 1024u * 1024u)    /* one embedded image          */
#define LIMIT_JSON  (64u * 1024u * 1024u)    /* glTF JSON chunk / XItem.json */

/* An image file in memory (PNG, JPEG, ...). */
typedef struct {
    unsigned char *data;
    size_t len;
} blob;

/* zip.c: .vroid / .vroidcustomitem thumbnail, or the base colour texture of
   an .xwear / .xavatar item. Returns 1 and fills *out (free out->data). */
int zip_find_preview(const source *src, blob *out);

#endif
