#define _GNU_SOURCE
#include "icons.h"
#include "wl_card.h"

#include <sys/wait.h>
#include <systemd/sd-bus.h>

#define VR_DEST  "org.voidrose.Notify"
#define VR_PATH  "/org/voidrose/Notify"
#define VR_IFACE "org.voidrose.Notify"

#define CARD_W       392.0
#define HDR_H         48.0
#define ROW_H         58.0
#define LIST_PAD       6.0
#define MAX_LIST_H   360.0
#define EMPTY_LIST_H 108.0
#define MAX_ITEMS     32

typedef struct {
    uint32_t id;
    char app_name[64];
    char summary[160];
    char body[256];
    char icon_name[128];
    char usb_dev[64];
    int64_t created_wall;
    uint8_t urgency;
} HistItem;

typedef enum {
    HOV_NONE = 0,
    HOV_DND,
    HOV_CLEAR,
    HOV_ROW,
    HOV_ROW_DEL,
} HovKind;

typedef struct {
    sd_bus *bus;
    bool dnd;
    bool daemon_ok;

    HistItem items[MAX_ITEMS];
    int nitems;

    int sel_idx;        /* keyboard selection (-1 = none) */
    HovKind hov_kind;
    int hov_row;

    double scroll_y;
    double max_scroll;
    double list_h;
} PickState;

/* ---------- D-Bus Helpers ---------- */

static void load_from_daemon(PickState *st) {
    st->nitems = 0;
    st->dnd = false;
    st->daemon_ok = false;
    if (!st->bus) return;

    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    if (sd_bus_call_method(st->bus, VR_DEST, VR_PATH, VR_IFACE, "GetDnd", &err, &rep, "") >= 0 && rep) {
        int on = 0;
        sd_bus_message_read(rep, "b", &on);
        st->dnd = (on != 0);
        st->daemon_ok = true;
    }
    sd_bus_message_unref(rep);
    sd_bus_error_free(&err);
    rep = NULL;

    if (sd_bus_call_method(st->bus, VR_DEST, VR_PATH, VR_IFACE, "ListHistory", &err, &rep, "") >= 0 && rep) {
        st->daemon_ok = true;
        if (sd_bus_message_enter_container(rep, 'a', "(ussssxsy)") >= 0) {
            uint32_t id = 0;
            const char *app = NULL, *sum = NULL, *body = NULL, *ico = NULL, *usb = NULL;
            int64_t ts = 0;
            uint8_t urg = 1;
            while (st->nitems < MAX_ITEMS &&
                   sd_bus_message_read(rep, "(ussssxsy)",
                                       &id, &app, &sum, &body, &ico, &ts, &usb, &urg) > 0) {
                HistItem *it = &st->items[st->nitems++];
                memset(it, 0, sizeof(*it));
                it->id = id;
                if (app)  snprintf(it->app_name,  sizeof(it->app_name),  "%.63s",  app);
                if (sum)  snprintf(it->summary,   sizeof(it->summary),   "%.159s", sum);
                if (body) snprintf(it->body,      sizeof(it->body),      "%.255s", body);
                if (ico)  snprintf(it->icon_name, sizeof(it->icon_name), "%.127s", ico);
                if (usb)  snprintf(it->usb_dev,   sizeof(it->usb_dev),   "%.63s",  usb);
                it->created_wall = ts;
                it->urgency = urg;
            }
            sd_bus_message_exit_container(rep);
        }
    }
    sd_bus_message_unref(rep);
    sd_bus_error_free(&err);
}

static void toggle_dnd(PickState *st) {
    if (!st->bus) return;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    if (sd_bus_call_method(st->bus, VR_DEST, VR_PATH, VR_IFACE, "ToggleDnd", &err, &rep, "") >= 0 && rep) {
        int on = 0;
        sd_bus_message_read(rep, "b", &on);
        st->dnd = (on != 0);
    }
    sd_bus_message_unref(rep);
    sd_bus_error_free(&err);
}

