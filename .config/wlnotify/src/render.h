#ifndef WLNOTIFY_RENDER_H
#define WLNOTIFY_RENDER_H

#include "store.h"
#include <cairo/cairo.h>
#include <stdbool.h>
#include <stdint.h>

#define WLN_TOAST_W   320
#define WLN_TOAST_H   60
#define WLN_STACK_GAP 6
#define WLN_MARGIN_R  10
#define WLN_MARGIN_B  10

typedef struct WlnRender WlnRender;

typedef enum {
    WLN_HIT_NONE = 0,
    WLN_HIT_BODY,
    WLN_HIT_CLOSE,
    WLN_HIT_ACTION,
} WlnHitKind;

typedef struct {
    WlnHitKind kind;
    int vis_idx;
    int action_idx;
} WlnHit;

WlnRender *wln_render_create(void);
void       wln_render_destroy(WlnRender *r);
void       wln_render_reload_theme(WlnRender *r);

int wln_render_stack_height(int nvis);

WlnHit wln_render_hit_test(WlnRender *r, WlnStore *st, double px, double py);

void wln_render_draw(WlnRender *r, cairo_t *cr, WlnStore *st,
                     uint32_t scale_num, WlnHit hover);

#endif
