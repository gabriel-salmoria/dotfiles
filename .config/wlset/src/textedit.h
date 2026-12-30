#ifndef WLSET_TEXTEDIT_H
#define WLSET_TEXTEDIT_H

#include "render.h"
#include "wl_win.h"
#include <stdbool.h>
#include <stddef.h>
#include <xkbcommon/xkbcommon.h>

#define TE_MAX 1024

typedef struct {
    char buf[TE_MAX];
    size_t len;
    size_t cur;
    size_t anchor;
    double scroll_x;
    bool masked;
} TextEdit;

void te_set(TextEdit *te, const char *s);
void te_clear(TextEdit *te);
void te_select_all(TextEdit *te);
bool te_handle_key(TextEdit *te, WlWin *win, xkb_keysym_t sym, const char *utf8,
                   bool ctrl, bool shift, bool alt);
void te_draw(TextEdit *te, Renderer *r, cairo_t *cr, double x, double y, double w, double h,
             double font_sz, bool focused, const char *placeholder, double left_pad);

#endif
