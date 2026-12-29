#define _GNU_SOURCE
#include "wl_in.h"
#include "ext-data-control-v1-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#define MAX_CLIP_BYTES (10U * 1024U * 1024U)

typedef struct {
    struct ext_data_control_offer_v1 *offer;
    char utf8_mime[64];
    int utf8_prio; /* 3=text/plain;charset=utf-8, 2=UTF8_STRING, 1=text/plain */
    bool has_png;
} OfferInfo;

struct WlInput {
    WlClipChangedCb on_clip;
    void *ud;

    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_seat *seat;
    struct zwlr_virtual_pointer_manager_v1 *vptr_mgr;
    struct zwp_virtual_keyboard_manager_v1 *vkbd_mgr;
    struct ext_data_control_manager_v1 *dc_mgr;

    struct zwlr_virtual_pointer_v1 *vptr;
    struct zwp_virtual_keyboard_v1 *vkbd;
    struct ext_data_control_device_v1 *dc_dev;

    /* Outgoing clipboard selection owned by wllink */
    struct ext_data_control_source_v1 *dc_src;
    ClipKind own_kind;
    uint8_t *own_data;
    size_t own_len;
    uint8_t last_sha256[32];
    bool has_last_sha;

    OfferInfo *cur_offer;

    /* XKB state for UTF-8 text typing -> keycode/shift/altgr resolution */
    struct xkb_context *xkb_ctx;
    struct xkb_keymap *xkb_keymap;
    uint32_t mods_depressed;
    uint32_t mod5_mask;
};

static uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000ULL + ts.tv_nsec / 1000000ULL);
}

/* ---------- Virtual Keyboard XKB Keymap Upload ---------- */

