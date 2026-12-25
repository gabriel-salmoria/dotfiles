/*
 * shotdraw — Fast, Tight-Bordered Pure-Wayland Screenshot Annotator (0 MB idle)
 *
 * Features:
 *   - O(1) raster-baked freehand brush onto a native-res layer_surf (locked 60+ FPS forever)
 *   - Strictly clamped & Cairo-clipped to image bounds (impossible to draw outside screenshot)
 *   - Tight 8px Void Rose frame hugging the image with one compact 36px toolbar
 *   - Neutral standard annotation palette (default Red) + inline full HSV color picker
 *   - Full native-resolution PNG export with live thumbnail notification (Enter/Ctrl+C or Ctrl+S)
 */

#include "wl_card.h"
#include <math.h>
#include <time.h>
#include <sys/stat.h>

#define PAD_X       8.0
#define PAD_TOP     6.0
#define PAD_BOT     8.0
#define BAR_H       36.0
#define GAP_IMG     4.0
#define MIN_CARD_W  426.0
#define BTN_SZ      26.0
#define MAX_OPS     512
#define N_PRESETS   6

#define PICK_W      196.0
#define PICK_H      174.0
#define SV_W        176
#define SV_H        112
#define HUE_H       14

typedef enum {
    TOOL_BRUSH = 0,
    TOOL_ARROW = 1,
    TOOL_RECT  = 2,
    TOOL_HIGH  = 3,
    TOOL_BLUR  = 4,
    TOOL_TEXT  = 5,
    N_TOOLS    = 6
} DrawTool;

typedef struct {
    double x, y;
} Pt;

typedef struct {
    DrawTool tool;
    WlColor color;
    double width;
    double x0, y0, x1, y1;
    Pt *pts;
    int npts, cap;
    char text[192];
} DrawOp;

typedef struct {
    cairo_surface_t *base;
    cairo_surface_t *layer;
    int img_w, img_h;

    double disp_scale;
    double canvas_x, canvas_y, canvas_w, canvas_h;
    bool sized_for_output;

    DrawTool tool;
    int color_idx;        /* 0..N_PRESETS-1 for preset, -1 for custom HSV */
    WlColor active_color;
    int width_idx;

    /* Inline HSV color picker */
    bool picker_open;
    double pick_h, pick_s, pick_v; /* h in [0,360), s,v in [0,1] */
    double pick_x, pick_y;
    double sv_x, sv_y;
    double hue_x, hue_y;
    int pick_drag; /* 0=none, 1=sv, 2=hue */
    cairo_surface_t *sv_surf;
    cairo_surface_t *hue_surf;
    double sv_cached_h;

    DrawOp ops[MAX_OPS];
    int op_count;
    int op_total;

    bool drawing;
    DrawOp cur;

    bool typing;
    double text_x, text_y;
    char text_buf[192];
    size_t text_len;

    /* Toolbar hitboxes */
    double tool_x[N_TOOLS], tool_y;
    double col_x[N_PRESETS], col_y;
    double pick_btn_x, pick_btn_y;
    double sz_x, sz_y, sz_w;
    double act_x[3], act_y;

    int hov_tool;
    int hov_col;
    bool hov_pick_btn;
    bool hov_sz;
    int hov_act;

    int export_mode; /* 0: cancel, 1: copy, 2: save+copy */
} DrawState;

static const char *TOOL_ICONS[N_TOOLS] = { "󰏫", "󰜷", "󰄱", "󰸱", "󰂵", "󰊄" };
/* Neutral universal annotation defaults (Red first, not tied to desktop theme) */
static const WlColor PALETTE[N_PRESETS] = {
    { 0.937, 0.267, 0.267, 1.0 }, /* #ef4444 Red (default) */
    { 0.961, 0.620, 0.043, 1.0 }, /* #f59e0b Amber */
    { 0.133, 0.773, 0.369, 1.0 }, /* #22c55e Green */
    { 0.231, 0.510, 0.965, 1.0 }, /* #3b82f6 Blue */
    { 0.980, 0.980, 0.980, 1.0 }, /* #fafafa White */
    { 0.035, 0.035, 0.043, 1.0 }, /* #09090b Black */
};
static const double WIDTHS[5] = { 2.5, 4.0, 6.5, 10.0, 16.0 };

static WlColor hsv_to_rgb(double h, double s, double v) {
    h = fmod(h, 360.0);
    if (h < 0.0) h += 360.0;
    double c = v * s;
    double x = c * (1.0 - fabs(fmod(h / 60.0, 2.0) - 1.0));
    double m = v - c;
    double r = 0, g = 0, b = 0;
    if (h < 60.0)       { r = c; g = x; b = 0; }
    else if (h < 120.0) { r = x; g = c; b = 0; }
    else if (h < 180.0) { r = 0; g = c; b = x; }
    else if (h < 240.0) { r = 0; g = x; b = c; }
    else if (h < 300.0) { r = x; g = 0; b = c; }
    else                { r = c; g = 0; b = x; }
    return (WlColor){ r + m, g + m, b + m, 1.0 };
}

static void rgb_to_hsv(WlColor col, double *oh, double *os, double *ov) {
    double r = col.r, g = col.g, b = col.b;
    double mx = fmax(r, fmax(g, b));
    double mn = fmin(r, fmin(g, b));
    double d = mx - mn;
    double h = 0.0;
    if (d > 1e-6) {
        if (mx == r) h = 60.0 * fmod((g - b) / d, 6.0);
        else if (mx == g) h = 60.0 * (((b - r) / d) + 2.0);
        else h = 60.0 * (((r - g) / d) + 4.0);
        if (h < 0.0) h += 360.0;
    }
    *oh = h;
    *os = (mx > 1e-6) ? (d / mx) : 0.0;
    *ov = mx;
}

static void ensure_hue_surf(DrawState *s) {
    if (s->hue_surf) return;
    s->hue_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, SV_W, HUE_H);
    unsigned char *data = cairo_image_surface_get_data(s->hue_surf);
    int stride = cairo_image_surface_get_stride(s->hue_surf);
    for (int x = 0; x < SV_W; x++) {
        WlColor c = hsv_to_rgb((double)x * 360.0 / (double)(SV_W - 1), 1.0, 1.0);
        uint32_t px = (0xffu << 24)
                    | ((uint32_t)llround(c.r * 255.0) << 16)
                    | ((uint32_t)llround(c.g * 255.0) << 8)
                    |  (uint32_t)llround(c.b * 255.0);
        for (int y = 0; y < HUE_H; y++) {
            ((uint32_t *)(data + y * stride))[x] = px;
        }
    }
    cairo_surface_mark_dirty(s->hue_surf);
}

