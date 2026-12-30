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

WLPLAY_SRCS := \
	src/main.c \
	src/wl_win.c \
	src/render.c \
	src/textedit.c \
	src/vdf.c \
	src/steam.c \
	src/covers.c \
	src/tray.c \
	src/watch.c \
	src/qr.c \
	src/store.c \
	src/ui.c

PKGS := wayland-client cairo pangocairo xkbcommon yyjson libturbojpeg libpng libsystemd libcurl
CFLAGS_WLPLAY := $(shell pkg-config --cflags $(PKGS))
LIBS_WLPLAY   := $(shell pkg-config --libs $(PKGS)) -lm -lpthread

.PHONY: all asan install clean

all: build/wlplay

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

build/wlplay: $(PROTO_HDRS) $(PROTOS) $(WLPLAY_SRCS) | build
	$(CC) $(CFLAGS_BASE) $(CFLAGS_OPT) $(CFLAGS_WLPLAY) -o $@ $(WLPLAY_SRCS) $(PROTOS) $(LIBS_WLPLAY)

asan: $(PROTO_HDRS) $(PROTOS) $(WLPLAY_SRCS) | build
	$(CC) $(CFLAGS_BASE) $(CFLAGS_ASAN) $(CFLAGS_WLPLAY) -o build/wlplay-asan $(WLPLAY_SRCS) $(PROTOS) $(LIBS_WLPLAY)

install: all
	install -Dm755 build/wlplay $(HOME)/.local/bin/wlplay
	strip -s $(HOME)/.local/bin/wlplay 2>/dev/null || true
	install -Dm644 wlplay.desktop $(HOME)/.local/share/applications/wlplay.desktop

clean:
	rm -rf build