static void clear_all(PickState *st) {
    if (!st->bus) return;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_call_method(st->bus, VR_DEST, VR_PATH, VR_IFACE, "ClearHistory", &err, NULL, "");
    sd_bus_error_free(&err);
    st->nitems = 0;
    st->sel_idx = -1;
    st->scroll_y = 0.0;
}

static void remove_item(PickState *st, int idx) {
    if (idx < 0 || idx >= st->nitems) return;
    uint32_t id = st->items[idx].id;
    if (st->bus) {
        sd_bus_error err = SD_BUS_ERROR_NULL;
        sd_bus_call_method(st->bus, VR_DEST, VR_PATH, VR_IFACE, "RemoveHistory", &err, NULL, "u", id);
        sd_bus_error_free(&err);
    }
    if (idx < st->nitems - 1) {
        memmove(&st->items[idx], &st->items[idx + 1],
                (size_t)(st->nitems - 1 - idx) * sizeof(HistItem));
    }
    st->nitems--;
    if (st->sel_idx >= st->nitems) st->sel_idx = st->nitems - 1;
}

static void open_usb_item(PickState *st, const char *dev) {
    if (!st->bus || !dev || !dev[0]) return;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_call_method(st->bus, VR_DEST, VR_PATH, VR_IFACE, "OpenUsb", &err, NULL, "s", dev);
    sd_bus_error_free(&err);
}

static void copy_text_bg(const char *txt) {
    if (!txt || !txt[0]) return;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) return;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    if (pid > 0) {
        close(pfd[0]);
        size_t len = strlen(txt);
        size_t off = 0;
        while (off < len) {
            ssize_t w = write(pfd[1], txt + off, len - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        close(pfd[1]);
        waitpid(pid, NULL, 0);
        return;
    }
    close(pfd[1]);
    if (fork() != 0) _exit(0);
    setsid();
    dup2(pfd[0], STDIN_FILENO);
    close(pfd[0]);
    execlp("wl-copy", "wl-copy", (char *)NULL);
    _exit(127);
}

/* ---------- Geometry & Helpers ---------- */

static void update_layout(WlCard *card, PickState *st) {
    if (st->nitems == 0) {
        st->list_h = EMPTY_LIST_H;
        st->max_scroll = 0.0;
        st->scroll_y = 0.0;
    } else {
        double content_h = (double)st->nitems * ROW_H + 2.0 * LIST_PAD;
        st->list_h = content_h < MAX_LIST_H ? content_h : MAX_LIST_H;
        st->max_scroll = content_h > st->list_h ? (content_h - st->list_h) : 0.0;
        if (st->scroll_y > st->max_scroll) st->scroll_y = st->max_scroll;
        if (st->scroll_y < 0.0) st->scroll_y = 0.0;
    }
    wl_card_set_size(card, CARD_W, HDR_H + st->list_h);
}

static void format_age(int64_t ts, char *buf, size_t sz) {
    time_t now = time(NULL);
    int64_t d = (int64_t)now - ts;
    if (d < 60)         snprintf(buf, sz, "now");
    else if (d < 3600)  snprintf(buf, sz, "%lldm", (long long)(d / 60));
    else if (d < 86400) snprintf(buf, sz, "%lldh", (long long)(d / 3600));
    else                snprintf(buf, sz, "%lldd", (long long)(d / 86400));
}

static void hit_test(const PickState *st, double cx, double cy, HovKind *kind, int *row) {
    *kind = HOV_NONE;
    *row = -1;
    if (cx < 0.0 || cx > CARD_W || cy < 0.0 || cy > HDR_H + st->list_h) return;

    /* Header interactive zones */
    if (cy < HDR_H) {
        if (cx >= 352.0 && cx <= 384.0 && cy >= 8.0 && cy <= 40.0 && st->nitems > 0) {
            *kind = HOV_CLEAR;
            return;
        }
        if (cx >= 278.0 && cx <= 350.0 && cy >= 8.0 && cy <= 40.0) {
            *kind = HOV_DND;
            return;
        }
        return;
    }

    if (st->nitems == 0) return;
    double ly = cy - HDR_H - LIST_PAD + st->scroll_y;
    if (ly < 0.0) return;
    int idx = (int)(ly / ROW_H);
    if (idx < 0 || idx >= st->nitems) return;

    *row = idx;
    if (cx >= CARD_W - 38.0 && cx <= CARD_W - 10.0) {
        *kind = HOV_ROW_DEL;
    } else {
        *kind = HOV_ROW;
    }
}

static void draw_close_x(cairo_t *cr, double cx, double cy, WlColor col) {
    double h = 3.5;
    wl_set_color(cr, col);
    cairo_set_line_width(cr, 1.3);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, cx - h, cy - h);
    cairo_line_to(cr, cx + h, cy + h);
    cairo_move_to(cr, cx + h, cy - h);
    cairo_line_to(cr, cx - h, cy + h);
    cairo_stroke(cr);
}

