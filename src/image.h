/* image.h - safe decoding of embedded PNG / JPEG images.
   SPDX-License-Identifier: CC0-1.0 */
#ifndef IMAGE_H
#define IMAGE_H

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <stddef.h>

/* Largest image that is decoded at all (the full image is held in memory
   while it is scaled down). */
#define IMAGE_MAX_SIDE   16384
#define IMAGE_MAX_PIXELS (8192u * 8192u)

/* "png" or "jpeg" with the pixel size from the header, NULL for anything
   else. Only these two formats are handed to gdk-pixbuf, so the other
   loaders it may have installed (ANI, TGA, XPM, ICO, ...) are never reached
   by file contents. */
const char *image_probe(const unsigned char *data, size_t len, int *w, int *h);

/* Decodes a PNG or JPEG, scaled down to fit into fit x fit (never enlarged).
   Returns NULL for other formats, oversized or broken images. */
GdkPixbuf *image_decode(const unsigned char *data, size_t len, int fit);

#endif
