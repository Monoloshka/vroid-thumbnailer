/* gltf.h - binary glTF (.glb / .vrm) access.
   SPDX-License-Identifier: CC0-1.0 */
#ifndef GLTF_H
#define GLTF_H

#include "json.h"
#include "source.h"

typedef struct {
    const source *src;
    json *root;
    uint64_t bin_off, bin_len;   /* BIN chunk, bin_len 0 if absent */
} gltf;

int gltf_open(gltf *g, const source *src);
void gltf_close(gltf *g);

/* Bytes of images[index] (bufferView based images only). */
int gltf_image(const gltf *g, long index, blob *out);

/* VRM meta thumbnail (VRM 1.0 thumbnailImage, VRM 0.x meta.texture). */
int gltf_vrm_thumbnail(const gltf *g, blob *out);

/* Reads accessor `index` as `ncomp` floats per element (normalized integers
   are converted to 0..1 / -1..1). Returns a malloc'd array and sets *count,
   or NULL if the accessor is missing, sparse-only or has another shape. */
float *gltf_floats(const gltf *g, long index, int ncomp, size_t *count);

/* The same, but reads at most max elements. */
float *gltf_floats_n(const gltf *g, long index, int ncomp, size_t max, size_t *count);

/* accessors[index].count without reading any data; 0 if missing. */
size_t gltf_accessor_count(const gltf *g, long index);

/* Reads an index accessor as uint32. */
uint32_t *gltf_indices(const gltf *g, long index, size_t *count);

#endif
