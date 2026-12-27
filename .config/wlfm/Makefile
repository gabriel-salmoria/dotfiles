CC ?= gcc
CFLAGS_BASE := -std=gnu17 -Wall -Wextra -Werror -Ibuild -Isrc
CFLAGS_OPT  := -O2 -DNDEBUG
CFLAGS_ASAN := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer

PROTO_DIR := /usr/share/wayland-protocols
PROTOS := \
	build/xdg-shell-client-protocol.c \
	build/xdg-decoration-unstable-v1-client-protocol.c \
	build/viewporter-client-protocol.c \
	build/fractional-scale-v1-client-protocol.c \
	build/tablet-unstable-v2-client-protocol.c \
	build/cursor-shape-v1-client-protocol.c

PROTO_HDRS := $(PROTOS:.c=.h)

WLFM_SRCS := \
	src/main.c \
	src/wl_win.c \
	src/render.c \
	src/textedit.c \
	src/icons.c \
	src/mime.c \
	src/places.c \
	src/fs.c \
	src/trash.c \
	src/udisks.c \
	src/arc.c \
	src/ops.c \
	src/thumbs.c \
	src/ui.c

PKGS_WLFM   := wayland-client cairo freetype2 xkbcommon libsystemd librsvg-2.0 libturbojpeg libpng libwebp libarchive
PKGS_THUMBD := libavformat libavcodec libavutil libswscale
PKGS_PORTAL := libsystemd

CFLAGS_WLFM := $(shell pkg-config --cflags $(PKGS_WLFM))
LIBS_WLFM   := $(shell pkg-config --libs $(PKGS_WLFM)) -lm -lpthread

CFLAGS_THUMBD := $(shell pkg-config --cflags $(PKGS_THUMBD))
LIBS_THUMBD   := $(shell pkg-config --libs $(PKGS_THUMBD)) -lm

CFLAGS_PORTAL := $(shell pkg-config --cflags $(PKGS_PORTAL))
LIBS_PORTAL   := $(shell pkg-config --libs $(PKGS_PORTAL))

.PHONY: all asan install clean

all: build/wlfm build/wlfm-thumbd build/wlfm-portal

build:
	@mkdir -p build

build/xdg-shell-client-protocol.h: $(PROTO_DIR)/stable/xdg-shell/xdg-shell.xml | build
	wayland-scanner client-header $< $@
build/xdg-shell-client-protocol.c: $(PROTO_DIR)/stable/xdg-shell/xdg-shell.xml | build
	wayland-scanner private-code $< $@

build/xdg-decoration-unstable-v1-client-protocol.h: $(PROTO_DIR)/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml | build
	wayland-scanner client-header $< $@
build/xdg-decoration-unstable-v1-client-protocol.c: $(PROTO_DIR)/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml | build
	wayland-scanner private-code $< $@

build/viewporter-client-protocol.h: $(PROTO_DIR)/stable/viewporter/viewporter.xml | build
	wayland-scanner client-header $< $@
build/viewporter-client-protocol.c: $(PROTO_DIR)/stable/viewporter/viewporter.xml | build
	wayland-scanner private-code $< $@

build/fractional-scale-v1-client-protocol.h: $(PROTO_DIR)/staging/fractional-scale/fractional-scale-v1.xml | build
	wayland-scanner client-header $< $@
build/fractional-scale-v1-client-protocol.c: $(PROTO_DIR)/staging/fractional-scale/fractional-scale-v1.xml | build
	wayland-scanner private-code $< $@

build/tablet-unstable-v2-client-protocol.h: $(PROTO_DIR)/unstable/tablet/tablet-unstable-v2.xml | build
	wayland-scanner client-header $< $@
build/tablet-unstable-v2-client-protocol.c: $(PROTO_DIR)/unstable/tablet/tablet-unstable-v2.xml | build
	wayland-scanner private-code $< $@

build/cursor-shape-v1-client-protocol.h: $(PROTO_DIR)/staging/cursor-shape/cursor-shape-v1.xml | build
	wayland-scanner client-header $< $@
build/cursor-shape-v1-client-protocol.c: $(PROTO_DIR)/staging/cursor-shape/cursor-shape-v1.xml | build
	wayland-scanner private-code $< $@

build/wlfm: $(PROTO_HDRS) $(PROTOS) $(WLFM_SRCS) | build
	$(CC) $(CFLAGS_BASE) $(CFLAGS_OPT) $(CFLAGS_WLFM) -o $@ $(WLFM_SRCS) $(PROTOS) $(LIBS_WLFM)

build/wlfm-thumbd: src/thumbd.c | build
	$(CC) $(CFLAGS_BASE) $(CFLAGS_OPT) $(CFLAGS_THUMBD) -o $@ src/thumbd.c $(LIBS_THUMBD)

build/wlfm-portal: src/portal.c | build
	$(CC) $(CFLAGS_BASE) $(CFLAGS_OPT) $(CFLAGS_PORTAL) -o $@ src/portal.c $(LIBS_PORTAL)

asan: $(PROTO_HDRS) $(PROTOS) $(WLFM_SRCS) src/thumbd.c src/portal.c | build
	$(CC) $(CFLAGS_BASE) $(CFLAGS_ASAN) $(CFLAGS_WLFM) -o build/wlfm-asan $(WLFM_SRCS) $(PROTOS) $(LIBS_WLFM)
	$(CC) $(CFLAGS_BASE) $(CFLAGS_ASAN) $(CFLAGS_THUMBD) -o build/wlfm-thumbd-asan src/thumbd.c $(LIBS_THUMBD)
	$(CC) $(CFLAGS_BASE) $(CFLAGS_ASAN) $(CFLAGS_PORTAL) -o build/wlfm-portal-asan src/portal.c $(LIBS_PORTAL)

install: all
	install -Dm755 build/wlfm $(HOME)/.local/bin/wlfm
	install -Dm755 build/wlfm-thumbd $(HOME)/.local/bin/wlfm-thumbd
	install -Dm755 build/wlfm-portal $(HOME)/.local/bin/wlfm-portal
	strip -s $(HOME)/.local/bin/wlfm $(HOME)/.local/bin/wlfm-thumbd $(HOME)/.local/bin/wlfm-portal 2>/dev/null || true
	install -Dm644 wlfm.desktop $(HOME)/.local/share/applications/wlfm.desktop
	install -Dm644 wlfm-archive.desktop $(HOME)/.local/share/applications/wlfm-archive.desktop

clean:
	rm -rf build