static void ensure_sv_surf(DrawState *s) {
    if (s->sv_surf && fabs(s->sv_cached_h - s->pick_h) < 0.1) return;
    if (!s->sv_surf) s->sv_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, SV_W, SV_H);
    unsigned char *data = cairo_image_surface_get_data(s->sv_surf);
    int stride = cairo_image_surface_get_stride(s->sv_surf);
    WlColor pure = hsv_to_rgb(s->pick_h, 1.0, 1.0);
    for (int y = 0; y < SV_H; y++) {
        double v = 1.0 - (double)y / (double)(SV_H - 1);
        uint32_t *row = (uint32_t *)(data + y * stride);
        for (int x = 0; x < SV_W; x++) {
            double sat = (double)x / (double)(SV_W - 1);
            double r = ((1.0 - sat) + sat * pure.r) * v;
            double g = ((1.0 - sat) + sat * pure.g) * v;
            double b = ((1.0 - sat) + sat * pure.b) * v;
            row[x] = (0xffu << 24)
                   | ((uint32_t)llround(r * 255.0) << 16)
                   | ((uint32_t)llround(g * 255.0) << 8)
                   |  (uint32_t)llround(b * 255.0);
        }
    }
    cairo_surface_mark_dirty(s->sv_surf);
    s->sv_cached_h = s->pick_h;
}

typedef struct {
    const unsigned char *buf;
    size_t len, pos;
} PngIn;

static cairo_status_t png_read_cb(void *cl, unsigned char *data, unsigned int len) {
    PngIn *p = (PngIn *)cl;
    if (p->pos + len > p->len) return CAIRO_STATUS_READ_ERROR;
    memcpy(data, p->buf + p->pos, len);
    p->pos += len;
    return CAIRO_STATUS_SUCCESS;
}

static cairo_surface_t *load_png_input(const char *path) {
    if (path && path[0] && strcmp(path, "-") != 0) {
        cairo_surface_t *s = cairo_image_surface_create_from_png(path);
        if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) return s;
        cairo_surface_destroy(s);
        return NULL;
    }
    size_t cap = 262144, len = 0;
    unsigned char *buf = malloc(cap);
    if (!buf) return NULL;
    size_t n;
    while ((n = fread(buf + len, 1, cap - len, stdin)) > 0) {
        len += n;
        if (len == cap) {
            if (cap >= 64 * 1024 * 1024) break;
            cap *= 2;
            unsigned char *nb = realloc(buf, cap);
            if (!nb) break;
            buf = nb;
        }
    }
    if (len < 8) { free(buf); return NULL; }
    PngIn in = { buf, len, 0 };
    cairo_surface_t *s = cairo_image_surface_create_from_png_stream(png_read_cb, &in);
    free(buf);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(s);
        return NULL;
    }
    return s;
}

static void free_op(DrawOp *op) {
    free(op->pts);
    op->pts = NULL;
    op->npts = op->cap = 0;
}

static void op_push_pt(DrawOp *op, double x, double y) {
    if (op->npts > 0) {
        double dx = x - op->pts[op->npts - 1].x;
        double dy = y - op->pts[op->npts - 1].y;
        if (dx * dx + dy * dy < 1.5) return;
    }
    if (op->npts >= op->cap) {
        int ncap = op->cap ? op->cap * 2 : 64;
        Pt *np = realloc(op->pts, (size_t)ncap * sizeof(Pt));
        if (!np) return;
        op->pts = np;
        op->cap = ncap;
    }
    op->pts[op->npts++] = (Pt){ x, y };
}

static void clamp_img(const DrawState *s, double *ix, double *iy) {
    if (*ix < 0.0) *ix = 0.0;
    if (*iy < 0.0) *iy = 0.0;
    if (*ix > (double)s->img_w) *ix = (double)s->img_w;
    if (*iy > (double)s->img_h) *iy = (double)s->img_h;
}

static void card_to_img(const DrawState *s, double cx, double cy, double *ix, double *iy) {
    *ix = (cx - s->canvas_x) / s->disp_scale;
    *iy = (cy - s->canvas_y) / s->disp_scale;
    clamp_img(s, ix, iy);
}