static void activate_row(WlCard *card, PickState *st, int idx) {
    if (idx < 0 || idx >= st->nitems) return;
    const HistItem *it = &st->items[idx];
    if (it->usb_dev[0]) {
        open_usb_item(st, it->usb_dev);
    } else {
        copy_text_bg(it->body[0] ? it->body : it->summary);
    }
    wl_card_quit(card);
}

/* ---------- WlCard Callbacks ---------- */

static void on_before_loop(WlCard *card, void *ud) {
    PickState *st = ud;
    if (sd_bus_open_user(&st->bus) >= 0) {
        load_from_daemon(st);
    }
    update_layout(card, st);
}

static void on_draw(WlCard *card, cairo_t *cr, void *ud) {
    PickState *st = ud;
    const WlTheme *t = &card->theme;
    WlColor body_col = t->fg;
    wl_parse_hex_color("#a1a1aa", &body_col);

    /* Header */
    wl_draw_text(card, cr, "Notifications", 16.0, HDR_H * 0.5, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);

    /* DND label + toggle switch */
    WlColor dnd_col = st->dnd ? t->accent : (st->hov_kind == HOV_DND ? t->fg : t->muted);
    wl_draw_text(card, cr, "DND", 310.0, HDR_H * 0.5, 10.5, true, dnd_col, WL_ALIGN_RIGHT);
    wl_draw_switch(card, cr, 318.0, (HDR_H - 15.0) * 0.5, st->dnd, st->hov_kind == HOV_DND);

    /* Clear All icon button (nf-md-notification_clear_all: 󰎟) */
    if (st->nitems > 0) {
        wl_draw_icon_btn(card, cr, "\xf3\xb0\x8e\x9f", 356.0, (HDR_H - 24.0) * 0.5,
                         24.0, 15.0, st->hov_kind == HOV_CLEAR, false);
    } else {
        WlColor dim = t->border;
        wl_parse_hex_color("#3f3f46", &dim);
        wl_draw_icon(card, cr, "\xf3\xb0\x8e\x9f", 368.0, HDR_H * 0.5, 15.0, false, dim);
    }

    wl_draw_divider(card, cr, 0.0, HDR_H, CARD_W);

    /* Empty / daemon offline state */
    if (st->nitems == 0) {
        const char *msg = st->daemon_ok ? "No notifications" : "Notification daemon offline";
        wl_draw_text(card, cr, msg, CARD_W * 0.5, HDR_H + st->list_h * 0.5,
                     11.5, false, t->muted, WL_ALIGN_CENTER);
        return;
    }

    /* Scrollable notification list */
    cairo_save(cr);
    cairo_rectangle(cr, 0.0, HDR_H + 1.0, CARD_W, st->list_h - 1.0);
    cairo_clip(cr);

    for (int i = 0; i < st->nitems; i++) {
        double ry = HDR_H + LIST_PAD + (double)i * ROW_H - st->scroll_y;
        if (ry + ROW_H < HDR_H || ry > HDR_H + st->list_h) continue;

        bool is_hov = ((st->hov_kind == HOV_ROW || st->hov_kind == HOV_ROW_DEL) && st->hov_row == i);
        bool is_hot = is_hov || (st->sel_idx == i);
        bool prev_hot = ((st->hov_kind == HOV_ROW || st->hov_kind == HOV_ROW_DEL) && st->hov_row == i - 1) ||
                        (st->sel_idx == i - 1);

        /* Inset row divider between calm unhovered rows */
        if (i > 0 && !is_hot && !prev_hot) {
            wl_set_color(cr, t->surface_hover);
            cairo_set_line_width(cr, 1.0);
            double py = floor(ry) + 0.5;
            cairo_move_to(cr, 16.0, py);
            cairo_line_to(cr, CARD_W - 16.0, py);
            cairo_stroke(cr);
        }

        if (is_hot) {
            wl_draw_row_bg(card, cr, 8.0, ry + 2.0, CARD_W - 16.0, ROW_H - 4.0, true);
        }

        const HistItem *it = &st->items[i];
        bool is_crit = (it->urgency >= 2);
        const char *glyph = wln_category_glyph(it->icon_name, it->app_name, it->summary, is_crit);
        wl_draw_icon(card, cr, glyph, 30.0, ry + ROW_H * 0.5, 16.5, false,
                     is_crit ? t->accent : t->fg_bright);

        double max_tw = CARD_W - 52.0 - 46.0;
        if (it->body[0]) {
            wl_draw_text_ellipsis(card, cr, it->summary, 52.0, ry + 20.5, max_tw, 11.5, true, t->fg_bright);
            wl_draw_text_ellipsis(card, cr, it->body,    52.0, ry + 38.0, max_tw, 10.5, false, body_col);
        } else {
            wl_draw_text_ellipsis(card, cr, it->summary, 52.0, ry + ROW_H * 0.5, max_tw, 11.5, true, t->fg_bright);
        }

        if (is_hov) {
            bool del_hot = (st->hov_kind == HOV_ROW_DEL);
            draw_close_x(cr, CARD_W - 24.0, ry + ROW_H * 0.5, del_hot ? t->fg_bright : t->muted);
        } else {
            char age[32];
            format_age(it->created_wall, age, sizeof(age));
            wl_draw_text(card, cr, age, CARD_W - 16.0, ry + 20.5, 10.0, false, t->muted, WL_ALIGN_RIGHT);
        }
    }

    if (st->max_scroll > 0.5) {
        wl_draw_scrollbar(card, cr, CARD_W - 5.0, HDR_H + 6.0,
                          st->list_h - 12.0, st->scroll_y, st->max_scroll);
    }

    cairo_restore(cr);
}