static void upload_default_keymap(WlInput *w) {
    if (!w->vkbd || !w->xkb_ctx) return;
    struct xkb_rule_names names = {
        .rules = "evdev",
        .model = "pc105",
        .layout = "us",
        .variant = "altgr-intl",
        .options = "",
    };
    w->xkb_keymap = xkb_keymap_new_from_names(w->xkb_ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!w->xkb_keymap) {
        names.variant = "";
        w->xkb_keymap = xkb_keymap_new_from_names(w->xkb_ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    }
    if (!w->xkb_keymap) return;

    xkb_mod_index_t m5 = xkb_keymap_mod_get_index(w->xkb_keymap, "Mod5");
    w->mod5_mask = (m5 != XKB_MOD_INVALID && m5 < 32) ? (1U << m5) : (1U << 7);

    char *str = xkb_keymap_get_as_string(w->xkb_keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    if (!str) return;
    size_t sz = strlen(str) + 1;

    int fd = memfd_create("wllink-keymap", MFD_CLOEXEC);
    if (fd >= 0) {
        if (ftruncate(fd, (off_t)sz) == 0) {
            ssize_t wr = write(fd, str, sz);
            (void)wr;
            lseek(fd, 0, SEEK_SET);
            zwp_virtual_keyboard_v1_keymap(w->vkbd, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, (uint32_t)sz);
        }
        close(fd);
    }
    free(str);
}

/* ---------- ext-data-control-v1 Clipboard ---------- */

static void dc_src_send(void *ud, struct ext_data_control_source_v1 *src,
                        const char *mime, int32_t fd) {
    (void)src; (void)mime;
    WlInput *w = ud;
    if (w->own_data && w->own_len > 0) {
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        size_t off = 0;
        while (off < w->own_len) {
            ssize_t n = write(fd, w->own_data + off, w->own_len - off);
            if (n > 0) {
                off += (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                struct pollfd pf = { .fd = fd, .events = POLLOUT };
                if (poll(&pf, 1, 2000) > 0 && (pf.revents & POLLOUT)) continue;
            }
            break;
        }
    }
    close(fd);
}

static void dc_src_cancelled(void *ud, struct ext_data_control_source_v1 *src) {
    WlInput *w = ud;
    if (w->dc_src == src) {
        ext_data_control_source_v1_destroy(src);
        w->dc_src = NULL;
    }
}

static const struct ext_data_control_source_v1_listener dc_src_listener = {
    .send = dc_src_send,
    .cancelled = dc_src_cancelled,
};

static void offer_on_mime(void *ud, struct ext_data_control_offer_v1 *offer, const char *mime) {
    (void)offer;
    OfferInfo *oi = ud;
    if (!mime) return;
    int prio = 0;
    if (strcmp(mime, "text/plain;charset=utf-8") == 0) prio = 3;
    else if (strcmp(mime, "UTF8_STRING") == 0) prio = 2;
    else if (strcmp(mime, "text/plain") == 0) prio = 1;
    if (prio > oi->utf8_prio) {
        oi->utf8_prio = prio;
        snprintf(oi->utf8_mime, sizeof(oi->utf8_mime), "%.63s", mime);
    } else if (strcmp(mime, "image/png") == 0) {
        oi->has_png = true;
    }
}

static const struct ext_data_control_offer_v1_listener offer_listener = {
    .offer = offer_on_mime,
};

static void destroy_offer(OfferInfo **oip) {
    if (!oip || !*oip) return;
    if ((*oip)->offer) ext_data_control_offer_v1_destroy((*oip)->offer);
    free(*oip);
    *oip = NULL;
}

static void dc_dev_offer(void *ud, struct ext_data_control_device_v1 *dev,
                         struct ext_data_control_offer_v1 *id) {
    (void)ud; (void)dev;
    if (!id) return;
    OfferInfo *oi = calloc(1, sizeof(*oi));
    if (!oi) { ext_data_control_offer_v1_destroy(id); return; }
    oi->offer = id;
    ext_data_control_offer_v1_add_listener(id, &offer_listener, oi);
}

static uint8_t *read_offer_pipe(WlInput *w, struct ext_data_control_offer_v1 *offer,
                                const char *mime, size_t *out_len) {
    *out_len = 0;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) return NULL;
    ext_data_control_offer_v1_receive(offer, mime, pfd[1]);
    close(pfd[1]);
    wl_display_flush(w->display);

    int fl = fcntl(pfd[0], F_GETFL, 0);
    if (fl >= 0) fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);

    size_t cap = 4096, len = 0;
    uint8_t *buf = malloc(cap);
    if (!buf) { close(pfd[0]); return NULL; }

    struct pollfd pf = { .fd = pfd[0], .events = POLLIN };
    while (poll(&pf, 1, 250) > 0) {
        if (!(pf.revents & POLLIN)) break;
        if (len + 4096 > cap) {
            if (cap >= MAX_CLIP_BYTES) break;
            size_t ncap = cap * 2;
            if (ncap > MAX_CLIP_BYTES) ncap = MAX_CLIP_BYTES;
            uint8_t *nb = realloc(buf, ncap);
            if (!nb) break;
            buf = nb;
            cap = ncap;
        }
        ssize_t n = read(pfd[0], buf + len, cap - len);
        if (n <= 0) break;
        len += (size_t)n;
    }
    close(pfd[0]);
    if (len == 0) { free(buf); return NULL; }
    *out_len = len;
    return buf;
}

static bool read_and_emit_offer(WlInput *w, OfferInfo *oi, bool ignore_dedup) {
    if (!oi || !w->on_clip) return false;
    if (w->dc_src != NULL) return false; /* we currently own selection -> never read ourselves */

    ClipKind kind = CLIP_UTF8;
    const char *mime = NULL;
    if (oi->utf8_prio > 0) {
        kind = CLIP_UTF8;
        mime = oi->utf8_mime;
    } else if (oi->has_png) {
        kind = CLIP_PNG;
        mime = "image/png";
    } else {
        return false;
    }

    size_t len = 0;
    uint8_t *data = read_offer_pipe(w, oi->offer, mime, &len);
    if (!data || len == 0) { free(data); return false; }

    uint8_t sha[32];
    crypto_hash_sha256(sha, data, len);
    if (!ignore_dedup && w->has_last_sha && memcmp(sha, w->last_sha256, 32) == 0) {
        free(data);
        return false;
    }
    bool sent = w->on_clip(w->ud, kind, sha, data, len);
    if (sent) {
        memcpy(w->last_sha256, sha, 32);
        w->has_last_sha = true;
    }
    free(data);
    return sent;
}

static void dc_dev_selection(void *ud, struct ext_data_control_device_v1 *dev,
                             struct ext_data_control_offer_v1 *id) {
    (void)dev;
    WlInput *w = ud;
    destroy_offer(&w->cur_offer);
    if (!id) return;
    OfferInfo *oi = ext_data_control_offer_v1_get_user_data(id);
    w->cur_offer = oi;
    /* Do NOT auto-push every Ctrl+C to the phone (avoids notification spam & secret leaks);
     * clipboard is sent explicitly via "Send Clipboard" / wllink-ctl clip. */
}

static void dc_dev_finished(void *ud, struct ext_data_control_device_v1 *dev) {
    WlInput *w = ud;
    if (w->dc_dev == dev) {
        ext_data_control_device_v1_destroy(dev);
        w->dc_dev = NULL;
    }
}

static void dc_dev_primary(void *ud, struct ext_data_control_device_v1 *dev,
                           struct ext_data_control_offer_v1 *id) {
    (void)ud; (void)dev;
    if (id) {
        OfferInfo *oi = ext_data_control_offer_v1_get_user_data(id);
        destroy_offer(&oi);
    }
}

static const struct ext_data_control_device_v1_listener dc_dev_listener = {
    .data_offer = dc_dev_offer,
    .selection = dc_dev_selection,
    .finished = dc_dev_finished,
    .primary_selection = dc_dev_primary,
};

/* ---------- Registry ---------- */

static void reg_global(void *ud, struct wl_registry *reg, uint32_t name,
                       const char *iface, uint32_t ver) {
    WlInput *w = ud;
    if (strcmp(iface, wl_seat_interface.name) == 0 && !w->seat) {
        w->seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 7 ? ver : 7);
    } else if (strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name) == 0) {
        w->vptr_mgr = wl_registry_bind(reg, name, &zwlr_virtual_pointer_manager_v1_interface, ver < 2 ? ver : 2);
    } else if (strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name) == 0) {
        w->vkbd_mgr = wl_registry_bind(reg, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
    } else if (strcmp(iface, ext_data_control_manager_v1_interface.name) == 0) {
        w->dc_mgr = wl_registry_bind(reg, name, &ext_data_control_manager_v1_interface, 1);
    }
}