static void render_op_clipped(WlCard *card, cairo_t *cr, const DrawState *s, const DrawOp *op) {
    cairo_save(cr);
    cairo_rectangle(cr, 0.0, 0.0, (double)s->img_w, (double)s->img_h);
    cairo_clip(cr);

    double lw = op->width / s->disp_scale;
    if (lw < 1.5) lw = 1.5;

    if (op->tool == TOOL_BRUSH) {
        if (op->npts <= 0) { cairo_restore(cr); return; }
        wl_set_color(cr, op->color);
        cairo_set_line_width(cr, lw);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        cairo_move_to(cr, op->pts[0].x, op->pts[0].y);
        if (op->npts == 1) cairo_line_to(cr, op->pts[0].x + 0.1, op->pts[0].y + 0.1);
        else for (int i = 1; i < op->npts; i++) cairo_line_to(cr, op->pts[i].x, op->pts[i].y);
        cairo_stroke(cr);
    } else if (op->tool == TOOL_HIGH) {
        if (op->npts <= 0) { cairo_restore(cr); return; }
        cairo_set_source_rgba(cr, op->color.r, op->color.g, op->color.b, 0.36);
        cairo_set_line_width(cr, lw * 3.4);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        cairo_move_to(cr, op->pts[0].x, op->pts[0].y);
        if (op->npts == 1) cairo_line_to(cr, op->pts[0].x + 0.1, op->pts[0].y + 0.1);
        else for (int i = 1; i < op->npts; i++) cairo_line_to(cr, op->pts[i].x, op->pts[i].y);
        cairo_stroke(cr);
    } else if (op->tool == TOOL_ARROW) {
        double dx = op->x1 - op->x0, dy = op->y1 - op->y0;
        double len = hypot(dx, dy);
        if (len < 2.0) { cairo_restore(cr); return; }
        double ang = atan2(dy, dx);
        double head = fmax(12.0, lw * 3.6);
        if (head > len * 0.45) head = len * 0.45;
        double sha_x = op->x1 - cos(ang) * head * 0.72;
        double sha_y = op->y1 - sin(ang) * head * 0.72;

        wl_set_color(cr, op->color);
        cairo_set_line_width(cr, lw);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_move_to(cr, op->x0, op->y0);
        cairo_line_to(cr, sha_x, sha_y);
        cairo_stroke(cr);

        double spread = 0.46;
        cairo_move_to(cr, op->x1, op->y1);
        cairo_line_to(cr, op->x1 - cos(ang - spread) * head, op->y1 - sin(ang - spread) * head);
        cairo_line_to(cr, op->x1 - cos(ang + spread) * head, op->y1 - sin(ang + spread) * head);
        cairo_close_path(cr);
        cairo_fill(cr);
    } else if (op->tool == TOOL_RECT) {
        double rx = fmin(op->x0, op->x1), ry = fmin(op->y0, op->y1);
        double rw = fabs(op->x1 - op->x0), rh = fabs(op->y1 - op->y0);
        if (rw < 2.0 || rh < 2.0) { cairo_restore(cr); return; }
        wl_set_color(cr, op->color);
        cairo_set_line_width(cr, lw);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        wl_rounded_rect(cr, rx, ry, rw, rh, 4.0);
        cairo_stroke(cr);
    } else if (op->tool == TOOL_BLUR) {
        int rx = (int)floor(fmin(op->x0, op->x1));
        int ry = (int)floor(fmin(op->y0, op->y1));
        int rw = (int)ceil(fabs(op->x1 - op->x0));
        int rh = (int)ceil(fabs(op->y1 - op->y0));
        if (rx < 0) { rw += rx; rx = 0; }
        if (ry < 0) { rh += ry; ry = 0; }
        if (rx + rw > s->img_w) rw = s->img_w - rx;
        if (ry + rh > s->img_h) rh = s->img_h - ry;
        if (rw < 2 || rh < 2) { cairo_restore(cr); return; }

        cairo_surface_flush(s->base);
        const unsigned char *px = cairo_image_surface_get_data(s->base);
        int stride = cairo_image_surface_get_stride(s->base);
        int blk = (int)fmax(10.0, lw * 2.4);

        for (int by = ry; by < ry + rh; by += blk) {
            int bh = (by + blk <= ry + rh) ? blk : (ry + rh - by);
            for (int bx = rx; bx < rx + rw; bx += blk) {
                int bw = (bx + blk <= rx + rw) ? blk : (rx + rw - bx);
                long sr = 0, sg = 0, sb = 0, cnt = 0;
                for (int y = by; y < by + bh; y++) {
                    const uint32_t *row = (const uint32_t *)(px + y * stride);
                    for (int x = bx; x < bx + bw; x++) {
                        uint32_t v = row[x];
                        sr += (v >> 16) & 0xff;
                        sg += (v >> 8) & 0xff;
                        sb += v & 0xff;
                        cnt++;
                    }
                }
                if (cnt > 0) {
                    cairo_set_source_rgb(cr, (double)sr / (255.0 * cnt),
                                             (double)sg / (255.0 * cnt),
                                             (double)sb / (255.0 * cnt));
                    cairo_rectangle(cr, bx, by, bw, bh);
                    cairo_fill(cr);
                }
            }
        }
    } else if (op->tool == TOOL_TEXT && op->text[0]) {
        double fsz = fmax(14.0, (12.0 + op->width * 1.8) / s->disp_scale);
        wl_select_font(card, cr, fsz, true);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, op->text, &ext);
        double pad = fsz * 0.28;
        wl_rounded_rect(cr, op->x0 - pad, op->y0 - fsz * 0.72 - pad * 0.5,
                        ext.x_advance + pad * 2.0, fsz * 1.1 + pad, 4.0 / s->disp_scale);
        double lum = 0.299 * op->color.r + 0.587 * op->color.g + 0.114 * op->color.b;
        if (lum < 0.22) cairo_set_source_rgba(cr, 0.98, 0.98, 0.98, 0.86);
        else            cairo_set_source_rgba(cr, 0.035, 0.035, 0.043, 0.86);
        cairo_fill(cr);

        wl_set_color(cr, op->color);
        cairo_move_to(cr, op->x0, op->y0);
        cairo_show_text(cr, op->text);
    }

    cairo_restore(cr);
}

