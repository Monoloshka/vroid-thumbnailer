/* image.c - safe decoding of embedded PNG / JPEG images.
   SPDX-License-Identifier: CC0-1.0 */
#include "image.h"

#include <string.h>

static unsigned be16(const unsigned char *p) { return ((unsigned)p[0] << 8) | p[1]; }
static unsigned long be32(const unsigned char *p) {
    return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16) | ((unsigned long)p[2] << 8) | p[3];
}

const char *image_probe(const unsigned char *d, size_t n, int *w, int *h) {
    if (n >= 24 && memcmp(d, "\x89PNG\r\n\x1a\n", 8) == 0 && memcmp(d + 12, "IHDR", 4) == 0) {
        unsigned long pw = be32(d + 16), ph = be32(d + 20);
        if (!pw || !ph || pw > IMAGE_MAX_SIDE || ph > IMAGE_MAX_SIDE) return NULL;
        *w = (int)pw;
        *h = (int)ph;
        return "png";
    }
    if (n >= 4 && d[0] == 0xFF && d[1] == 0xD8) {
        size_t i = 2;
        /* Walk the marker segments up to the first frame header (SOFn). */
        while (i + 4 <= n) {
            unsigned m;
            if (d[i] != 0xFF) return NULL;
            m = d[i + 1];
            if (m == 0xFF) { i++; continue; }                     /* fill byte */
            if (m == 0x01 || (m >= 0xD0 && m <= 0xD7)) { i += 2; continue; }
            if (m == 0xD9 || m == 0xDA) return NULL;              /* no frame before scan */
            if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
                unsigned ph, pw;
                if (i + 9 > n) return NULL;
                ph = be16(d + i + 5);
                pw = be16(d + i + 7);
                if (!pw || !ph || pw > IMAGE_MAX_SIDE || ph > IMAGE_MAX_SIDE) return NULL;
                *w = (int)pw;
                *h = (int)ph;
                return "jpeg";
            }
            i += 2 + be16(d + i + 2);
        }
    }
    return NULL;
}

static void on_size_prepared(GdkPixbufLoader *loader, int w, int h, gpointer data) {
    int fit = GPOINTER_TO_INT(data);
    if (w <= fit && h <= fit) return;   /* never upscale */
    if (w >= h)
        gdk_pixbuf_loader_set_size(loader, fit, MAX(1, (int)((double)h * fit / w + 0.5)));
    else
        gdk_pixbuf_loader_set_size(loader, MAX(1, (int)((double)w * fit / h + 0.5)), fit);
}

GdkPixbuf *image_decode(const unsigned char *data, size_t len, int fit) {
    GdkPixbufLoader *loader;
    GdkPixbuf *pix = NULL;
    int w = 0, h = 0;
    const char *type = image_probe(data, len, &w, &h);

    if (!type || (unsigned long)w * (unsigned long)h > IMAGE_MAX_PIXELS) return NULL;
    loader = gdk_pixbuf_loader_new_with_type(type, NULL);
    if (!loader) return NULL;
    g_signal_connect(loader, "size-prepared", G_CALLBACK(on_size_prepared), GINT_TO_POINTER(fit));
    if (gdk_pixbuf_loader_write(loader, data, len, NULL) && gdk_pixbuf_loader_close(loader, NULL)) {
        pix = gdk_pixbuf_loader_get_pixbuf(loader);
        if (pix) g_object_ref(pix);
    } else {
        gdk_pixbuf_loader_close(loader, NULL);
    }
    g_object_unref(loader);
    return pix;
}
