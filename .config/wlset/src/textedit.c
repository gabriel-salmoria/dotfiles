#define _GNU_SOURCE
#include "textedit.h"
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon-keysyms.h>

static size_t u8_prev(const char *s, size_t pos) {
    if (pos == 0) return 0;
    pos--;
    while (pos > 0 && (((unsigned char)s[pos]) & 0xC0) == 0x80) pos--;
    return pos;
}

static size_t u8_next(const char *s, size_t len, size_t pos) {
    if (pos >= len) return len;
    pos++;
    while (pos < len && (((unsigned char)s[pos]) & 0xC0) == 0x80) pos++;
    return pos;
}

static bool is_word_ch(unsigned char c) {
    return isalnum(c) || c == '_' || c >= 0x80;
}

static size_t word_prev(const char *s, size_t pos) {
    while (pos > 0 && !is_word_ch((unsigned char)s[pos - 1])) pos = u8_prev(s, pos);
    while (pos > 0 && is_word_ch((unsigned char)s[pos - 1])) pos = u8_prev(s, pos);
    return pos;
}

static size_t word_next(const char *s, size_t len, size_t pos) {
    while (pos < len && !is_word_ch((unsigned char)s[pos])) pos = u8_next(s, len, pos);
    while (pos < len && is_word_ch((unsigned char)s[pos])) pos = u8_next(s, len, pos);
    return pos;
}

void te_set(TextEdit *te, const char *s) {
    memset(te, 0, sizeof(*te));
    if (!s) return;
    size_t l = strlen(s);
    if (l >= TE_MAX) l = TE_MAX - 1;
    memcpy(te->buf, s, l);
    te->buf[l] = '\0';
    te->len = l;
    te->cur = l;
    te->anchor = l;
}

void te_clear(TextEdit *te) {
    bool masked = te->masked;
    explicit_bzero(te, sizeof(*te));
    te->masked = masked;
}

void te_select_all(TextEdit *te) {
    te->anchor = 0;
    te->cur = te->len;
}

static bool te_delete_selection(TextEdit *te) {
    if (te->cur == te->anchor) return false;
    size_t lo = te->cur < te->anchor ? te->cur : te->anchor;
    size_t hi = te->cur > te->anchor ? te->cur : te->anchor;
    memmove(te->buf + lo, te->buf + hi, te->len - hi + 1);
    te->len -= (hi - lo);
    te->cur = lo;
    te->anchor = lo;
    return true;
}

static void te_insert(TextEdit *te, const char *s) {
    if (!s || !*s) return;
    te_delete_selection(te);
    size_t sl = strlen(s);
    if (te->len + sl >= TE_MAX) sl = TE_MAX - 1 - te->len;
    if (sl == 0) return;
    memmove(te->buf + te->cur + sl, te->buf + te->cur, te->len - te->cur + 1);
    memcpy(te->buf + te->cur, s, sl);
    te->len += sl;
    te->cur += sl;
    te->anchor = te->cur;
}

bool te_handle_key(TextEdit *te, WlWin *win, xkb_keysym_t sym, const char *utf8,
                   bool ctrl, bool shift, bool alt) {
    if (alt) return false;
    if (ctrl) {
        if (sym == XKB_KEY_a || sym == XKB_KEY_A) { te_select_all(te); return true; }
        if (sym == XKB_KEY_c || sym == XKB_KEY_C || sym == XKB_KEY_x || sym == XKB_KEY_X) {
            if (!te->masked && te->cur != te->anchor && win) {
                size_t lo = te->cur < te->anchor ? te->cur : te->anchor;
                size_t hi = te->cur > te->anchor ? te->cur : te->anchor;
                char *tmp = strndup(te->buf + lo, hi - lo);
                if (tmp) { wl_win_set_clipboard_text(win, tmp); free(tmp); }
                if (sym == XKB_KEY_x || sym == XKB_KEY_X) te_delete_selection(te);
            }
            return true;
        }
        if (sym == XKB_KEY_v || sym == XKB_KEY_V) {
            if (win) {
                char *clip = wl_win_get_clipboard_text(win);
                if (clip) {
                    char *nl = strpbrk(clip, "\r\n");
                    if (nl) *nl = '\0';
                    te_insert(te, clip);
                    free(clip);
                }
            }
            return true;
        }
        if (sym == XKB_KEY_BackSpace) {
            if (!te_delete_selection(te) && te->cur > 0) {
                size_t np = word_prev(te->buf, te->cur);
                memmove(te->buf + np, te->buf + te->cur, te->len - te->cur + 1);
                te->len -= (te->cur - np);
                te->cur = np; te->anchor = np;
            }
            return true;
        }
        if (sym == XKB_KEY_Delete) {
            if (!te_delete_selection(te) && te->cur < te->len) {
                size_t np = word_next(te->buf, te->len, te->cur);
                memmove(te->buf + te->cur, te->buf + np, te->len - np + 1);
                te->len -= (np - te->cur);
                te->anchor = te->cur;
            }
            return true;
        }
        if (sym == XKB_KEY_Left)  { te->cur = word_prev(te->buf, te->cur); if (!shift) te->anchor = te->cur; return true; }
        if (sym == XKB_KEY_Right) { te->cur = word_next(te->buf, te->len, te->cur); if (!shift) te->anchor = te->cur; return true; }
        return false;
    }

    switch (sym) {
    case XKB_KEY_Left:
        if (!shift && te->cur != te->anchor) te->cur = te->cur < te->anchor ? te->cur : te->anchor;
        else te->cur = u8_prev(te->buf, te->cur);
        if (!shift) te->anchor = te->cur;
        return true;
    case XKB_KEY_Right:
        if (!shift && te->cur != te->anchor) te->cur = te->cur > te->anchor ? te->cur : te->anchor;
        else te->cur = u8_next(te->buf, te->len, te->cur);
        if (!shift) te->anchor = te->cur;
        return true;
    case XKB_KEY_Home: te->cur = 0; if (!shift) te->anchor = te->cur; return true;
    case XKB_KEY_End:  te->cur = te->len; if (!shift) te->anchor = te->cur; return true;
    case XKB_KEY_BackSpace:
        if (!te_delete_selection(te) && te->cur > 0) {
            size_t np = u8_prev(te->buf, te->cur);
            memmove(te->buf + np, te->buf + te->cur, te->len - te->cur + 1);
            te->len -= (te->cur - np);
            te->cur = np; te->anchor = np;
        }
        return true;
    case XKB_KEY_Delete:
        if (!te_delete_selection(te) && te->cur < te->len) {
            size_t np = u8_next(te->buf, te->len, te->cur);
            memmove(te->buf + te->cur, te->buf + np, te->len - np + 1);
            te->len -= (np - te->cur);
            te->anchor = te->cur;
        }
        return true;
    default: break;
    }
    if (utf8 && (unsigned char)utf8[0] >= 0x20 && (unsigned char)utf8[0] != 0x7f) {
        te_insert(te, utf8);
        return true;
    }
    return false;
}

