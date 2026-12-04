/* main.c - freedesktop thumbnailer for VRoid files.

   Usage (from vroid.thumbnailer):
       vroid-thumbnailer -s SIZE INPUT OUTPUT

   INPUT may be a local path or a URI. A preview image stored in the file is
   used when there is one; a .vrm without it is drawn in 3D instead. The
   result fits in SIZE x SIZE (small images are not enlarged) and is written
   to OUTPUT as PNG.

   Exit status: 0 on success, 1 if no preview could be made, 2 on a usage
   error.

   SPDX-License-Identifier: CC0-1.0 */

#include "gltf.h"
#include "render.h"
#include "source.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gio/gio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef VERSION
#define VERSION "unknown"
#endif

#define DEFAULT_SIZE 256

static int stream_read(void *ctx, uint64_t off, void *buf, size_t len) {
    GInputStream *in = (GInputStream *)ctx;
    gsize got = 0;
    if (!g_seekable_seek(G_SEEKABLE(in), (goffset)off, G_SEEK_SET, NULL, NULL))
        return 0;
    if (!g_input_stream_read_all(in, buf, len, &got, NULL, NULL))
        return 0;
    return got == len;
}

static void on_size_prepared(GdkPixbufLoader *loader, int w, int h, gpointer data) {
    int size = GPOINTER_TO_INT(data);
    if (w <= size && h <= size) return;   /* never upscale */
    if (w >= h)
        gdk_pixbuf_loader_set_size(loader, size, MAX(1, (int)((double)h * size / w + 0.5)));
    else
        gdk_pixbuf_loader_set_size(loader, MAX(1, (int)((double)w * size / h + 0.5)), size);
}

static GdkPixbuf *decode(const unsigned char *data, size_t len, int size) {
    GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
    GdkPixbuf *pix = NULL, *oriented;
    g_signal_connect(loader, "size-prepared", G_CALLBACK(on_size_prepared), GINT_TO_POINTER(size));
    if (gdk_pixbuf_loader_write(loader, data, len, NULL) && gdk_pixbuf_loader_close(loader, NULL)) {
        pix = gdk_pixbuf_loader_get_pixbuf(loader);
        if (pix) g_object_ref(pix);
    } else {
        gdk_pixbuf_loader_close(loader, NULL);
    }
    g_object_unref(loader);
    if (!pix) return NULL;
    oriented = gdk_pixbuf_apply_embedded_orientation(pix);
    g_object_unref(pix);
    return oriented;
}

static int write_raw(const char *path, const blob *b) {
    FILE *f = fopen(path, "wb");
    int ok;
    if (!f) return 0;
    ok = fwrite(b->data, 1, b->len, f) == b->len;
    if (fclose(f) != 0) ok = 0;
    return ok;
}

static void usage(FILE *to) {
    fprintf(to,
            "Usage: vroid-thumbnailer [-s SIZE] [-r] [-f] INPUT OUTPUT\n"
            "       vroid-thumbnailer -x INPUT OUTPUT\n"
            "\n"
            "Writes a PNG thumbnail of a .vroid, .vroidcustomitem, .vrm, .xwear or\n"
            ".xavatar file.\n"
            "\n"
            "  -s SIZE   fit the thumbnail into SIZE x SIZE pixels (default %d)\n"
            "  -r        .vrm: draw the model even if the file has a thumbnail\n"
            "  -f        .vrm: draw the whole body instead of head and shoulders\n"
            "  -x        write the preview image stored in the file unchanged\n"
            "  -h        show this help\n"
            "  -v        show the version\n",
            DEFAULT_SIZE);
}

int main(int argc, char **argv) {
    int size = DEFAULT_SIZE, raw = 0, force_render = 0, i, rc = 1, have = 0;
    frame_mode frame = FRAME_PORTRAIT;
    const char *input = NULL, *output = NULL;
    GFile *file;
    GFileInputStream *fin;
    GFileInfo *info;
    GError *err = NULL;
    GdkPixbuf *pix = NULL;
    source src;
    blob img = {NULL, 0};
    unsigned char magic[4];

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-s") == 0 || strcmp(a, "--size") == 0) {
            char *end;
            long v;
            if (++i >= argc) { usage(stderr); return 2; }
            v = strtol(argv[i], &end, 10);
            if (*end || v <= 0 || v > 2048) {
                fprintf(stderr, "vroid-thumbnailer: invalid size '%s'\n", argv[i]);
                return 2;
            }
            size = (int)v;
        } else if (strcmp(a, "-x") == 0 || strcmp(a, "--extract") == 0) {
            raw = 1;
        } else if (strcmp(a, "-r") == 0 || strcmp(a, "--render") == 0) {
            force_render = 1;
        } else if (strcmp(a, "-f") == 0 || strcmp(a, "--full-body") == 0) {
            frame = FRAME_FULL;
        } else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(a, "-v") == 0 || strcmp(a, "--version") == 0) {
            printf("vroid-thumbnailer %s\n", VERSION);
            return 0;
        } else if (!input) {
            input = a;
        } else if (!output) {
            output = a;
        } else {
            usage(stderr);
            return 2;
        }
    }
    if (!input || !output) { usage(stderr); return 2; }

    file = g_file_new_for_commandline_arg(input);
    fin = g_file_read(file, NULL, &err);
    if (!fin) {
        fprintf(stderr, "vroid-thumbnailer: %s\n", err->message);
        g_error_free(err);
        g_object_unref(file);
        return 1;
    }
    info = g_file_input_stream_query_info(fin, G_FILE_ATTRIBUTE_STANDARD_SIZE, NULL, NULL);
    if (!info) info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_SIZE, 0, NULL, NULL);
    src.ctx = fin;
    src.read = stream_read;
    src.size = info ? (uint64_t)g_file_info_get_size(info) : 0;
    if (info) g_object_unref(info);
    if (!g_seekable_can_seek(G_SEEKABLE(fin)) || !source_read(&src, 0, magic, 4)) {
        fprintf(stderr, "vroid-thumbnailer: cannot read %s\n", input);
        goto out;
    }

    if (magic[0] == 'P' && magic[1] == 'K') {
        have = zip_find_preview(&src, &img);
    } else if (memcmp(magic, "glTF", 4) == 0) {
        gltf g;
        if (gltf_open(&g, &src)) {
            if (raw || !force_render) have = gltf_vrm_thumbnail(&g, &img);
            if (!have && !raw) pix = vrm_render(&g, size, frame);
            gltf_close(&g);
        }
    }

    if (raw) {
        if (!have) fprintf(stderr, "vroid-thumbnailer: no preview image stored in %s\n", input);
        else if (write_raw(output, &img)) rc = 0;
        else fprintf(stderr, "vroid-thumbnailer: cannot write %s\n", output);
        goto out;
    }
    if (have && !pix) {
        pix = decode(img.data, img.len, size);
        if (!pix) fprintf(stderr, "vroid-thumbnailer: cannot decode the preview in %s\n", input);
    }
    if (!pix) {
        if (!have) fprintf(stderr, "vroid-thumbnailer: no preview for %s\n", input);
        goto out;
    }
    if (gdk_pixbuf_save(pix, output, "png", &err, NULL)) {
        rc = 0;
    } else {
        fprintf(stderr, "vroid-thumbnailer: %s\n", err->message);
        g_error_free(err);
    }

out:
    if (pix) g_object_unref(pix);
    free(img.data);
    g_object_unref(fin);
    g_object_unref(file);
    return rc;
}
