VERSION  ?= 1.0.1
PREFIX   ?= /usr
DESTDIR  ?=
CC       ?= cc
CFLAGS   ?= -O2 -g
CFLAGS   += -Wall -Wextra -std=c99 -D_POSIX_C_SOURCE=200809L -DVERSION=\"$(VERSION)\"
PKGS      = gdk-pixbuf-2.0 gio-2.0 zlib
PKG_CFLAGS := $(shell pkg-config --cflags $(PKGS))
PKG_LIBS   := $(shell pkg-config --libs $(PKGS))

SRC = src/main.c src/json.c src/zip.c src/gltf.c src/render.c src/image.c
BIN = vroid-thumbnailer

all: $(BIN)

$(BIN): $(SRC) src/json.h src/source.h src/gltf.h src/render.h src/image.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(PKG_CFLAGS) -o $@ $(SRC) $(LDFLAGS) $(PKG_LIBS) -lm

check: $(BIN)
	sh tests/run.sh ./$(BIN)

install: $(BIN)
	install -Dm755 $(BIN) $(DESTDIR)$(PREFIX)/bin/$(BIN)
	install -Dm644 data/vroid.thumbnailer $(DESTDIR)$(PREFIX)/share/thumbnailers/vroid.thumbnailer
	install -Dm644 data/vroid-thumbnailer.xml $(DESTDIR)$(PREFIX)/share/mime/packages/vroid-thumbnailer.xml
	install -Dm644 vroid-thumbnailer.1 $(DESTDIR)$(PREFIX)/share/man/man1/vroid-thumbnailer.1

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/$(BIN) \
	      $(DESTDIR)$(PREFIX)/share/thumbnailers/vroid.thumbnailer \
	      $(DESTDIR)$(PREFIX)/share/mime/packages/vroid-thumbnailer.xml \
	      $(DESTDIR)$(PREFIX)/share/man/man1/vroid-thumbnailer.1

clean:
	rm -f $(BIN)

.PHONY: all check install uninstall clean