static void reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener reg_listener = { .global = reg_global, .global_remove = reg_remove };

/* ---------- Public API ---------- */

WlInput *wl_in_create(WlClipChangedCb on_clip, void *ud) {
    WlInput *w = calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->on_clip = on_clip;
    w->ud = ud;
    w->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);

    w->display = wl_display_connect(NULL);
    if (!w->display) { wl_in_destroy(w); return NULL; }

    w->registry = wl_display_get_registry(w->display);
    wl_registry_add_listener(w->registry, &reg_listener, w);
    wl_display_roundtrip(w->display);

    if (w->vptr_mgr) {
        w->vptr = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(w->vptr_mgr, w->seat);
    }
    if (w->vkbd_mgr && w->seat) {
        w->vkbd = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(w->vkbd_mgr, w->seat);
        upload_default_keymap(w);
    }
    if (w->dc_mgr && w->seat) {
        w->dc_dev = ext_data_control_manager_v1_get_data_device(w->dc_mgr, w->seat);
        ext_data_control_device_v1_add_listener(w->dc_dev, &dc_dev_listener, w);
    }
    wl_display_roundtrip(w->display);
    return w;
}

void wl_in_destroy(WlInput *w) {
    if (!w) return;
    destroy_offer(&w->cur_offer);
    if (w->dc_src) ext_data_control_source_v1_destroy(w->dc_src);
    if (w->dc_dev) ext_data_control_device_v1_destroy(w->dc_dev);
    if (w->vkbd) zwp_virtual_keyboard_v1_destroy(w->vkbd);
    if (w->vptr) zwlr_virtual_pointer_v1_destroy(w->vptr);
    if (w->dc_mgr) ext_data_control_manager_v1_destroy(w->dc_mgr);
    if (w->vkbd_mgr) zwp_virtual_keyboard_manager_v1_destroy(w->vkbd_mgr);
    if (w->vptr_mgr) zwlr_virtual_pointer_manager_v1_destroy(w->vptr_mgr);
    if (w->seat) wl_seat_destroy(w->seat);
    if (w->registry) wl_registry_destroy(w->registry);
    if (w->display) wl_display_disconnect(w->display);
    if (w->xkb_keymap) xkb_keymap_unref(w->xkb_keymap);
    if (w->xkb_ctx) xkb_context_unref(w->xkb_ctx);
    free(w->own_data);
    free(w);
}

