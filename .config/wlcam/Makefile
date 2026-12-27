CC       := cc
SCANNER  := wayland-scanner
WL_PROTO := /usr/share/wayland-protocols

CFLAGS := $(shell pkg-config --cflags wayland-client wayland-cursor cairo-ft freetype2 xkbcommon libturbojpeg libswscale libavutil)
LIBS   := $(shell pkg-config --libs   wayland-client wayland-cursor cairo-ft freetype2 xkbcommon libturbojpeg libswscale libavutil) -lm -lpthread

WARN := -std=gnu17 -Wall -Wextra -Werror
OPT  := -O2 -DNDEBUG
ASAN := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer

BUILD  := build
PREFIX := $(HOME)/.local

PROTO_HDRS := \
	$(BUILD)/xdg-shell-client-protocol.h \
	$(BUILD)/xdg-decoration-unstable-v1-client-protocol.h \
	$(BUILD)/viewporter-client-protocol.h \
	$(BUILD)/fractional-scale-v1-client-protocol.h

PROTO_SRCS := \
	$(BUILD)/xdg-shell-client-protocol.c \
	$(BUILD)/xdg-decoration-unstable-v1-client-protocol.c \
	$(BUILD)/viewporter-client-protocol.c \
	$(BUILD)/fractional-scale-v1-client-protocol.c

.PHONY: all asan install clean

all: $(BUILD)/wlcam
asan: $(BUILD)/wlcam-asan

$(BUILD):
	@mkdir -p $(BUILD)

$(BUILD)/xdg-shell-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WL_PROTO)/stable/xdg-shell/xdg-shell.xml $@
$(BUILD)/xdg-shell-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WL_PROTO)/stable/xdg-shell/xdg-shell.xml $@

$(BUILD)/xdg-decoration-unstable-v1-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WL_PROTO)/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml $@
$(BUILD)/xdg-decoration-unstable-v1-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WL_PROTO)/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml $@

$(BUILD)/viewporter-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WL_PROTO)/stable/viewporter/viewporter.xml $@
$(BUILD)/viewporter-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WL_PROTO)/stable/viewporter/viewporter.xml $@

$(BUILD)/fractional-scale-v1-client-protocol.h: | $(BUILD)
	$(SCANNER) client-header $(WL_PROTO)/staging/fractional-scale/fractional-scale-v1.xml $@
$(BUILD)/fractional-scale-v1-client-protocol.c: | $(BUILD)
	$(SCANNER) private-code $(WL_PROTO)/staging/fractional-scale/fractional-scale-v1.xml $@

$(BUILD)/wlcam: $(PROTO_HDRS) $(PROTO_SRCS) src/main.c
	$(CC) $(WARN) -I$(BUILD) $(OPT) $(CFLAGS) -o $@ src/main.c $(PROTO_SRCS) $(LIBS)

$(BUILD)/wlcam-asan: $(PROTO_HDRS) $(PROTO_SRCS) src/main.c
	$(CC) $(WARN) -I$(BUILD) $(ASAN) $(CFLAGS) -o $@ src/main.c $(PROTO_SRCS) $(LIBS)

install: all
	install -Dm755 $(BUILD)/wlcam $(PREFIX)/bin/wlcam
	strip -s $(PREFIX)/bin/wlcam 2>/dev/null || true

clean:
	rm -rf $(BUILD)
