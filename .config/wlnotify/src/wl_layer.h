#ifndef WLNOTIFY_WL_LAYER_H
#define WLNOTIFY_WL_LAYER_H

#include "render.h"
#include "store.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct WlnLayer WlnLayer;

typedef struct {
    void (*on_hover)(void *ud, WlnHit hit);
    void (*on_click)(void *ud, WlnHit hit, uint32_t button);
} WlnLayerCallbacks;

WlnLayer *wln_layer_create(WlnStore *store, WlnRender *render,
                           WlnLayerCallbacks cb, void *ud);
void      wln_layer_destroy(WlnLayer *l);

int  wln_layer_get_fd(WlnLayer *l);
bool wln_layer_prepare_read(WlnLayer *l);
void wln_layer_cancel_read(WlnLayer *l);
void wln_layer_dispatch(WlnLayer *l);
void wln_layer_flush(WlnLayer *l);
bool wln_layer_is_alive(const WlnLayer *l);

/* Sync surface existence/size with store and redraw if visible */
void wln_layer_sync(WlnLayer *l, WlnHit hover);
/* Redraw in place (same size) */
void wln_layer_redraw(WlnLayer *l, WlnHit hover);

#endif