int wl_in_get_fd(const WlInput *w) {
    return (w && w->display) ? wl_display_get_fd(w->display) : -1;
}

bool wl_in_prepare_read(WlInput *w) {
    if (!w || !w->display) return false;
    while (wl_display_prepare_read(w->display) != 0) {
        if (wl_display_dispatch_pending(w->display) < 0) return false;
    }
    wl_display_flush(w->display);
    return true;
}

bool wl_in_read_events(WlInput *w) {
    if (!w || !w->display) return false;
    if (wl_display_read_events(w->display) < 0) return false;
    return wl_display_dispatch_pending(w->display) >= 0;
}

void wl_in_cancel_read(WlInput *w) {
    if (w && w->display) wl_display_cancel_read(w->display);
}

void wl_in_flush(WlInput *w) {
    if (w && w->display) wl_display_flush(w->display);
}

void wl_in_reset_clip_dedup(WlInput *w) {
    if (w) w->has_last_sha = false;
}

bool wl_in_push_current_clipboard(WlInput *w) {
    if (!w || !w->cur_offer) return false;
    return read_and_emit_offer(w, w->cur_offer, true);
}

void wl_in_pointer_move(WlInput *w, double dx, double dy) {
    if (!w || !w->vptr) return;
    zwlr_virtual_pointer_v1_motion(w->vptr, now_ms(),
                                   wl_fixed_from_double(dx), wl_fixed_from_double(dy));
    zwlr_virtual_pointer_v1_frame(w->vptr);
    wl_display_flush(w->display);
}

