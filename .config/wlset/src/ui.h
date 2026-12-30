#ifndef WLSET_UI_H
#define WLSET_UI_H

#include "apps_cfg.h"
#include "audio_cfg.h"
#include "displays.h"
#include "eq_ctrl.h"
#include "mango_cfg.h"
#include "net_bt.h"
#include "phone_cfg.h"
#include "render.h"
#include "shortcuts.h"
#include "style_reg.h"
#include "sys_sync.h"
#include "wallpaper.h"
#include "wl_win.h"
#include <stdbool.h>

typedef enum {
    PAGE_OVERVIEW = 0,
    PAGE_DISPLAYS,
    PAGE_WALLPAPER,
    PAGE_APPEARANCE,
    PAGE_WM,
    PAGE_INPUT,
    PAGE_KEYBOARD,
    PAGE_SHORTCUTS,
    PAGE_NETWORK,
    PAGE_BLUETOOTH,
    PAGE_SOUND,
    PAGE_PHONE,
    PAGE_POWER,
    PAGE_NOTIFICATIONS,
    PAGE_APPS,
    PAGE_SYSTEM,
    PAGE_COUNT
} PageId;

typedef struct UiState UiState;

typedef struct {
    Renderer *r;
    SysSync *sys;
    StyleRegistry *style;
    MangoCfg *mango;
    XkbCatalog *xkb;
    DisplayState *disp;
    WallStore *walls;
    ShortcutStore *shortcuts;
    AppsState *apps;
    NetBtState *net_bt;
    AudioCfgState *audio;
    EqCtrl *eq;
    PhoneState *phone;
    WlWin *win; /* NULL in offline --render-audit mode */
    void (*on_confirm_timer)(bool active, void *ud);
    void (*on_pair_timer)(bool active, void *ud);
    void *timer_ud;
} UiDeps;

UiState *ui_create(const UiDeps *deps, PageId initial_page);
void ui_destroy(UiState *ui);

void ui_set_page(UiState *ui, PageId page, int subtab);
PageId ui_current_page(const UiState *ui);
int ui_current_subtab(const UiState *ui);

void ui_on_theme_reloaded(UiState *ui);
void ui_on_kbd_layout(UiState *ui, uint32_t group, const char *name);
void ui_on_outputs_changed(UiState *ui);
void ui_on_confirm_tick(UiState *ui);
void ui_on_phone_tick(UiState *ui);
void ui_on_net_bt_event(UiState *ui);

void ui_draw(UiState *ui, cairo_t *cr, int lw, int lh);
void ui_on_motion(UiState *ui, double x, double y);
void ui_on_leave(UiState *ui);
void ui_on_button(UiState *ui, double x, double y, uint32_t button, bool pressed,
                  bool dblclick, bool ctrl, bool shift, bool alt);
void ui_on_scroll(UiState *ui, double x, double y, double dy);
void ui_on_key(UiState *ui, xkb_keysym_t sym, const char *utf8,
               bool ctrl, bool shift, bool alt);

PageId ui_parse_page_arg(const char *arg);

#endif