void te_draw(TextEdit *te, Renderer *r, cairo_t *cr, double x, double y, double w, double h,
             double font_sz, bool focused, const char *placeholder, double left_pad) {
    Theme *th = &r->theme;
    cr_fill_rounded(cr, x, y, w, h, th->inner_radius, th->surface);
    cr_stroke_rounded(cr, x, y, w, h, th->inner_radius, 1.0, focused ? th->border_strong : th->border);

    double lp = left_pad > 0.0 ? left_pad : 10.0;
    double cy = y + h * 0.5;
    if (te->len == 0 && !focused && placeholder && placeholder[0]) {
        cr_draw_text_mid(r, cr, x + lp, cy, w - lp - 10.0, font_sz, false, th->muted, ALIGN_LEFT, placeholder);
        return;
    }

    double inner_w = w - lp - 10.0;
    if (inner_w < 10.0) inner_w = 10.0;

    char disp_buf[TE_MAX * 3];
    const char *disp = te->buf;
    size_t disp_cur = te->cur, disp_lo = te->cur < te->anchor ? te->cur : te->anchor;
    size_t disp_hi = te->cur > te->anchor ? te->cur : te->anchor;
    if (te->masked && te->len > 0) {
        size_t pos = 0, dpos = 0, dcur = 0, dlo = 0, dhi = 0;
        while (pos < te->len && dpos + 4 < sizeof(disp_buf)) {
            if (pos == te->cur) dcur = dpos;
            if (pos == disp_lo) dlo = dpos;
            if (pos == disp_hi) dhi = dpos;
            disp_buf[dpos++] = '\xe2';
            disp_buf[dpos++] = '\x80';
            disp_buf[dpos++] = '\xa2';
            pos = u8_next(te->buf, te->len, pos);
        }
        if (te->cur >= te->len) dcur = dpos;
        if (disp_lo >= te->len) dlo = dpos;
        if (disp_hi >= te->len) dhi = dpos;
        disp_buf[dpos] = '\0';
        disp = disp_buf;
        disp_cur = dcur; disp_lo = dlo; disp_hi = dhi;
    }

    double cur_x = cr_text_width_n(r, cr, font_sz, false, disp, disp_cur);
    if (cur_x - te->scroll_x > inner_w - 4.0) te->scroll_x = cur_x - (inner_w - 4.0);
    if (cur_x - te->scroll_x < 0.0) te->scroll_x = cur_x;
    if (te->scroll_x < 0.0) te->scroll_x = 0.0;

    cairo_save(cr);
    cairo_rectangle(cr, floor(x + lp - 2.0), floor(y + 1.0), ceil(inner_w + 4.0), ceil(h - 2.0));
    cairo_clip(cr);

    double tx = x + lp - te->scroll_x;
    if (te->len == 0 && placeholder && placeholder[0]) {
        cr_draw_text_mid(r, cr, x + lp, cy, inner_w, font_sz, false, th->muted, ALIGN_LEFT, placeholder);
    } else {
        if (focused && te->cur != te->anchor) {
            double x1 = tx + cr_text_width_n(r, cr, font_sz, false, disp, disp_lo);
            double x2 = tx + cr_text_width_n(r, cr, font_sz, false, disp, disp_hi);
            Color sel = th->accent;
            sel.a = 0.28;
            cr_fill_rounded(cr, x1, y + 5.0, x2 - x1, h - 10.0, 3.0, sel);
        }
        cr_draw_text_mid(r, cr, tx, cy, 0.0, font_sz, false, th->fg_bright, ALIGN_LEFT, disp);
    }
    if (focused) cr_vline(cr, tx + cur_x + 1.0, y + 6.0, y + h - 6.0, th->accent);
    cairo_restore(cr);
}