void wl_in_pointer_button(WlInput *w, uint32_t linux_btn, bool pressed) {
    if (!w || !w->vptr) return;
    zwlr_virtual_pointer_v1_button(w->vptr, now_ms(), linux_btn,
                                   pressed ? WL_POINTER_BUTTON_STATE_PRESSED
                                           : WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(w->vptr);
    wl_display_flush(w->display);
}

void wl_in_pointer_scroll(WlInput *w, double dx, double dy) {
    if (!w || !w->vptr) return;
    uint32_t t = now_ms();
    zwlr_virtual_pointer_v1_axis_source(w->vptr, WL_POINTER_AXIS_SOURCE_FINGER);
    if (dy != 0.0) zwlr_virtual_pointer_v1_axis(w->vptr, t, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(dy));
    if (dx != 0.0) zwlr_virtual_pointer_v1_axis(w->vptr, t, WL_POINTER_AXIS_HORIZONTAL_SCROLL, wl_fixed_from_double(dx));
    zwlr_virtual_pointer_v1_frame(w->vptr);
    wl_display_flush(w->display);
}

static uint32_t mod_mask_for_evdev(uint32_t key) {
    switch (key) {
    case KEY_LEFTSHIFT:  case KEY_RIGHTSHIFT: return 1U << 0;
    case KEY_LEFTCTRL:   case KEY_RIGHTCTRL:  return 1U << 2;
    case KEY_LEFTALT:    case KEY_RIGHTALT:   return 1U << 3;
    case KEY_LEFTMETA:   case KEY_RIGHTMETA:  return 1U << 6;
    default: return 0;
    }
}

void wl_in_key_evdev(WlInput *w, uint32_t evdev_key, bool pressed) {
    if (!w || !w->vkbd) return;
    uint32_t mm = mod_mask_for_evdev(evdev_key);
    if (mm) {
        if (pressed) w->mods_depressed |= mm;
        else w->mods_depressed &= ~mm;
        zwp_virtual_keyboard_v1_modifiers(w->vkbd, w->mods_depressed, 0, 0, 0);
    }
    zwp_virtual_keyboard_v1_key(w->vkbd, now_ms(), evdev_key,
                                pressed ? WL_KEYBOARD_KEY_STATE_PRESSED
                                        : WL_KEYBOARD_KEY_STATE_RELEASED);
    wl_display_flush(w->display);
}

/* Fast ASCII + common punctuation typing through the uploaded US XKB keymap */
static bool ascii_to_evdev(char c, uint32_t *out_key, bool *out_shift) {
    *out_shift = false;
    static const char *row_lo = "`1234567890-=qwertyuiop[]\\asdfghjkl;'zxcvbnm,./";
    static const char *row_hi = "~!@#$%^&*()_+QWERTYUIOP{}|ASDFGHJKL:\"ZXCVBNM<>?";
    static const uint16_t keys[] = {
        KEY_GRAVE, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9, KEY_0, KEY_MINUS, KEY_EQUAL,
        KEY_Q, KEY_W, KEY_E, KEY_R, KEY_T, KEY_Y, KEY_U, KEY_I, KEY_O, KEY_P, KEY_LEFTBRACE, KEY_RIGHTBRACE, KEY_BACKSLASH,
        KEY_A, KEY_S, KEY_D, KEY_F, KEY_G, KEY_H, KEY_J, KEY_K, KEY_L, KEY_SEMICOLON, KEY_APOSTROPHE,
        KEY_Z, KEY_X, KEY_C, KEY_V, KEY_B, KEY_N, KEY_M, KEY_COMMA, KEY_DOT, KEY_SLASH
    };
    if (c == ' ')  { *out_key = KEY_SPACE; return true; }
    if (c == '\n') { *out_key = KEY_ENTER; return true; }
    if (c == '\t') { *out_key = KEY_TAB;   return true; }
    if (c == '\b') { *out_key = KEY_BACKSPACE; return true; }
    for (size_t i = 0; row_lo[i]; i++) {
        if (row_lo[i] == c) { *out_key = keys[i]; return true; }
        if (row_hi[i] == c) { *out_key = keys[i]; *out_shift = true; return true; }
    }
    return false;
}

static void tap_evdev_with_mods(WlInput *w, uint32_t key, uint32_t extra_mods) {
    uint32_t mods = w->mods_depressed | extra_mods;
    if (mods != w->mods_depressed) {
        zwp_virtual_keyboard_v1_modifiers(w->vkbd, mods, 0, 0, 0);
    }
    zwp_virtual_keyboard_v1_key(w->vkbd, now_ms(), key, WL_KEYBOARD_KEY_STATE_PRESSED);
    zwp_virtual_keyboard_v1_key(w->vkbd, now_ms(), key, WL_KEYBOARD_KEY_STATE_RELEASED);
    if (mods != w->mods_depressed) {
        zwp_virtual_keyboard_v1_modifiers(w->vkbd, w->mods_depressed, 0, 0, 0);
    }
}

static size_t decode_utf8_cp(const char *s, size_t len, uint32_t *out_cp) {
    uint8_t c0 = (uint8_t)s[0];
    if (c0 < 0x80) { *out_cp = c0; return 1; }
    if ((c0 & 0xE0) == 0xC0 && len >= 2) {
        *out_cp = ((uint32_t)(c0 & 0x1F) << 6) | ((uint32_t)s[1] & 0x3F);
        return 2;
    }
    if ((c0 & 0xF0) == 0xE0 && len >= 3) {
        *out_cp = ((uint32_t)(c0 & 0x0F) << 12) | (((uint32_t)s[1] & 0x3F) << 6) | ((uint32_t)s[2] & 0x3F);
        return 3;
    }
    if ((c0 & 0xF8) == 0xF0 && len >= 4) {
        *out_cp = ((uint32_t)(c0 & 0x07) << 18) | (((uint32_t)s[1] & 0x3F) << 12)
                | (((uint32_t)s[2] & 0x3F) << 6) | ((uint32_t)s[3] & 0x3F);
        return 4;
    }
    *out_cp = 0;
    return 1;
}

static bool lookup_xkb_direct(WlInput *w, uint32_t cp, uint32_t *out_evdev, uint32_t *out_mods) {
    if (!w->xkb_keymap) return false;
    xkb_keysym_t target = xkb_utf32_to_keysym(cp);
    if (target == XKB_KEY_NoSymbol) return false;
    xkb_keycode_t min_kc = xkb_keymap_min_keycode(w->xkb_keymap);
    xkb_keycode_t max_kc = xkb_keymap_max_keycode(w->xkb_keymap);
    for (xkb_keycode_t kc = min_kc; kc <= max_kc; kc++) {
        if (kc < 8) continue;
        xkb_level_index_t nlv = xkb_keymap_num_levels_for_key(w->xkb_keymap, kc, 0);
        if (nlv > 4) nlv = 4;
        for (xkb_level_index_t lv = 0; lv < nlv; lv++) {
            const xkb_keysym_t *syms = NULL;
            int n = xkb_keymap_key_get_syms_by_level(w->xkb_keymap, kc, 0, lv, &syms);
            for (int i = 0; i < n; i++) {
                if (syms[i] == target) {
                    *out_evdev = (uint32_t)(kc - 8);
                    *out_mods = ((lv & 1U) ? 1U : 0U) | ((lv & 2U) ? w->mod5_mask : 0U);
                    return true;
                }
            }
        }
    }
    return false;
}

static bool lookup_dead_accent(uint32_t cp, uint32_t *dead_key, bool *dead_shift, char *base) {
    static const struct { uint32_t cp; uint16_t dk; uint8_t dsh; char ch; } map[] = {
        /* Grave (AltGr + `) */
        { 0x00E0, KEY_GRAVE, 0, 'a' }, { 0x00C0, KEY_GRAVE, 0, 'A' },
        { 0x00E8, KEY_GRAVE, 0, 'e' }, { 0x00C8, KEY_GRAVE, 0, 'E' },
        { 0x00EC, KEY_GRAVE, 0, 'i' }, { 0x00CC, KEY_GRAVE, 0, 'I' },
        { 0x00F2, KEY_GRAVE, 0, 'o' }, { 0x00D2, KEY_GRAVE, 0, 'O' },
        { 0x00F9, KEY_GRAVE, 0, 'u' }, { 0x00D9, KEY_GRAVE, 0, 'U' },
        /* Tilde (AltGr + Shift + `) */
        { 0x00E3, KEY_GRAVE, 1, 'a' }, { 0x00C3, KEY_GRAVE, 1, 'A' },
        { 0x00F5, KEY_GRAVE, 1, 'o' }, { 0x00D5, KEY_GRAVE, 1, 'O' },
        { 0x00F1, KEY_GRAVE, 1, 'n' }, { 0x00D1, KEY_GRAVE, 1, 'N' },
        /* Circumflex (AltGr + 6) */
        { 0x00E2, KEY_6, 0, 'a' }, { 0x00C2, KEY_6, 0, 'A' },
        { 0x00EA, KEY_6, 0, 'e' }, { 0x00CA, KEY_6, 0, 'E' },
        { 0x00EE, KEY_6, 0, 'i' }, { 0x00CE, KEY_6, 0, 'I' },
        { 0x00F4, KEY_6, 0, 'o' }, { 0x00D4, KEY_6, 0, 'O' },
        { 0x00FB, KEY_6, 0, 'u' }, { 0x00DB, KEY_6, 0, 'U' },
        /* Acute (AltGr + ') */
        { 0x00E1, KEY_APOSTROPHE, 0, 'a' }, { 0x00C1, KEY_APOSTROPHE, 0, 'A' },
        { 0x00E9, KEY_APOSTROPHE, 0, 'e' }, { 0x00C9, KEY_APOSTROPHE, 0, 'E' },
        { 0x00ED, KEY_APOSTROPHE, 0, 'i' }, { 0x00CD, KEY_APOSTROPHE, 0, 'I' },
        { 0x00F3, KEY_APOSTROPHE, 0, 'o' }, { 0x00D3, KEY_APOSTROPHE, 0, 'O' },
        { 0x00FA, KEY_APOSTROPHE, 0, 'u' }, { 0x00DA, KEY_APOSTROPHE, 0, 'U' },
        /* Diaeresis (AltGr + Shift + ') */
        { 0x00E4, KEY_APOSTROPHE, 1, 'a' }, { 0x00C4, KEY_APOSTROPHE, 1, 'A' },
        { 0x00EB, KEY_APOSTROPHE, 1, 'e' }, { 0x00CB, KEY_APOSTROPHE, 1, 'E' },
        { 0x00EF, KEY_APOSTROPHE, 1, 'i' }, { 0x00CF, KEY_APOSTROPHE, 1, 'I' },
        { 0x00F6, KEY_APOSTROPHE, 1, 'o' }, { 0x00D6, KEY_APOSTROPHE, 1, 'O' },
        { 0x00FC, KEY_APOSTROPHE, 1, 'u' }, { 0x00DC, KEY_APOSTROPHE, 1, 'U' },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (map[i].cp == cp) {
            *dead_key = map[i].dk;
            *dead_shift = (map[i].dsh != 0);
            *base = map[i].ch;
            return true;
        }
    }
    return false;
}

void wl_in_key_utf8(WlInput *w, const char *utf8, size_t len) {
    if (!w || !w->vkbd || !utf8 || len == 0) return;
    size_t i = 0;
    while (i < len) {
        uint32_t cp = 0;
        size_t adv = decode_utf8_cp(utf8 + i, len - i, &cp);
        i += adv;
        if (cp == 0) continue;

        if (cp < 0x80) {
            uint32_t key = 0;
            bool need_shift = false;
            if (ascii_to_evdev((char)cp, &key, &need_shift)) {
                tap_evdev_with_mods(w, key, need_shift ? 1U : 0U);
            }
            continue;
        }
        uint32_t evdev = 0, emods = 0;
        if (lookup_xkb_direct(w, cp, &evdev, &emods)) {
            tap_evdev_with_mods(w, evdev, emods);
            continue;
        }
        uint32_t dk = 0;
        bool dsh = false;
        char base = 0;
        if (lookup_dead_accent(cp, &dk, &dsh, &base)) {
            uint32_t bkey = 0;
            bool bsh = false;
            if (ascii_to_evdev(base, &bkey, &bsh)) {
                tap_evdev_with_mods(w, dk, w->mod5_mask | (dsh ? 1U : 0U));
                tap_evdev_with_mods(w, bkey, bsh ? 1U : 0U);
            }
        }
    }
    wl_display_flush(w->display);
}

void wl_in_set_clipboard(WlInput *w, ClipKind kind, const uint8_t sha256[32],
                         const uint8_t *data, size_t len) {
    if (!w || !w->dc_mgr || !w->dc_dev || !data || len == 0 || len > MAX_CLIP_BYTES) return;
    if (w->has_last_sha && memcmp(sha256, w->last_sha256, 32) == 0) return;

    uint8_t *copy = malloc(len);
    if (!copy) return;
    memcpy(copy, data, len);
    free(w->own_data);
    w->own_data = copy;
    w->own_len = len;
    w->own_kind = kind;
    memcpy(w->last_sha256, sha256, 32);
    w->has_last_sha = true;

    if (w->dc_src) {
        ext_data_control_source_v1_destroy(w->dc_src);
        w->dc_src = NULL;
    }
    w->dc_src = ext_data_control_manager_v1_create_data_source(w->dc_mgr);
    ext_data_control_source_v1_add_listener(w->dc_src, &dc_src_listener, w);
    if (kind == CLIP_PNG) {
        ext_data_control_source_v1_offer(w->dc_src, "image/png");
    } else {
        ext_data_control_source_v1_offer(w->dc_src, "text/plain;charset=utf-8");
        ext_data_control_source_v1_offer(w->dc_src, "UTF8_STRING");
        ext_data_control_source_v1_offer(w->dc_src, "text/plain");
    }
    ext_data_control_device_v1_set_selection(w->dc_dev, w->dc_src);
    wl_display_flush(w->display);
}
