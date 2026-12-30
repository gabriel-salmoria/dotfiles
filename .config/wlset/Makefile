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

WLSET_SRCS := \
	src/main.c \
	src/util.c \
	src/wl_win.c \
	src/render.c \
	src/textedit.c \
	src/style_reg.c \
	src/mango_cfg.c \
	src/displays.c \
	src/wallpaper.c \
	src/shortcuts.c \
	src/apps_cfg.c \
	src/net_bt.c \
	src/audio_cfg.c \
	src/eq_ctrl.c \
	src/phone_cfg.c \
	src/sys_sync.c \
	src/ui.c \
	src/ui_pages_sys.c \
	src/ui_pages_conn.c

PKGS := wayland-client cairo pangocairo xkbcommon yyjson libturbojpeg libpng libsystemd libudev libpipewire-0.3
CFLAGS_WLSET := $(shell pkg-config --cflags $(PKGS))
LIBS_WLSET   := $(shell pkg-config --libs $(PKGS)) -lm -lpthread

.PHONY: all asan install clean

all: build/wlset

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

build/wlset: $(PROTO_HDRS) $(PROTOS) $(WLSET_SRCS) | build
	$(CC) $(CFLAGS_BASE) $(CFLAGS_OPT) $(CFLAGS_WLSET) -o $@ $(WLSET_SRCS) $(PROTOS) $(LIBS_WLSET)

asan: $(PROTO_HDRS) $(PROTOS) $(WLSET_SRCS) | build
	$(CC) $(CFLAGS_BASE) $(CFLAGS_ASAN) $(CFLAGS_WLSET) -o build/wlset-asan $(WLSET_SRCS) $(PROTOS) $(LIBS_WLSET)

install: all
	install -Dm755 build/wlset $(HOME)/.local/bin/wlset
	strip -s $(HOME)/.local/bin/wlset 2>/dev/null || true
	install -Dm644 wlset.desktop $(HOME)/.local/share/applications/wlset.desktop

clean:
	rm -rf build
