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
    memset(te, 0, sizeof(*te));
}

void te_select_all(TextEdit *te) {
    te->anchor = 0;
    te->cur = te->len;
}

void te_select_stem(TextEdit *te, bool is_dir) {
    te->anchor = 0;
    if (is_dir || te->len == 0) {
        te->cur = te->len;
        return;
    }
    const char *dot = strrchr(te->buf, '.');
    if (dot && dot > te->buf) {
        /* Keep compound .tar.gz / .tar.zst / .tar.xz together */
        if (dot - te->buf > 4 && strncmp(dot - 4, ".tar.", 5) == 0) {
            dot -= 4;
        }
        te->cur = (size_t)(dot - te->buf);
    } else {
        te->cur = te->len;
    }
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
        if (sym == XKB_KEY_a || sym == XKB_KEY_A) {
            te_select_all(te);
            return true;
        }
        if (sym == XKB_KEY_c || sym == XKB_KEY_C || sym == XKB_KEY_x || sym == XKB_KEY_X) {
            if (te->cur != te->anchor && win) {
                size_t lo = te->cur < te->anchor ? te->cur : te->anchor;
                size_t hi = te->cur > te->anchor ? te->cur : te->anchor;
                char *tmp = strndup(te->buf + lo, hi - lo);
                if (tmp) {
                    wl_win_set_clipboard_text(win, tmp);
                    free(tmp);
                }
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
                te->cur = np;
                te->anchor = np;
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
        if (sym == XKB_KEY_Left) {
            te->cur = word_prev(te->buf, te->cur);
            if (!shift) te->anchor = te->cur;
            return true;
        }
        if (sym == XKB_KEY_Right) {
            te->cur = word_next(te->buf, te->len, te->cur);
            if (!shift) te->anchor = te->cur;
            return true;
        }
        return false;
    }

    switch (sym) {
    case XKB_KEY_Left:
        if (!shift && te->cur != te->anchor) {
            te->cur = te->cur < te->anchor ? te->cur : te->anchor;
        } else {
            te->cur = u8_prev(te->buf, te->cur);
        }
        if (!shift) te->anchor = te->cur;
        return true;
    case XKB_KEY_Right:
        if (!shift && te->cur != te->anchor) {
            te->cur = te->cur > te->anchor ? te->cur : te->anchor;
        } else {
            te->cur = u8_next(te->buf, te->len, te->cur);
        }
        if (!shift) te->anchor = te->cur;
        return true;
    case XKB_KEY_Home:
        te->cur = 0;
        if (!shift) te->anchor = te->cur;
        return true;
    case XKB_KEY_End:
        te->cur = te->len;
        if (!shift) te->anchor = te->cur;
        return true;
    case XKB_KEY_BackSpace:
        if (!te_delete_selection(te) && te->cur > 0) {
            size_t np = u8_prev(te->buf, te->cur);
            memmove(te->buf + np, te->buf + te->cur, te->len - te->cur + 1);
            te->len -= (te->cur - np);
            te->cur = np;
            te->anchor = np;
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
    default:
        break;
    }

    if (utf8 && (unsigned char)utf8[0] >= 0x20 && (unsigned char)utf8[0] != 0x7f) {
        te_insert(te, utf8);
        return true;
    }
    return false;
}

void te_draw(TextEdit *te, Renderer *r, cairo_t *cr, double x, double y, double w, double h,
             double font_sz, bool masked, bool focused) {
    Theme *th = &r->theme;
    const char *disp = te->buf;
    size_t disp_cur = te->cur;
    size_t disp_anc = te->anchor;

    char mbuf[256];
    if (masked) {
        /* Count UTF-8 codepoints for clean bullet masking */
        size_t n_all = 0, n_cur = 0, n_anc = 0;
        for (size_t i = 0; i < te->len; i = u8_next(te->buf, te->len, i)) {
            if (i < te->cur) n_cur++;
            if (i < te->anchor) n_anc++;
            n_all++;
        }
        if (n_all >= sizeof(mbuf)) n_all = sizeof(mbuf) - 1;
        memset(mbuf, '*', n_all);
        mbuf[n_all] = '\0';
        disp = mbuf;
        disp_cur = n_cur < n_all ? n_cur : n_all;
        disp_anc = n_anc < n_all ? n_anc : n_all;
    }

    double inner_w = w - 12.0;
    if (inner_w < 10.0) inner_w = 10.0;
    double cur_x = cr_text_width_n(r, cr, font_sz, false, disp, disp_cur);

    /* Keep caret inside visible horizontal scroll window */
    if (cur_x - te->scroll_x > inner_w - 4.0) te->scroll_x = cur_x - (inner_w - 4.0);
    if (cur_x - te->scroll_x < 0.0) te->scroll_x = cur_x;
    if (te->scroll_x < 0.0) te->scroll_x = 0.0;

    cairo_save(cr);
    cairo_rectangle(cr, floor(x + 4.0), floor(y), ceil(w - 8.0), ceil(h));
    cairo_clip(cr);

    double tx = x + 6.0 - te->scroll_x;
    double cy = y + h * 0.5;

    if (focused && disp_cur != disp_anc) {
        size_t lo = disp_cur < disp_anc ? disp_cur : disp_anc;
        size_t hi = disp_cur > disp_anc ? disp_cur : disp_anc;
        double x1 = tx + cr_text_width_n(r, cr, font_sz, false, disp, lo);
        double x2 = tx + cr_text_width_n(r, cr, font_sz, false, disp, hi);
        cr_fill_rounded(cr, x1, y + 4.0, x2 - x1, h - 8.0, 3.0, (Color){ 0.957, 0.447, 0.714, 0.28 });
    }

    /* Draw full un-truncated string clipped by viewport rectangle */
    cr_draw_text(r, cr, tx, cy, 0.0, font_sz, false, th->fg_bright, ALIGN_LEFT, disp);

    if (focused) {
        cr_vline(cr, tx + cur_x + 1.0, y + 5.0, y + h - 5.0, th->accent);
    }

    cairo_restore(cr);
}
