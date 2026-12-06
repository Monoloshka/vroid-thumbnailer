# vroid-thumbnailer

File manager thumbnails for VRoid and VRM files on Debian, Ubuntu,
Linux Mint and other `.deb` systems.

| Extension | Image shown |
|---|---|
| `.vroid`, `.vroidcustomitem` | the thumbnail stored in the file (`thumbnails/thumbnail.*`) |
| `.vrm` | the VRM meta thumbnail (VRM 0.x and 1.0); without one, the model itself drawn in 3D |
| `.xwear`, `.xavatar` | the base colour (`_MainTex`) texture of the clothing, hair, face or body material from `XItem.json` |

A stored image is used whenever the file has one; that takes a few
milliseconds even for large files. Files without a usable image keep the
default icon.

Most `.vrm` files shared online carry no thumbnail. Those are drawn with a
small built-in software renderer: head and shoulders, facing the viewer, with
the base colour textures, cut-out and transparent materials, and a
transparent background. It needs no GPU and takes 0.1-0.6 s per model.

`.xwear` and `.xavatar` files carry no thumbnail. Normal maps, MatCaps,
emission and shade maps are never used; with several materials the order is
clothing > hair > face > skin. Accessories with free-form material names
(bracelets, wings, hats) keep the default icon, because nothing in the file
tells their real look apart from a MatCap sphere.

Works with any file manager that uses freedesktop `.thumbnailer` files:
Nemo, Nautilus, Caja, Thunar (with tumbler), PCManFM and others.

## Install

```sh
sudo apt install ./vroid-thumbnailer_1.0.1_amd64.deb
```

If a folder still shows plain icons, clear the thumbnail cache and reopen it:

```sh
rm -rf ~/.cache/thumbnails/fail
```

Remove with `sudo apt remove vroid-thumbnailer`.

## Build the package

```sh
sudo apt install build-essential debhelper pkgconf libgdk-pixbuf-2.0-dev libglib2.0-dev zlib1g-dev
dpkg-buildpackage -us -uc -b
```

The `.deb` is written to the parent directory.

## Build without packaging

```sh
make
make check
sudo make install
```

`tests/run.sh ./vroid-thumbnailer DIR` also checks every sample file in `DIR`.

## Command line

```
vroid-thumbnailer [-s SIZE] INPUT OUTPUT   # PNG thumbnail, default size 256
vroid-thumbnailer -r INPUT OUTPUT          # .vrm: draw the model even if it has a thumbnail
vroid-thumbnailer -f INPUT OUTPUT          # .vrm: draw the whole body
vroid-thumbnailer -x INPUT OUTPUT          # stored image as is (PNG or JPEG)
```

Exit status: 0 on success, 1 when there is no usable image, 2 on a usage error.

## Untrusted files

File managers run the thumbnailer on every file in a folder they show, so
everything is read with fixed limits: only PNG and JPEG are decoded (at most
8192 x 8192 pixels), JSON is capped at 64 MB and 4 Mi values, a model at
8 Mi vertices and triangles, and the renderer at a fixed amount of
rasterization work. A file past any limit keeps the default icon. On GNOME
the thumbnailer additionally runs in the bubblewrap sandbox without network.

## MIME types

The package registers `application/x-vroid-project`,
`application/x-vroid-custom-item`, `application/x-vroid-xwear`,
`application/x-vroid-xavatar` and `model/x-vrm`. `*.vrm` is also used by VRML
scenes; the `glTF` signature at the start of the file decides between them.

## License

[CC0 1.0](LICENSE): public domain. Use it for anything, no conditions.

Not affiliated with pixiv or VRoid. Files are only read, never changed.
