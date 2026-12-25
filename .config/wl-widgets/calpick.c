/*
 * calpick — Pure-Wayland calendar popover built on wl_card.h
 * Anchored directly under Waybar's clock pill (solid OLED #09090b, 1px hairline border, 0 MB idle).
 *
 * Clean OS header: month title + prev/next/expand icon buttons, zero instructional footer.
 * Supports 1-month (default) and 3-month (-3) views, scroll wheel, <-/->/hjkl, t/0 (today), 1/3/Tab.
 */

#include "wl_card.h"

#define MONTH_W   216.0
#define MONTH_GAP 22.0
#define PAD_X     16.0
#define PAD_TOP   14.0
#define PAD_BOT   14.0
#define HDR_H     28.0
#define WDAY_H    22.0
#define ROW_H     25.0
#define BTN_SZ    22.0

typedef enum {
    HOV_NONE = 0,
    HOV_PREV,
    HOV_NEXT,
    HOV_MODE,
    HOV_TITLE,
} HoverZone;

typedef struct {
    int modes; /* 1 or 3 */
    int today_y, today_m, today_d;
    int cur_y, cur_m;
    HoverZone hover;
    double prev_x, prev_y;
    double next_x, next_y;
    double mode_x, mode_y;
    double title_x, title_w;
} CalState;

static const char *MONTH_NAMES[12] = {
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December"
};
static const char *WDAYS[7] = { "Su", "Mo", "Tu", "We", "Th", "Fr", "Sa" };

