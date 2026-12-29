#ifndef WLSPOT_TEXTEDIT_H
#define WLSPOT_TEXTEDIT_H

#include "render.h"
#include "wl_win.h"
#include <stdbool.h>
#include <stddef.h>
#include <xkbcommon/xkbcommon.h>

#define TE_MAX 4096

typedef struct {
    char buf[TE_MAX];
    size_t len;
    size_t cur;
    size_t anchor;
    double scroll_x;
} TextEdit;

void te_set(TextEdit *te, const char *s);
void te_clear(TextEdit *te);
void te_select_all(TextEdit *te);
/* Selects stem before final '.' (for F2 rename); selects all for dirs or dotfiles without ext. */
void te_select_stem(TextEdit *te, bool is_dir);

/* Handles editing keys (arrows, Home/End, Ctrl+Left/Right, Shift select, Backspace/Delete,
 * Ctrl+A/C/X/V, printable UTF-8). Returns true if the event was consumed. */
bool te_handle_key(TextEdit *te, WlWin *win, xkb_keysym_t sym, const char *utf8,
                   bool ctrl, bool shift, bool alt);

/* Draws text box contents (selection highlight, clipped text, caret) inside box (x, y, w, h). */
void te_draw(TextEdit *te, Renderer *r, cairo_t *cr, double x, double y, double w, double h,
             double font_sz, bool masked, bool focused);

#endif
