CC       := cc
SCANNER  := wayland-scanner
WL_PROTO := /usr/share/wayland-protocols
WLL_DIR  := /home/gabs/dotfiles/.config/wl-widgets

V4L2_LB_INC   := $(firstword $(wildcard /usr/src/v4l2loopback-*))
DAEMON_CFLAGS := $(shell pkg-config --cflags wayland-client libsodium opus libpipewire-0.3 xkbcommon libsystemd) $(if $(V4L2_LB_INC),-I$(V4L2_LB_INC))
DAEMON_LIBS   := $(shell pkg-config --libs   wayland-client libsodium opus libpipewire-0.3 xkbcommon libsystemd) -lm -lpthread

CAM_CFLAGS    := $(shell pkg-config --cflags libavcodec libavutil libswscale)
CAM_LIBS      := $(shell pkg-config --libs   libavcodec libavutil libswscale) -lpthread

PICK_CFLAGS := $(shell pkg-config --cflags wayland-client wayland-cursor cairo-ft freetype2 xkbcommon) -I$(WLL_DIR)
PICK_LIBS   := $(shell pkg-config --libs   wayland-client wayland-cursor cairo-ft freetype2 xkbcommon) -lm

WARN := -std=gnu17 -Wall -Wextra -Werror
OPT  := -O2 -DNDEBUG
ASAN := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer

BUILD  := build
PREFIX := $(HOME)/.local

D_PROTO_HDRS := \
	$(BUILD)/ext-data-control-v1-client-protocol.h \
	$(BUILD)/wlr-virtual-pointer-unstable-v1-client-protocol.h \
	$(BUILD)/virtual-keyboard-unstable-v1-client-protocol.h

D_PROTO_SRCS := \
	$(BUILD)/ext-data-control-v1-client-protocol.c \
	$(BUILD)/wlr-virtual-pointer-unstable-v1-client-protocol.c \
	$(BUILD)/virtual-keyboard-unstable-v1-client-protocol.c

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

SHARED_SRCS := shared/proto.c shared/noise.c
DAEMON_SRCS := linux/main.c linux/wl_in.c linux/files.c linux/audio_pw.c linux/video_proxy.c linux/media.c
CAM_SRCS    := linux/cam_worker.c linux/video_v4l.c
PICK_SRCS   := linux/wllinkpick.c linux/qr.c

.PHONY: all asan install clean

all: $(BUILD)/wllink-d $(BUILD)/wllink-cam $(BUILD)/wllink-ctl $(BUILD)/wllinkpick

asan: $(BUILD)/wllink-d-asan $(BUILD)/wllink-cam-asan $(BUILD)/wllink-ctl-asan $(BUILD)/wllinkpick-asan

$(BUILD):
	@mkdir -p $(BUILD)

$(BUILD)/ext-data-control-v1-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WL_PROTO)/staging/ext-data-control/ext-data-control-v1.xml $@
$(BUILD)/ext-data-control-v1-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WL_PROTO)/staging/ext-data-control/ext-data-control-v1.xml $@

$(BUILD)/wlr-virtual-pointer-unstable-v1-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header protocols/wlr-virtual-pointer-unstable-v1.xml $@
$(BUILD)/wlr-virtual-pointer-unstable-v1-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code protocols/wlr-virtual-pointer-unstable-v1.xml $@

$(BUILD)/virtual-keyboard-unstable-v1-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header protocols/virtual-keyboard-unstable-v1.xml $@
$(BUILD)/virtual-keyboard-unstable-v1-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code protocols/virtual-keyboard-unstable-v1.xml $@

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

$(BUILD)/wllink-d: $(D_PROTO_HDRS) $(D_PROTO_SRCS) $(SHARED_SRCS) $(DAEMON_SRCS)
	$(CC) $(WARN) -I$(BUILD) -Ishared -Ilinux $(OPT) $(DAEMON_CFLAGS) -o $@ $(SHARED_SRCS) $(DAEMON_SRCS) $(D_PROTO_SRCS) $(DAEMON_LIBS)

$(BUILD)/wllink-cam: $(CAM_SRCS)
	$(CC) $(WARN) -Ishared -Ilinux $(OPT) $(CAM_CFLAGS) -o $@ $(CAM_SRCS) $(CAM_LIBS)

$(BUILD)/wllink-ctl: linux/ctl.c
	$(CC) $(WARN) -Ishared -Ilinux $(OPT) -o $@ linux/ctl.c

$(BUILD)/wllinkpick: $(P_PROTO_HDRS) $(P_PROTO_SRCS) $(PICK_SRCS)
	$(CC) -std=gnu17 -Wall -Wextra -I$(BUILD) -Ilinux $(OPT) $(PICK_CFLAGS) -o $@ $(PICK_SRCS) $(P_PROTO_SRCS) $(PICK_LIBS)

$(BUILD)/wllink-d-asan: $(D_PROTO_HDRS) $(D_PROTO_SRCS) $(SHARED_SRCS) $(DAEMON_SRCS)
	$(CC) $(WARN) -I$(BUILD) -Ishared -Ilinux $(ASAN) $(DAEMON_CFLAGS) -o $@ $(SHARED_SRCS) $(DAEMON_SRCS) $(D_PROTO_SRCS) $(DAEMON_LIBS)

$(BUILD)/wllink-cam-asan: $(CAM_SRCS)
	$(CC) $(WARN) -Ishared -Ilinux $(ASAN) $(CAM_CFLAGS) -o $@ $(CAM_SRCS) $(CAM_LIBS)

$(BUILD)/wllink-ctl-asan: linux/ctl.c
	$(CC) $(WARN) -Ishared -Ilinux $(ASAN) -o $@ linux/ctl.c

$(BUILD)/wllinkpick-asan: $(P_PROTO_HDRS) $(P_PROTO_SRCS) $(PICK_SRCS)
	$(CC) -std=gnu17 -Wall -Wextra -I$(BUILD) -Ilinux $(ASAN) $(PICK_CFLAGS) -o $@ $(PICK_SRCS) $(P_PROTO_SRCS) $(PICK_LIBS)

install: all
	install -Dm755 $(BUILD)/wllink-d   $(PREFIX)/bin/wllink-d
	install -Dm755 $(BUILD)/wllink-cam $(PREFIX)/bin/wllink-cam
	install -Dm755 $(BUILD)/wllink-ctl $(PREFIX)/bin/wllink-ctl
	install -Dm755 $(BUILD)/wllinkpick $(PREFIX)/bin/wllinkpick
	strip -s $(PREFIX)/bin/wllink-d $(PREFIX)/bin/wllink-cam $(PREFIX)/bin/wllink-ctl $(PREFIX)/bin/wllinkpick 2>/dev/null || true

clean:
	rm -rf $(BUILD)
