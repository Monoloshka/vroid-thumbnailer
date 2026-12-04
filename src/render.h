/* render.h - software preview of a VRM model.
   SPDX-License-Identifier: CC0-1.0 */
#ifndef RENDER_H
#define RENDER_H

#include "gltf.h"
#include <gdk-pixbuf/gdk-pixbuf.h>

typedef enum { FRAME_PORTRAIT, FRAME_FULL } frame_mode;

/* Draws the model facing the viewer into a size x size RGBA image with a
   transparent background. Returns NULL when nothing could be drawn. */
GdkPixbuf *vrm_render(const gltf *g, int size, frame_mode mode);

#endif