static void bake_brush_segment(DrawState *s, double x0, double y0, double x1, double y1, WlColor col, double w) {
    cairo_t *lcr = cairo_create(s->layer);
    cairo_rectangle(lcr, 0.0, 0.0, (double)s->img_w, (double)s->img_h);
    cairo_clip(lcr);
    wl_set_color(lcr, col);
    double lw = w / s->disp_scale;
    if (lw < 1.5) lw = 1.5;
    cairo_set_line_width(lcr, lw);
    cairo_set_line_cap(lcr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(lcr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(lcr, x0, y0);
    cairo_line_to(lcr, x1, y1);
    cairo_stroke(lcr);
    cairo_destroy(lcr);
}

static void bake_op_to_layer(WlCard *card, DrawState *s, const DrawOp *op) {
    cairo_t *lcr = cairo_create(s->layer);
    render_op_clipped(card, lcr, s, op);
    cairo_destroy(lcr);
}

static void rebuild_layer(WlCard *card, DrawState *s) {
    cairo_t *lcr = cairo_create(s->layer);
    cairo_set_operator(lcr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(lcr);
    cairo_set_operator(lcr, CAIRO_OPERATOR_OVER);
    for (int i = 0; i < s->op_count; i++) render_op_clipped(card, lcr, s, &s->ops[i]);
    cairo_destroy(lcr);
}

static void push_op(DrawState *s, DrawOp *op) {
    for (int i = s->op_count; i < s->op_total; i++) free_op(&s->ops[i]);
    if (s->op_count >= MAX_OPS) {
        free_op(&s->ops[0]);
        memmove(&s->ops[0], &s->ops[1], (MAX_OPS - 1) * sizeof(DrawOp));
        s->op_count = MAX_OPS - 1;
    }
    s->ops[s->op_count++] = *op;
    s->op_total = s->op_count;
    memset(op, 0, sizeof(*op));
}

static void commit_text(WlCard *card, DrawState *s) {
    if (!s->typing) return;
    s->typing = false;
    if (s->text_len > 0) {
        DrawOp op;
        memset(&op, 0, sizeof(op));
        op.tool = TOOL_TEXT;
        op.color = s->active_color;
        op.width = WIDTHS[s->width_idx];
        op.x0 = s->text_x; op.y0 = s->text_y;
        snprintf(op.text, sizeof(op.text), "%s", s->text_buf);
        bake_op_to_layer(card, s, &op);
        push_op(s, &op);
    }
    s->text_buf[0] = '\0';
    s->text_len = 0;
    wl_card_redraw(card);
}

static void update_picker_from_xy(DrawState *s, double cx, double cy) {
    if (s->pick_drag == 1) {
        double sat = (cx - s->sv_x) / (double)(SV_W - 1);
        double val = 1.0 - (cy - s->sv_y) / (double)(SV_H - 1);
        if (sat < 0.0) sat = 0.0; else if (sat > 1.0) sat = 1.0;
        if (val < 0.0) val = 0.0; else if (val > 1.0) val = 1.0;
        s->pick_s = sat;
        s->pick_v = val;
        s->color_idx = -1;
        s->active_color = hsv_to_rgb(s->pick_h, s->pick_s, s->pick_v);
    } else if (s->pick_drag == 2) {
        double h = ((cx - s->hue_x) / (double)(SV_W - 1)) * 360.0;
        if (h < 0.0) h = 0.0; else if (h > 359.9) h = 359.9;
        s->pick_h = h;
        s->color_idx = -1;
        s->active_color = hsv_to_rgb(s->pick_h, s->pick_s, s->pick_v);
    }
}

static void fit_card_to_image(WlCard *card, DrawState *s) {
    double mon_w = (card->logical_w > 100) ? (double)card->logical_w : 1536.0;
    double mon_h = (card->logical_h > 100) ? (double)card->logical_h : 864.0;
    double max_cw = mon_w * 0.88 - 2.0 * PAD_X;
    double max_ch = mon_h * 0.86 - PAD_TOP - BAR_H - GAP_IMG - PAD_BOT;

    double sx = max_cw / (double)s->img_w;
    double sy = max_ch / (double)s->img_h;
    double sc = fmin(1.0, fmin(sx, sy));
    if (sc < 0.1) sc = 0.1;

    s->disp_scale = sc;
    s->canvas_w = floor((double)s->img_w * sc);
    s->canvas_h = floor((double)s->img_h * sc);

    double card_w = fmax(MIN_CARD_W, s->canvas_w + 2.0 * PAD_X);
    double card_h = PAD_TOP + BAR_H + GAP_IMG + s->canvas_h + PAD_BOT;
    s->canvas_x = floor((card_w - s->canvas_w) * 0.5);
    s->canvas_y = PAD_TOP + BAR_H + GAP_IMG;

    wl_card_set_size(card, card_w, card_h);
}

static void cb_before_loop(WlCard *card, void *ud) {
    DrawState *s = (DrawState *)ud;
    fit_card_to_image(card, s);
}

static void draw_hsv_popover(WlCard *card, cairo_t *cr, DrawState *s) {
    const WlTheme *t = &card->theme;
    ensure_hue_surf(s);
    ensure_sv_surf(s);

    s->pick_x = floor(s->pick_btn_x + BTN_SZ * 0.5 - PICK_W * 0.5);
    if (s->pick_x < PAD_X + 2.0) s->pick_x = PAD_X + 2.0;
    if (s->pick_x + PICK_W > card->card_w - PAD_X - 2.0) s->pick_x = card->card_w - PAD_X - PICK_W - 2.0;
    s->pick_y = PAD_TOP + BAR_H + 2.0;

    wl_rounded_rect(cr, s->pick_x, s->pick_y, PICK_W, PICK_H, 10.0);
    wl_set_color(cr, t->bg);
    cairo_fill(cr);
    wl_rounded_rect(cr, s->pick_x + 0.5, s->pick_y + 0.5, PICK_W - 1.0, PICK_H - 1.0, 9.5);
    wl_set_color(cr, t->border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    s->sv_x = s->pick_x + 10.0;
    s->sv_y = s->pick_y + 10.0;
    cairo_save(cr);
    wl_rounded_rect(cr, s->sv_x, s->sv_y, SV_W, SV_H, 5.0);
    cairo_clip(cr);
    cairo_set_source_surface(cr, s->sv_surf, s->sv_x, s->sv_y);
    cairo_paint(cr);
    cairo_restore(cr);

    /* SV reticle */
    double rx = s->sv_x + s->pick_s * (double)(SV_W - 1);
    double ry = s->sv_y + (1.0 - s->pick_v) * (double)(SV_H - 1);
    cairo_new_sub_path(cr);
    cairo_arc(cr, rx, ry, 5.5, 0, 2.0 * M_PI);
    cairo_set_source_rgb(cr, 0.04, 0.04, 0.05);
    cairo_set_line_width(cr, 2.4);
    cairo_stroke(cr);
    cairo_new_sub_path(cr);
    cairo_arc(cr, rx, ry, 5.5, 0, 2.0 * M_PI);
    cairo_set_source_rgb(cr, 0.98, 0.98, 0.98);
    cairo_set_line_width(cr, 1.4);
    cairo_stroke(cr);

    /* Hue spectrum bar */
    s->hue_x = s->pick_x + 10.0;
    s->hue_y = s->sv_y + SV_H + 8.0;
    cairo_save(cr);
    wl_rounded_rect(cr, s->hue_x, s->hue_y, SV_W, HUE_H, 5.0);
    cairo_clip(cr);
    cairo_set_source_surface(cr, s->hue_surf, s->hue_x, s->hue_y);
    cairo_paint(cr);
    cairo_restore(cr);

    double hx = s->hue_x + (s->pick_h / 360.0) * (double)(SV_W - 1);
    wl_rounded_rect(cr, hx - 3.0, s->hue_y - 1.5, 6.0, HUE_H + 3.0, 2.5);
    wl_set_color(cr, t->fg_bright);
    cairo_fill(cr);

    /* Bottom preview swatch + hex code */
    double fy = s->hue_y + HUE_H + 15.0;
    wl_rounded_rect(cr, s->hue_x, fy - 7.0, 22.0, 14.0, 4.0);
    wl_set_color(cr, s->active_color);
    cairo_fill(cr);
    wl_rounded_rect(cr, s->hue_x + 0.5, fy - 6.5, 21.0, 13.0, 3.5);
    wl_set_color(cr, t->border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    char hex[16];
    snprintf(hex, sizeof(hex), "#%02x%02x%02x",
             (int)llround(s->active_color.r * 255.0),
             (int)llround(s->active_color.g * 255.0),
             (int)llround(s->active_color.b * 255.0));
    wl_draw_text(card, cr, hex, s->hue_x + 30.0, fy, 11.0, true, t->fg, WL_ALIGN_LEFT);
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    DrawState *s = (DrawState *)ud;
    if (!s->sized_for_output && card->logical_w > 100) {
        s->sized_for_output = true;
        fit_card_to_image(card, s);
    }

    const WlTheme *t = &card->theme;
    double x = PAD_X, w = card->card_w - 2.0 * PAD_X;
    double by = PAD_TOP + (BAR_H - BTN_SZ) * 0.5;
    double bcy = PAD_TOP + BAR_H * 0.5;

    /* ---- Single compact toolbar ---- */
    double tx = x;
    for (int i = 0; i < N_TOOLS; i++) {
        s->tool_x[i] = tx;
        s->tool_y = by;
        bool active = ((int)s->tool == i);
        bool hot = (s->hov_tool == i);
        if (active || hot) {
            wl_rounded_rect(cr, tx, by, BTN_SZ, BTN_SZ, t->inner_radius);
            wl_set_color(cr, t->surface_hover);
            cairo_fill(cr);
        }
        wl_draw_icon(card, cr, TOOL_ICONS[i], tx + BTN_SZ * 0.5, bcy, 13.5, false,
                     active ? t->fg_bright : (hot ? t->fg_bright : t->muted));
        tx += BTN_SZ + 2.0;
    }

    const char *aicons[3] = { "󰕌", "󰆏", "󰆓" };
    double ax = x + w - (3 * BTN_SZ + 4.0);
    for (int i = 0; i < 3; i++) {
        s->act_x[i] = ax;
        s->act_y = by;
        bool hot = (s->hov_act == i);
        bool dim = (i == 0 && s->op_count == 0);
        if (hot && !dim) {
            wl_rounded_rect(cr, ax, by, BTN_SZ, BTN_SZ, t->inner_radius);
            wl_set_color(cr, t->surface_hover);
            cairo_fill(cr);
        }
        WlColor ic = dim ? t->border : (hot ? t->fg_bright : t->muted);
        wl_draw_icon(card, cr, aicons[i], ax + BTN_SZ * 0.5, bcy, 13.5, false, ic);
        ax += BTN_SZ + 2.0;
    }

    /* Center: 6 preset dots + custom HSV picker icon + compact width pill */
    double dots_w = N_PRESETS * 17.0 + BTN_SZ + 36.0;
    double mid_l = tx + 4.0, mid_r = s->act_x[0] - 4.0;
    double cx0 = mid_l + fmax(0.0, (mid_r - mid_l - dots_w) * 0.5);
    s->col_y = bcy;
    for (int i = 0; i < N_PRESETS; i++) {
        double dcx = cx0 + i * 17.0 + 8.5;
        s->col_x[i] = dcx;
        if (s->color_idx == i) {
            cairo_new_sub_path(cr);
            cairo_arc(cr, dcx, bcy, 7.2, 0, 2.0 * M_PI);
            wl_set_color(cr, t->fg_bright);
            cairo_set_line_width(cr, 1.4);
            cairo_stroke(cr);
        } else if (s->hov_col == i) {
            cairo_new_sub_path(cr);
            cairo_arc(cr, dcx, bcy, 7.2, 0, 2.0 * M_PI);
            wl_set_color(cr, t->muted);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        }
        wl_draw_dot(cr, dcx, bcy, 4.8, PALETTE[i]);
        /* Subtle rim on the black swatch so it stays readable against obsidian bg */
        if (i == N_PRESETS - 1) {
            cairo_new_sub_path(cr);
            cairo_arc(cr, dcx, bcy, 4.8, 0, 2.0 * M_PI);
            wl_set_color(cr, t->muted);
            cairo_set_line_width(cr, 0.9);
            cairo_stroke(cr);
        }
    }

    /* Custom HSV color picker button */
    s->pick_btn_x = cx0 + N_PRESETS * 17.0 + 2.0;
    s->pick_btn_y = by;
    if (s->picker_open || s->hov_pick_btn || s->color_idx < 0) {
        wl_rounded_rect(cr, s->pick_btn_x, by, BTN_SZ, BTN_SZ, t->inner_radius);
        wl_set_color(cr, t->surface_hover);
        cairo_fill(cr);
    }
    WlColor pic_col = (s->color_idx < 0) ? s->active_color : (s->hov_pick_btn || s->picker_open ? t->fg_bright : t->muted);
    wl_draw_icon(card, cr, "󰏘", s->pick_btn_x + BTN_SZ * 0.5, bcy, 13.5, false, pic_col);

    char wlbl[12];
    snprintf(wlbl, sizeof(wlbl), "%.0fpx", WIDTHS[s->width_idx]);
    s->sz_x = s->pick_btn_x + BTN_SZ + 2.0;
    s->sz_y = by + 2.0;
    s->sz_w = 34.0;
    if (s->hov_sz) {
        wl_rounded_rect(cr, s->sz_x, s->sz_y, s->sz_w, BTN_SZ - 4.0, 5.0);
        wl_set_color(cr, t->surface_hover);
        cairo_fill(cr);
    }
    wl_draw_text(card, cr, wlbl, s->sz_x + s->sz_w * 0.5, bcy, 10.5, false,
                 s->hov_sz ? t->fg_bright : t->muted, WL_ALIGN_CENTER);

    /* ---- Screenshot Canvas (strictly clipped, tight 8px frame) ---- */
    cairo_save(cr);
    cairo_rectangle(cr, s->canvas_x, s->canvas_y, s->canvas_w, s->canvas_h);
    cairo_clip(cr);

    cairo_translate(cr, s->canvas_x, s->canvas_y);
    cairo_scale(cr, s->disp_scale, s->disp_scale);

    cairo_set_source_surface(cr, s->base, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);

    cairo_set_source_surface(cr, s->layer, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);

    if (s->drawing && s->cur.tool != TOOL_BRUSH) {
        render_op_clipped(card, cr, s, &s->cur);
    }

    if (s->typing) {
        DrawOp top;
        memset(&top, 0, sizeof(top));
        top.tool = TOOL_TEXT;
        top.color = s->active_color;
        top.width = WIDTHS[s->width_idx];
        top.x0 = s->text_x; top.y0 = s->text_y;
        snprintf(top.text, sizeof(top.text), "%.190s|", s->text_buf);
        render_op_clipped(card, cr, s, &top);
    }

    cairo_restore(cr);

    cairo_rectangle(cr, s->canvas_x - 0.5, s->canvas_y - 0.5, s->canvas_w + 1.0, s->canvas_h + 1.0);
    wl_set_color(cr, t->border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    /* Floating HSV picker popover if open */
    if (s->picker_open) draw_hsv_popover(card, cr, s);
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    DrawState *s = (DrawState *)ud;
    if (s->pick_drag) {
        update_picker_from_xy(s, cx, cy);
        wl_card_redraw(card);
        return true;
    }
    if (s->drawing) {
        double ix, iy;
        card_to_img(s, cx, cy, &ix, &iy);
        if (s->cur.tool == TOOL_BRUSH) {
            double px = s->cur.npts > 0 ? s->cur.pts[s->cur.npts - 1].x : ix;
            double py = s->cur.npts > 0 ? s->cur.pts[s->cur.npts - 1].y : iy;
            int before = s->cur.npts;
            op_push_pt(&s->cur, ix, iy);
            if (s->cur.npts > before) {
                bake_brush_segment(s, px, py, ix, iy, s->cur.color, s->cur.width);
                wl_card_redraw(card);
            }
        } else if (s->cur.tool == TOOL_HIGH) {
            int before = s->cur.npts;
            op_push_pt(&s->cur, ix, iy);
            if (s->cur.npts > before) wl_card_redraw(card);
        } else {
            s->cur.x1 = ix;
            s->cur.y1 = iy;
            wl_card_redraw(card);
        }
        return false;
    }

    if (s->picker_open && cx >= s->pick_x && cx <= s->pick_x + PICK_W &&
        cy >= s->pick_y && cy <= s->pick_y + PICK_H) {
        return true;
    }

    int ot = s->hov_tool, oc = s->hov_col, oa = s->hov_act;
    bool osz = s->hov_sz, op = s->hov_pick_btn;
    s->hov_tool = -1; s->hov_col = -1; s->hov_act = -1; s->hov_sz = false; s->hov_pick_btn = false;

    for (int i = 0; i < N_TOOLS; i++) {
        if (cx >= s->tool_x[i] && cx <= s->tool_x[i] + BTN_SZ && cy >= s->tool_y && cy <= s->tool_y + BTN_SZ) {
            s->hov_tool = i; break;
        }
    }
    for (int i = 0; i < N_PRESETS; i++) {
        if (hypot(cx - s->col_x[i], cy - s->col_y) <= 8.0) { s->hov_col = i; break; }
    }
    if (cx >= s->pick_btn_x && cx <= s->pick_btn_x + BTN_SZ && cy >= s->pick_btn_y && cy <= s->pick_btn_y + BTN_SZ) {
        s->hov_pick_btn = true;
    }
    if (cx >= s->sz_x && cx <= s->sz_x + s->sz_w && cy >= s->sz_y && cy <= s->sz_y + BTN_SZ - 4.0) {
        s->hov_sz = true;
    }
    for (int i = 0; i < 3; i++) {
        if (cx >= s->act_x[i] && cx <= s->act_x[i] + BTN_SZ && cy >= s->act_y && cy <= s->act_y + BTN_SZ) {
            s->hov_act = i; break;
        }
    }

    if (ot != s->hov_tool || oc != s->hov_col || oa != s->hov_act || osz != s->hov_sz || op != s->hov_pick_btn)
        wl_card_redraw(card);

    return (s->hov_tool >= 0 || s->hov_col >= 0 || s->hov_pick_btn || s->hov_act >= 0 || s->hov_sz);
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    DrawState *s = (DrawState *)ud;
    if (btn == BTN_RIGHT) {
        if (s->picker_open) { s->picker_open = false; wl_card_redraw(card); }
        else if (s->typing) { s->typing = false; s->text_len = 0; s->text_buf[0] = '\0'; wl_card_redraw(card); }
        else if (s->op_count > 0) { s->op_count--; rebuild_layer(card, s); wl_card_redraw(card); }
        return;
    }
    if (btn != BTN_LEFT) return;

    if (s->picker_open) {
        if (cx >= s->sv_x - 4.0 && cx <= s->sv_x + SV_W + 4.0 &&
            cy >= s->sv_y - 4.0 && cy <= s->sv_y + SV_H + 4.0) {
            s->pick_drag = 1;
            update_picker_from_xy(s, cx, cy);
            wl_card_redraw(card);
            return;
        }
        if (cx >= s->hue_x - 4.0 && cx <= s->hue_x + SV_W + 4.0 &&
            cy >= s->hue_y - 4.0 && cy <= s->hue_y + HUE_H + 4.0) {
            s->pick_drag = 2;
            update_picker_from_xy(s, cx, cy);
            wl_card_redraw(card);
            return;
        }
        if (cx >= s->pick_x && cx <= s->pick_x + PICK_W &&
            cy >= s->pick_y && cy <= s->pick_y + PICK_H) {
            return;
        }
        s->picker_open = false;
        wl_card_redraw(card);
        if (s->hov_pick_btn) return;
    }

    if (s->hov_pick_btn) {
        s->picker_open = !s->picker_open;
        if (s->picker_open) rgb_to_hsv(s->active_color, &s->pick_h, &s->pick_s, &s->pick_v);
        wl_card_redraw(card);
        return;
    }
    if (s->hov_tool >= 0) {
        if (s->typing) commit_text(card, s);
        s->tool = (DrawTool)s->hov_tool;
        wl_card_redraw(card);
        return;
    }
    if (s->hov_col >= 0) {
        s->color_idx = s->hov_col;
        s->active_color = PALETTE[s->color_idx];
        wl_card_redraw(card);
        return;
    }
    if (s->hov_sz) {
        s->width_idx = (s->width_idx + 1) % 5;
        wl_card_redraw(card);
        return;
    }
    if (s->hov_act >= 0) {
        if (s->typing) commit_text(card, s);
        if (s->hov_act == 0) {
            if (s->op_count > 0) { s->op_count--; rebuild_layer(card, s); wl_card_redraw(card); }
        } else if (s->hov_act == 1) {
            s->export_mode = 1;
            wl_card_quit(card);
        } else if (s->hov_act == 2) {
            s->export_mode = 2;
            wl_card_quit(card);
        }
        return;
    }

    /* Ignore clicks outside strict image canvas */
    if (cx < s->canvas_x || cx > s->canvas_x + s->canvas_w ||
        cy < s->canvas_y || cy > s->canvas_y + s->canvas_h) {
        if (s->typing) commit_text(card, s);
        return;
    }

    double ix, iy;
    card_to_img(s, cx, cy, &ix, &iy);

    if (s->tool == TOOL_TEXT) {
        if (s->typing) commit_text(card, s);
        s->typing = true;
        s->text_x = ix;
        s->text_y = iy;
        s->text_buf[0] = '\0';
        s->text_len = 0;
        wl_card_redraw(card);
        return;
    }

    if (s->typing) commit_text(card, s);
    free_op(&s->cur);
    memset(&s->cur, 0, sizeof(s->cur));
    s->cur.tool = s->tool;
    s->cur.color = s->active_color;
    s->cur.width = WIDTHS[s->width_idx];
    s->cur.x0 = s->cur.x1 = ix;
    s->cur.y0 = s->cur.y1 = iy;
    s->drawing = true;

    if (s->tool == TOOL_BRUSH) {
        op_push_pt(&s->cur, ix, iy);
        bake_brush_segment(s, ix, iy, ix + 0.1, iy + 0.1, s->cur.color, s->cur.width);
    } else if (s->tool == TOOL_HIGH) {
        op_push_pt(&s->cur, ix, iy);
    }
    wl_card_redraw(card);
}

static void cb_release(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    DrawState *s = (DrawState *)ud;
    if (btn != BTN_LEFT) return;
    if (s->pick_drag) { s->pick_drag = 0; return; }
    if (!s->drawing) return;
    s->drawing = false;

    double ix, iy;
    card_to_img(s, cx, cy, &ix, &iy);
    if (s->cur.tool == TOOL_BRUSH) {
        double px = s->cur.npts > 0 ? s->cur.pts[s->cur.npts - 1].x : ix;
        double py = s->cur.npts > 0 ? s->cur.pts[s->cur.npts - 1].y : iy;
        op_push_pt(&s->cur, ix, iy);
        bake_brush_segment(s, px, py, ix, iy, s->cur.color, s->cur.width);
        push_op(s, &s->cur);
    } else if (s->cur.tool == TOOL_HIGH) {
        op_push_pt(&s->cur, ix, iy);
        bake_op_to_layer(card, s, &s->cur);
        push_op(s, &s->cur);
    } else {
        s->cur.x1 = ix;
        s->cur.y1 = iy;
        if (hypot(s->cur.x1 - s->cur.x0, s->cur.y1 - s->cur.y0) >= 2.0) {
            bake_op_to_layer(card, s, &s->cur);
            push_op(s, &s->cur);
        } else {
            free_op(&s->cur);
        }
    }
    wl_card_redraw(card);
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    (void)cx; (void)cy;
    DrawState *s = (DrawState *)ud;
    if (dy < 0 && s->width_idx < 4) s->width_idx++;
    else if (dy > 0 && s->width_idx > 0) s->width_idx--;
    wl_card_redraw(card);
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    DrawState *s = (DrawState *)ud;
    if (s->typing) {
        if (sym == XKB_KEY_Escape) {
            s->typing = false; s->text_buf[0] = '\0'; s->text_len = 0; wl_card_redraw(card);
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            commit_text(card, s);
        } else if (sym == XKB_KEY_BackSpace) {
            if (s->text_len > 0) {
                s->text_len--;
                while (s->text_len > 0 && (((unsigned char)s->text_buf[s->text_len] & 0xc0) == 0x80)) s->text_len--;
                s->text_buf[s->text_len] = '\0';
                wl_card_redraw(card);
            }
        } else if (!ctrl && utf8[0] && (unsigned char)utf8[0] >= 0x20) {
            size_t ul = strlen(utf8);
            if (s->text_len + ul < sizeof(s->text_buf)) {
                memcpy(s->text_buf + s->text_len, utf8, ul);
                s->text_len += ul;
                s->text_buf[s->text_len] = '\0';
                wl_card_redraw(card);
            }
        }
        return;
    }

    if (sym == XKB_KEY_Escape) {
        if (s->picker_open) { s->picker_open = false; wl_card_redraw(card); }
        else wl_card_quit(card);
        return;
    }
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { s->export_mode = 1; wl_card_quit(card); return; }

    if (ctrl) {
        if ((sym == XKB_KEY_z || sym == XKB_KEY_Z) && shift) {
            if (s->op_count < s->op_total) {
                bake_op_to_layer(card, s, &s->ops[s->op_count]);
                s->op_count++;
                wl_card_redraw(card);
            }
            return;
        }
        if (sym == XKB_KEY_z || sym == XKB_KEY_Z) {
            if (s->op_count > 0) { s->op_count--; rebuild_layer(card, s); wl_card_redraw(card); }
            return;
        }
        if (sym == XKB_KEY_y || sym == XKB_KEY_Y) {
            if (s->op_count < s->op_total) {
                bake_op_to_layer(card, s, &s->ops[s->op_count]);
                s->op_count++;
                wl_card_redraw(card);
            }
            return;
        }
        if (sym == XKB_KEY_c || sym == XKB_KEY_C) { s->export_mode = 1; wl_card_quit(card); return; }
        if (sym == XKB_KEY_s || sym == XKB_KEY_S) { s->export_mode = 2; wl_card_quit(card); return; }
        return;
    }

    switch (sym) {
        case XKB_KEY_1: case XKB_KEY_b: s->tool = TOOL_BRUSH; wl_card_redraw(card); break;
        case XKB_KEY_2: case XKB_KEY_a: s->tool = TOOL_ARROW; wl_card_redraw(card); break;
        case XKB_KEY_3: case XKB_KEY_r: s->tool = TOOL_RECT;  wl_card_redraw(card); break;
        case XKB_KEY_4: case XKB_KEY_h: s->tool = TOOL_HIGH;  wl_card_redraw(card); break;
        case XKB_KEY_5: case XKB_KEY_x: s->tool = TOOL_BLUR;  wl_card_redraw(card); break;
        case XKB_KEY_6: case XKB_KEY_t: s->tool = TOOL_TEXT;  wl_card_redraw(card); break;
        case XKB_KEY_c:
            s->picker_open = !s->picker_open;
            if (s->picker_open) rgb_to_hsv(s->active_color, &s->pick_h, &s->pick_s, &s->pick_v);
            wl_card_redraw(card);
            break;
        case XKB_KEY_bracketleft: case XKB_KEY_minus:
            if (s->width_idx > 0) { s->width_idx--; wl_card_redraw(card); }
            break;
        case XKB_KEY_bracketright: case XKB_KEY_plus: case XKB_KEY_equal:
            if (s->width_idx < 4) { s->width_idx++; wl_card_redraw(card); }
            break;
        default: break;
    }
}

static void export_result(const DrawState *s) {
    cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, s->img_w, s->img_h);
    cairo_t *cr = cairo_create(out);
    cairo_set_source_surface(cr, s->base, 0, 0);
    cairo_paint(cr);
    cairo_set_source_surface(cr, s->layer, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);

    char path[PATH_MAX], base_name[64];
    if (s->export_mode == 2) {
        const char *home = getenv("HOME");
        if (!home) home = "/tmp";
        char dir[PATH_MAX];
        snprintf(dir, sizeof(dir), "%s/Pictures", home);
        mkdir(dir, 0755);
        snprintf(dir, sizeof(dir), "%s/Pictures/Screenshots", home);
        mkdir(dir, 0755);
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(base_name, sizeof(base_name), "%Y-%m-%d_%H-%M-%S.png", &tm);
        snprintf(path, sizeof(path), "%.3800s/%s", dir, base_name);
    } else {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        snprintf(path, sizeof(path), "%.3800s/shot-preview.png", rt ? rt : "/tmp");
        snprintf(base_name, sizeof(base_name), "Copied to clipboard");
    }

    cairo_surface_write_to_png(out, path);

    /* Uniform 44x44 cover-cropped thumbnail so every screenshot toast has identical height */
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char thumb_path[PATH_MAX];
    snprintf(thumb_path, sizeof(thumb_path), "%.3800s/shot-thumb.png", rt ? rt : "/tmp");
    int sw = cairo_image_surface_get_width(out);
    int sh = cairo_image_surface_get_height(out);
    if (sw > 0 && sh > 0) {
        const int sz = 44;
        cairo_surface_t *th = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, sz, sz);
        cairo_t *tcr = cairo_create(th);
        double sc = fmax((double)sz / (double)sw, (double)sz / (double)sh);
        cairo_translate(tcr, ((double)sz - sw * sc) * 0.5, ((double)sz - sh * sc) * 0.5);
        cairo_scale(tcr, sc, sc);
        cairo_set_source_surface(tcr, out, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(tcr), CAIRO_FILTER_BILINEAR);
        cairo_paint(tcr);
        cairo_destroy(tcr);
        cairo_surface_write_to_png(th, thumb_path);
        cairo_surface_destroy(th);
    }
    cairo_surface_destroy(out);

    const char *body = (s->export_mode == 2) ? "Saved to Screenshots" : "Copied to clipboard";
    char cmd[PATH_MAX * 2 + 256];
    snprintf(cmd, sizeof(cmd),
             "wl-copy -t image/png < '%.3800s' && "
             "notify-send -a Screenshot -h string:x-canonical-private-synchronous:screenshot -i '%.3800s' -t 2500 'Screenshot' '%s'",
             path, thumb_path, body);
    pid_t p = fork();
    if (p == 0) { setsid(); execlp("sh", "sh", "-c", cmd, NULL); _exit(127); }
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    const char *path = NULL;
    bool bench = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--bench") == 0) bench = true;
        else if (!path) path = argv[i];
    }

    DrawState s;
    memset(&s, 0, sizeof(s));
    s.tool = TOOL_BRUSH;
    s.color_idx = 0;
    s.active_color = PALETTE[0]; /* Red default */
    s.width_idx = 1;             /* 4px */
    s.sv_cached_h = -1.0;
    s.hov_tool = -1; s.hov_col = -1; s.hov_act = -1;

    s.base = load_png_input(path);
    if (!s.base) {
        fprintf(stderr, "shotdraw: failed to read PNG input\n");
        return 1;
    }
    s.img_w = cairo_image_surface_get_width(s.base);
    s.img_h = cairo_image_surface_get_height(s.base);
    if (s.img_w <= 0 || s.img_h <= 0) {
        cairo_surface_destroy(s.base);
        return 1;
    }
    s.layer = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, s.img_w, s.img_h);

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name           = "shotdraw";
    card.mode_tag           = "editor";
    card.anchor             = WL_ANCHOR_CENTER;
    card.no_outside_dismiss = true;
    card.use_crosshair      = true;
    card.bench_mode         = bench;
    card.t_start_ms         = t0;
    card.ud                 = &s;
    card.cb = (WlCardCallbacks){
        .on_before_loop = cb_before_loop,
        .on_draw        = cb_draw,
        .on_motion      = cb_motion,
        .on_click       = cb_click,
        .on_release     = cb_release,
        .on_scroll      = cb_scroll,
        .on_key         = cb_key,
    };

    wl_card_run(&card);

    if (s.export_mode > 0) export_result(&s);

    free_op(&s.cur);
    for (int i = 0; i < s.op_total; i++) free_op(&s.ops[i]);
    if (s.sv_surf) cairo_surface_destroy(s.sv_surf);
    if (s.hue_surf) cairo_surface_destroy(s.hue_surf);
    cairo_surface_destroy(s.layer);
    cairo_surface_destroy(s.base);
    return 0;
}