static bool on_motion(WlCard *card, double cx, double cy, void *ud) {
    PickState *st = ud;
    HovKind k;
    int r;
    hit_test(st, cx, cy, &k, &r);
    if (k != st->hov_kind || r != st->hov_row) {
        st->hov_kind = k;
        st->hov_row = r;
        wl_card_redraw(card);
    }
    return k != HOV_NONE;
}

static void on_click(WlCard *card, double cx, double cy, uint32_t button, void *ud) {
    PickState *st = ud;
    if (button != BTN_LEFT && button != BTN_RIGHT) return;
    HovKind k;
    int r;
    hit_test(st, cx, cy, &k, &r);

    if (k == HOV_DND && button == BTN_LEFT) {
        toggle_dnd(st);
        wl_card_redraw(card);
    } else if (k == HOV_CLEAR && button == BTN_LEFT) {
        clear_all(st);
        st->hov_kind = HOV_NONE;
        st->hov_row = -1;
        update_layout(card, st);
    } else if ((k == HOV_ROW_DEL && button == BTN_LEFT) ||
               ((k == HOV_ROW || k == HOV_ROW_DEL) && button == BTN_RIGHT)) {
        remove_item(st, r);
        hit_test(st, cx, cy, &st->hov_kind, &st->hov_row);
        update_layout(card, st);
    } else if (k == HOV_ROW && button == BTN_LEFT) {
        activate_row(card, st, r);
    }
}