static bool is_leap(int y) {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

static int days_in_month(int y, int m) {
    static const int d[12] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
    return (m == 2 && is_leap(y)) ? 29 : d[m - 1];
}

/* 0 = Sunday .. 6 = Saturday */
static int weekday_of_first(int y, int m) {
    static const int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    int yy = y - (m < 3 ? 1 : 0);
    return (yy + yy / 4 - yy / 100 + yy / 400 + t[m - 1] + 1) % 7;
}

static void shift_ym(int *y, int *m, int delta) {
    *m += delta;
    while (*m > 12) { *m -= 12; (*y)++; }
    while (*m < 1)  { *m += 12; (*y)--; }
}

static int weeks_needed(int y, int m) {
    int total = weekday_of_first(y, m) + days_in_month(y, m);
    return (total + 6) / 7;
}

static void sync_card_size(WlCard *card, CalState *s) {
    int max_rows = 5;
    if (s->modes == 1) {
        max_rows = weeks_needed(s->cur_y, s->cur_m);
    } else {
        for (int off = -1; off <= 1; off++) {
            int y = s->cur_y, m = s->cur_m;
            shift_ym(&y, &m, off);
            int r = weeks_needed(y, m);
            if (r > max_rows) max_rows = r;
        }
    }
    double w = (s->modes == 1)
        ? (2.0 * PAD_X + MONTH_W)
        : (2.0 * PAD_X + 3.0 * MONTH_W + 2.0 * MONTH_GAP);
    double h = PAD_TOP + HDR_H + WDAY_H + max_rows * ROW_H + PAD_BOT;
    wl_card_set_size(card, w, h);
}

static void draw_month_grid(WlCard *card, cairo_t *cr, CalState *s, double ox, int y, int m) {
    const WlTheme *t = &card->theme;
    double col_w = MONTH_W / 7.0;

    /* Weekday headers */
    double wy = PAD_TOP + HDR_H + WDAY_H * 0.5;
    for (int c = 0; c < 7; c++) {
        wl_draw_text(card, cr, WDAYS[c], ox + (c + 0.5) * col_w, wy,
                     10.5, false, t->muted, WL_ALIGN_CENTER);
    }

    /* Days grid */
    int first = weekday_of_first(y, m);
    int ndays = days_in_month(y, m);
    double grid_y = PAD_TOP + HDR_H + WDAY_H;

    for (int d = 1; d <= ndays; d++) {
        int slot = first + (d - 1);
        int col = slot % 7;
        int row = slot / 7;
        double cx = ox + (col + 0.5) * col_w;
        double cy = grid_y + (row + 0.5) * ROW_H;

        bool is_today = (y == s->today_y && m == s->today_m && d == s->today_d);
        if (is_today) {
            double pw = col_w - 4.0;
            double ph = ROW_H - 3.0;
            wl_rounded_rect(cr, cx - pw * 0.5, cy - ph * 0.5, pw, ph, t->inner_radius);
            wl_set_color(cr, t->accent);
            cairo_fill(cr);
        }

        char num[4];
        snprintf(num, sizeof(num), "%d", d);
        wl_draw_text(card, cr, num, cx, cy, 12.0, is_today,
                     is_today ? t->accent_fg : t->fg, WL_ALIGN_CENTER);
    }
}

static bool hit_box(double cx, double cy, double x, double y, double w, double h) {
    return cx >= x && cx <= x + w && cy >= y && cy <= y + h;
}

static HoverZone hit_zone(CalState *s, double cx, double cy) {
    if (hit_box(cx, cy, s->prev_x, s->prev_y, BTN_SZ, BTN_SZ)) return HOV_PREV;
    if (hit_box(cx, cy, s->next_x, s->next_y, BTN_SZ, BTN_SZ)) return HOV_NEXT;
    if (hit_box(cx, cy, s->mode_x, s->mode_y, BTN_SZ, BTN_SZ)) return HOV_MODE;
    bool away = (s->cur_y != s->today_y || s->cur_m != s->today_m);
    if (away && hit_box(cx, cy, s->title_x, PAD_TOP, s->title_w, HDR_H)) return HOV_TITLE;
    return HOV_NONE;
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    CalState *s = (CalState *)ud;
    const WlTheme *t = &card->theme;
    double hy = PAD_TOP + (HDR_H - 4.0) * 0.5;
    double by = hy - BTN_SZ * 0.5;

    if (s->modes == 1) {
        /* 1-month header: Month Year left, [<] [>] [expand] right */
        char title[48];
        snprintf(title, sizeof(title), "%s %d", MONTH_NAMES[s->cur_m - 1], s->cur_y);
        s->title_x = PAD_X + 2.0;
        s->title_w = wl_draw_text(card, cr, title, s->title_x, hy, 12.5, true,
                                  (s->hover == HOV_TITLE) ? t->accent : t->fg_bright, WL_ALIGN_LEFT);

        s->mode_x = card->card_w - PAD_X - BTN_SZ;
        s->next_x = s->mode_x - BTN_SZ - 2.0;
        s->prev_x = s->next_x - BTN_SZ - 2.0;
        s->prev_y = s->next_y = s->mode_y = by;

        wl_draw_icon_btn(card, cr, "󰅁", s->prev_x, s->prev_y, BTN_SZ, 14.0, s->hover == HOV_PREV, false);
        wl_draw_icon_btn(card, cr, "󰅂", s->next_x, s->next_y, BTN_SZ, 14.0, s->hover == HOV_NEXT, false);
        wl_draw_icon_btn(card, cr, "󰊓", s->mode_x, s->mode_y, BTN_SZ, 12.5, s->hover == HOV_MODE, false);

        draw_month_grid(card, cr, s, PAD_X, s->cur_y, s->cur_m);
    } else {
        /* 3-month header: [<] far left, 3 month titles centered over grids, [>] [collapse] far right */
        s->prev_x = PAD_X;
        s->mode_x = card->card_w - PAD_X - BTN_SZ;
        s->next_x = s->mode_x - BTN_SZ - 2.0;
        s->prev_y = s->next_y = s->mode_y = by;

        wl_draw_icon_btn(card, cr, "󰅁", s->prev_x, s->prev_y, BTN_SZ, 14.0, s->hover == HOV_PREV, false);
        wl_draw_icon_btn(card, cr, "󰅂", s->next_x, s->next_y, BTN_SZ, 14.0, s->hover == HOV_NEXT, false);
        wl_draw_icon_btn(card, cr, "󰊔", s->mode_x, s->mode_y, BTN_SZ, 12.5, s->hover == HOV_MODE, false);

        for (int i = 0; i < 3; i++) {
            int y = s->cur_y, m = s->cur_m;
            shift_ym(&y, &m, i - 1);
            double ox = PAD_X + i * (MONTH_W + MONTH_GAP);

            char title[48];
            snprintf(title, sizeof(title), "%s %d", MONTH_NAMES[m - 1], y);
            bool is_mid = (i == 1);
            double cx = ox + MONTH_W * 0.5;
            if (i == 2) cx -= 14.0; /* optical clearance for right icon buttons */
            double tw = wl_draw_text(card, cr, title, cx, hy, 12.5, true,
                                     (is_mid && s->hover == HOV_TITLE) ? t->accent : t->fg_bright, WL_ALIGN_CENTER);
            if (is_mid) { s->title_x = cx - tw * 0.5; s->title_w = tw; }

            draw_month_grid(card, cr, s, ox, y, m);

            if (i < 2) {
                double dx = ox + MONTH_W + MONTH_GAP * 0.5;
                cairo_move_to(cr, floor(dx) + 0.5, PAD_TOP + 2.0);
                cairo_line_to(cr, floor(dx) + 0.5, card->card_h - PAD_BOT);
                WlColor div = t->border; div.a = 0.65;
                wl_set_color(cr, div);
                cairo_set_line_width(cr, 1.0);
                cairo_stroke(cr);
            }
        }
    }
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    CalState *s = (CalState *)ud;
    HoverZone z = hit_zone(s, cx, cy);
    if (z != s->hover) {
        s->hover = z;
        wl_card_redraw(card);
    }
    return z != HOV_NONE;
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    CalState *s = (CalState *)ud;
    if (btn == BTN_MIDDLE) {
        s->cur_y = s->today_y;
        s->cur_m = s->today_m;
        sync_card_size(card, s);
        return;
    }
    if (btn != BTN_LEFT) return;

    HoverZone z = hit_zone(s, cx, cy);
    if (z == HOV_PREV) {
        shift_ym(&s->cur_y, &s->cur_m, -1);
        sync_card_size(card, s);
    } else if (z == HOV_NEXT) {
        shift_ym(&s->cur_y, &s->cur_m, 1);
        sync_card_size(card, s);
    } else if (z == HOV_MODE) {
        s->modes = (s->modes == 1) ? 3 : 1;
        s->hover = HOV_NONE;
        sync_card_size(card, s);
    } else if (z == HOV_TITLE) {
        s->cur_y = s->today_y;
        s->cur_m = s->today_m;
        s->hover = HOV_NONE;
        sync_card_size(card, s);
    }
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    (void)cx; (void)cy;
    CalState *s = (CalState *)ud;
    shift_ym(&s->cur_y, &s->cur_m, dy > 0 ? 1 : -1);
    sync_card_size(card, s);
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    (void)utf8; (void)ctrl; (void)shift;
    CalState *s = (CalState *)ud;
    switch (sym) {
        case XKB_KEY_Escape:
        case XKB_KEY_q:
        case XKB_KEY_Q:
            wl_card_quit(card);
            return;
        case XKB_KEY_space:
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
        case XKB_KEY_Tab:
            s->modes = (s->modes == 1) ? 3 : 1;
            sync_card_size(card, s);
            return;
        case XKB_KEY_1:
            s->modes = 1;
            sync_card_size(card, s);
            return;
        case XKB_KEY_3:
            s->modes = 3;
            sync_card_size(card, s);
            return;
        case XKB_KEY_Left:
        case XKB_KEY_h:
        case XKB_KEY_Up:
        case XKB_KEY_k:
            shift_ym(&s->cur_y, &s->cur_m, -1);
            sync_card_size(card, s);
            return;
        case XKB_KEY_Right:
        case XKB_KEY_l:
        case XKB_KEY_Down:
        case XKB_KEY_j:
            shift_ym(&s->cur_y, &s->cur_m, 1);
            sync_card_size(card, s);
            return;
        case XKB_KEY_t:
        case XKB_KEY_T:
        case XKB_KEY_0:
            s->cur_y = s->today_y;
            s->cur_m = s->today_m;
            sync_card_size(card, s);
            return;
        default:
            break;
    }
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    bool bench = false;
    int init_modes = 1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--bench") == 0) bench = true;
        else if (strcmp(argv[i], "-3") == 0) init_modes = 3;
    }

    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);

    CalState s;
    memset(&s, 0, sizeof(s));
    s.modes   = init_modes;
    s.today_y = lt.tm_year + 1900;
    s.today_m = lt.tm_mon + 1;
    s.today_d = lt.tm_mday;
    s.cur_y   = s.today_y;
    s.cur_m   = s.today_m;

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name   = "calpick";
    card.mode_tag   = (init_modes == 3) ? "full" : "compact";
    card.anchor     = WL_ANCHOR_TOP_CENTER;
    card.top_offset = 32.0;
    card.bench_mode = bench;
    card.t_start_ms = t0;
    card.ud = &s;
    card.cb = (WlCardCallbacks){
        .on_draw   = cb_draw,
        .on_motion = cb_motion,
        .on_click  = cb_click,
        .on_scroll = cb_scroll,
        .on_key    = cb_key,
    };

    sync_card_size(&card, &s);
    return wl_card_run(&card);
}
