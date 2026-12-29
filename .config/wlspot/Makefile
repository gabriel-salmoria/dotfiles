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

WLSPOT_SRCS := \
	src/main.c \
	src/wl_win.c \
	src/render.c \
	src/textedit.c \
	src/auth.c \
	src/db.c \
	src/api.c \
	src/covers.c \
	src/ipc.c \
	src/ui.c

PKGS := wayland-client cairo pangocairo xkbcommon libcurl yyjson sqlite3 libturbojpeg libcrypto
CFLAGS_WLSPOT := $(shell pkg-config --cflags $(PKGS))
LIBS_WLSPOT   := $(shell pkg-config --libs $(PKGS)) -lm -lpthread

.PHONY: all daemon asan install clean

all: build/wlspot build/wlspotctl daemon

daemon:
	cd daemon && cargo build --release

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

build/wlspot: $(PROTO_HDRS) $(PROTOS) $(WLSPOT_SRCS) | build
	$(CC) $(CFLAGS_BASE) $(CFLAGS_OPT) $(CFLAGS_WLSPOT) -o $@ $(WLSPOT_SRCS) $(PROTOS) $(LIBS_WLSPOT)

build/wlspotctl: src/ctl.c | build
	$(CC) $(CFLAGS_BASE) $(CFLAGS_OPT) -o $@ src/ctl.c

asan: $(PROTO_HDRS) $(PROTOS) $(WLSPOT_SRCS) | build
	$(CC) $(CFLAGS_BASE) $(CFLAGS_ASAN) $(CFLAGS_WLSPOT) -o build/wlspot-asan $(WLSPOT_SRCS) $(PROTOS) $(LIBS_WLSPOT)

install: all
	install -Dm755 build/wlspot $(HOME)/.local/bin/wlspot
	install -Dm755 build/wlspotctl $(HOME)/.local/bin/wlspotctl
	install -Dm755 daemon/target/release/wlspot-d $(HOME)/.local/bin/wlspot-d
	strip -s $(HOME)/.local/bin/wlspot $(HOME)/.local/bin/wlspotctl 2>/dev/null || true
	install -Dm644 wlspot.desktop $(HOME)/.local/share/applications/wlspot.desktop

clean:
	rm -rf build daemon/target