static void on_scroll(WlCard *card, double cx, double cy, double delta_y, void *ud) {
    PickState *st = ud;
    if (st->max_scroll <= 0.5) return;
    st->scroll_y += delta_y * 34.0;
    if (st->scroll_y < 0.0) st->scroll_y = 0.0;
    if (st->scroll_y > st->max_scroll) st->scroll_y = st->max_scroll;
    hit_test(st, cx, cy, &st->hov_kind, &st->hov_row);
    wl_card_redraw(card);
}

static void ensure_sel_visible(PickState *st) {
    if (st->sel_idx < 0 || st->max_scroll <= 0.5) return;
    double top = (double)st->sel_idx * ROW_H;
    double bot = top + ROW_H + 2.0 * LIST_PAD;
    if (top < st->scroll_y) st->scroll_y = top;
    if (bot > st->scroll_y + st->list_h) st->scroll_y = bot - st->list_h;
    if (st->scroll_y < 0.0) st->scroll_y = 0.0;
    if (st->scroll_y > st->max_scroll) st->scroll_y = st->max_scroll;
}

static void on_key(WlCard *card, xkb_keysym_t sym, const char *utf8,
                   bool ctrl, bool shift, void *ud) {
    (void)utf8; (void)ctrl; (void)shift;
    PickState *st = ud;

    if (sym == XKB_KEY_Escape || sym == XKB_KEY_q) {
        wl_card_quit(card);
        return;
    }
    if (sym == XKB_KEY_d || sym == XKB_KEY_D) {
        toggle_dnd(st);
        wl_card_redraw(card);
        return;
    }
    if (st->nitems == 0) return;

    if (sym == XKB_KEY_Down || sym == XKB_KEY_j) {
        st->sel_idx = (st->sel_idx + 1) % st->nitems;
        ensure_sel_visible(st);
        wl_card_redraw(card);
    } else if (sym == XKB_KEY_Up || sym == XKB_KEY_k) {
        st->sel_idx = (st->sel_idx <= 0) ? (st->nitems - 1) : (st->sel_idx - 1);
        ensure_sel_visible(st);
        wl_card_redraw(card);
    } else if (sym == XKB_KEY_Delete || sym == XKB_KEY_BackSpace) {
        int idx = (st->sel_idx >= 0) ? st->sel_idx : (st->hov_row >= 0 ? st->hov_row : 0);
        remove_item(st, idx);
        update_layout(card, st);
    } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        int idx = (st->sel_idx >= 0) ? st->sel_idx : 0;
        activate_row(card, st, idx);
    }
}

int main(int argc, char **argv) {
    WlAnchorMode anchor = WL_ANCHOR_CENTER;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--top-right") == 0) anchor = WL_ANCHOR_TOP_RIGHT;
        else if (strcmp(argv[i], "--center") == 0) anchor = WL_ANCHOR_CENTER;
    }

    PickState st;
    memset(&st, 0, sizeof(st));
    st.sel_idx = -1;
    st.hov_row = -1;

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name = "wlnotifypick";
    card.mode_tag = "wlnotifypick";
    card.anchor   = anchor;
    card.card_w   = CARD_W;
    card.card_h   = HDR_H + EMPTY_LIST_H;
    card.tick_ms  = 0;
    card.ud       = &st;
    card.cb.on_before_loop = on_before_loop;
    card.cb.on_draw        = on_draw;
    card.cb.on_motion      = on_motion;
    card.cb.on_click       = on_click;
    card.cb.on_scroll      = on_scroll;
    card.cb.on_key         = on_key;

    int rc = wl_card_run(&card);
    if (st.bus) sd_bus_unref(st.bus);
    return rc;
}
