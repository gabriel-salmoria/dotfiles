CC        := cc
SCANNER   := wayland-scanner
WL_PROTO  := /usr/share/wayland-protocols
WLL_DIR   := /home/gabs/dotfiles/.config/wl-widgets

DAEMON_CFLAGS := $(shell pkg-config --cflags wayland-client cairo-ft freetype2 libpng libjpeg libsystemd libudev)
DAEMON_LIBS   := $(shell pkg-config --libs   wayland-client cairo-ft freetype2 libpng libjpeg libsystemd libudev) -lm

CTL_CFLAGS    := $(shell pkg-config --cflags libsystemd)
CTL_LIBS      := $(shell pkg-config --libs   libsystemd)

PICK_CFLAGS   := $(shell pkg-config --cflags wayland-client wayland-cursor cairo-ft freetype2 xkbcommon libsystemd) -I$(WLL_DIR)
PICK_LIBS     := $(shell pkg-config --libs   wayland-client wayland-cursor cairo-ft freetype2 xkbcommon libsystemd) -lm

WARN := -std=gnu17 -Wall -Wextra -Werror
OPT  := -O2 -DNDEBUG
ASAN := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer

BUILD  := build
PREFIX := $(HOME)/.local

D_PROTO_HDRS := \
	$(BUILD)/xdg-shell-client-protocol.h \
	$(BUILD)/wlr-layer-shell-unstable-v1-client-protocol.h \
	$(BUILD)/viewporter-client-protocol.h \
	$(BUILD)/fractional-scale-v1-client-protocol.h \
	$(BUILD)/tablet-unstable-v2-client-protocol.h \
	$(BUILD)/cursor-shape-v1-client-protocol.h

D_PROTO_SRCS := \
	$(BUILD)/xdg-shell-client-protocol.c \
	$(BUILD)/wlr-layer-shell-unstable-v1-client-protocol.c \
	$(BUILD)/viewporter-client-protocol.c \
	$(BUILD)/fractional-scale-v1-client-protocol.c \
	$(BUILD)/tablet-unstable-v2-client-protocol.c \
	$(BUILD)/cursor-shape-v1-client-protocol.c

P_PROTO_HDRS := \
	$(BUILD)/xdg-shell-client-protocol.h \
	$(BUILD)/wlr-layer-shell-unstable-v1-client-protocol.h \
	$(BUILD)/viewporter-client-protocol.h \
	$(BUILD)/fractional-scale-v1-client-protocol.h

P_PROTO_SRCS := \
	$(BUILD)/xdg-shell-client-protocol.c \
	$(BUILD)/wlr-layer-shell-unstable-v1-client-protocol.c \
	$(BUILD)/viewporter-client-protocol.c \
	$(BUILD)/fractional-scale-v1-client-protocol.c

DAEMON_SRCS := src/main.c src/store.c src/dbus.c src/render.c src/wl_layer.c src/udev_usb.c
DAEMON_HDRS := src/store.h src/dbus.h src/render.h src/wl_layer.h src/udev_usb.h src/icons.h

.PHONY: all asan install clean

all: $(BUILD)/wlnotify $(BUILD)/wlnotifyctl $(BUILD)/wlnotifypick

asan: $(BUILD)/wlnotify-asan $(BUILD)/wlnotifyctl-asan $(BUILD)/wlnotifypick-asan

$(BUILD):
	@mkdir -p $(BUILD)

$(BUILD)/xdg-shell-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WL_PROTO)/stable/xdg-shell/xdg-shell.xml $@
$(BUILD)/xdg-shell-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WL_PROTO)/stable/xdg-shell/xdg-shell.xml $@

$(BUILD)/wlr-layer-shell-unstable-v1-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WLL_DIR)/wlr-layer-shell-unstable-v1.xml $@
$(BUILD)/wlr-layer-shell-unstable-v1-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WLL_DIR)/wlr-layer-shell-unstable-v1.xml $@

$(BUILD)/viewporter-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WL_PROTO)/stable/viewporter/viewporter.xml $@
$(BUILD)/viewporter-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WL_PROTO)/stable/viewporter/viewporter.xml $@

$(BUILD)/fractional-scale-v1-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WL_PROTO)/staging/fractional-scale/fractional-scale-v1.xml $@
$(BUILD)/fractional-scale-v1-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WL_PROTO)/staging/fractional-scale/fractional-scale-v1.xml $@

$(BUILD)/tablet-unstable-v2-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WL_PROTO)/unstable/tablet/tablet-unstable-v2.xml $@
$(BUILD)/tablet-unstable-v2-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WL_PROTO)/unstable/tablet/tablet-unstable-v2.xml $@

$(BUILD)/cursor-shape-v1-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WL_PROTO)/staging/cursor-shape/cursor-shape-v1.xml $@
$(BUILD)/cursor-shape-v1-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WL_PROTO)/staging/cursor-shape/cursor-shape-v1.xml $@

$(BUILD)/wlnotify: $(D_PROTO_HDRS) $(D_PROTO_SRCS) $(DAEMON_SRCS) $(DAEMON_HDRS)
	$(CC) $(WARN) -I$(BUILD) -Isrc $(OPT) $(DAEMON_CFLAGS) -o $@ $(DAEMON_SRCS) $(D_PROTO_SRCS) $(DAEMON_LIBS)

$(BUILD)/wlnotifyctl: src/ctl.c
	$(CC) $(WARN) -Isrc $(OPT) $(CTL_CFLAGS) -o $@ src/ctl.c $(CTL_LIBS)

$(BUILD)/wlnotifypick: $(P_PROTO_HDRS) $(P_PROTO_SRCS) src/pick.c
	$(CC) -std=gnu17 -Wall -Wextra -I$(BUILD) -Isrc $(OPT) $(PICK_CFLAGS) -o $@ src/pick.c $(P_PROTO_SRCS) $(PICK_LIBS)

$(BUILD)/wlnotify-asan: $(D_PROTO_HDRS) $(D_PROTO_SRCS) $(DAEMON_SRCS) $(DAEMON_HDRS)
	$(CC) $(WARN) -I$(BUILD) -Isrc $(ASAN) $(DAEMON_CFLAGS) -o $@ $(DAEMON_SRCS) $(D_PROTO_SRCS) $(DAEMON_LIBS)

$(BUILD)/wlnotifyctl-asan: src/ctl.c
	$(CC) $(WARN) -Isrc $(ASAN) $(CTL_CFLAGS) -o $@ src/ctl.c $(CTL_LIBS)

$(BUILD)/wlnotifypick-asan: $(P_PROTO_HDRS) $(P_PROTO_SRCS) src/pick.c
	$(CC) -std=gnu17 -Wall -Wextra -I$(BUILD) -Isrc $(ASAN) $(PICK_CFLAGS) -o $@ src/pick.c $(P_PROTO_SRCS) $(PICK_LIBS)

install: all
	install -Dm755 $(BUILD)/wlnotify     $(PREFIX)/bin/wlnotify
	install -Dm755 $(BUILD)/wlnotifyctl  $(PREFIX)/bin/wlnotifyctl
	install -Dm755 $(BUILD)/wlnotifypick $(PREFIX)/bin/wlnotifypick
	strip -s $(PREFIX)/bin/wlnotify $(PREFIX)/bin/wlnotifyctl $(PREFIX)/bin/wlnotifypick 2>/dev/null || true

clean:
	rm -rf $(BUILD)
