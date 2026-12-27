CC       := cc
SCANNER  := wayland-scanner
WL_PROTO := /usr/share/wayland-protocols
LAYER_XML := /home/gabs/dotfiles/.config/wl-widgets/wlr-layer-shell-unstable-v1.xml

PKG_CFLAGS := $(shell pkg-config --cflags wayland-client cairo-ft freetype2 libpng libsystemd libudev libpipewire-0.3 xkbcommon)
PKG_LIBS   := $(shell pkg-config --libs   wayland-client cairo-ft freetype2 libpng libsystemd libudev libpipewire-0.3 xkbcommon) -lm

WARN    := -std=gnu17 -Wall -Wextra -Werror
OPT     := -O2 -DNDEBUG
ASAN    := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer

BUILD   := build
PREFIX  := $(HOME)/.local

PROTO_HDRS := \
	$(BUILD)/xdg-shell-client-protocol.h \
	$(BUILD)/wlr-layer-shell-unstable-v1-client-protocol.h \
	$(BUILD)/ext-workspace-v1-client-protocol.h \
	$(BUILD)/viewporter-client-protocol.h \
	$(BUILD)/fractional-scale-v1-client-protocol.h \
	$(BUILD)/tablet-unstable-v2-client-protocol.h \
	$(BUILD)/cursor-shape-v1-client-protocol.h

PROTO_SRCS := \
	$(BUILD)/xdg-shell-client-protocol.c \
	$(BUILD)/wlr-layer-shell-unstable-v1-client-protocol.c \
	$(BUILD)/ext-workspace-v1-client-protocol.c \
	$(BUILD)/viewporter-client-protocol.c \
	$(BUILD)/fractional-scale-v1-client-protocol.c \
	$(BUILD)/tablet-unstable-v2-client-protocol.c \
	$(BUILD)/cursor-shape-v1-client-protocol.c

SRCS := \
	src/main.c \
	src/wl_bar.c \
	src/render.c \
	src/sys.c \
	src/audio.c \
	src/tray.c

HDRS := \
	src/wl_bar.h \
	src/render.h \
	src/sys.h \
	src/audio.h \
	src/tray.h

.PHONY: all asan install clean

all: $(BUILD)/wlbar

asan: $(BUILD)/wlbar-asan

$(BUILD):
	@mkdir -p $(BUILD)

$(BUILD)/xdg-shell-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WL_PROTO)/stable/xdg-shell/xdg-shell.xml $@
$(BUILD)/xdg-shell-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WL_PROTO)/stable/xdg-shell/xdg-shell.xml $@

$(BUILD)/wlr-layer-shell-unstable-v1-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(LAYER_XML) $@
$(BUILD)/wlr-layer-shell-unstable-v1-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(LAYER_XML) $@

$(BUILD)/ext-workspace-v1-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WL_PROTO)/staging/ext-workspace/ext-workspace-v1.xml $@
$(BUILD)/ext-workspace-v1-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WL_PROTO)/staging/ext-workspace/ext-workspace-v1.xml $@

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

$(BUILD)/wlbar: $(PROTO_HDRS) $(PROTO_SRCS) $(SRCS) $(HDRS)
	$(CC) $(WARN) -I$(BUILD) -Isrc $(OPT) $(PKG_CFLAGS) -o $@ $(SRCS) $(PROTO_SRCS) $(PKG_LIBS)

$(BUILD)/wlbar-asan: $(PROTO_HDRS) $(PROTO_SRCS) $(SRCS) $(HDRS)
	$(CC) $(WARN) -I$(BUILD) -Isrc $(ASAN) $(PKG_CFLAGS) -o $@ $(SRCS) $(PROTO_SRCS) $(PKG_LIBS)

install: all
	install -Dm755 $(BUILD)/wlbar $(PREFIX)/bin/wlbar
	strip -s $(PREFIX)/bin/wlbar 2>/dev/null || true

clean:
	rm -rf $(BUILD)
