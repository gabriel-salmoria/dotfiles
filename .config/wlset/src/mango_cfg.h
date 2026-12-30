#ifndef WLSET_MANGO_CFG_H
#define WLSET_MANGO_CFG_H

#include <stdbool.h>
#include <stddef.h>

#define MAX_KBD_LAYOUTS     8
#define MAX_INPUT_DEVICES   16
#define MAX_XKB_ENTRIES     256

typedef struct {
    char code[24];
    char variant[48];
    char label[96];
} KbdLayoutEntry;

typedef struct {
    char name[96];
    bool is_pointer;
    bool is_trackpad;
    bool is_keyboard;
} InputDeviceInfo;

typedef struct {
    char code[32];
    char desc[96];
} XkbItem;

typedef struct {
    XkbItem layouts[MAX_XKB_ENTRIES];
    int n_layouts;
    XkbItem models[128];
    int n_models;
} XkbCatalog;

typedef struct {
    /* Pointer / Mouse */
    double mouse_accel_speed;      /* -1.0 .. +1.0 */
    int mouse_accel_profile;       /* 0=None, 1=Flat, 2=Adaptive */
    bool mouse_natural_scrolling;
    bool mouse_left_handed;
    bool mouse_middle_emulation;
    int mouse_scroll_method;       /* 0=No scroll, 1=2fg, 2=edge, 3=on_button_down */

    /* Touchpad */
    bool disable_trackpad;
    double trackpad_accel_speed;   /* -1.0 .. +1.0 */
    int trackpad_accel_profile;    /* 0=None, 1=Flat, 2=Adaptive */
    double trackpad_scroll_factor; /* 0.2 .. 3.0 */
    bool trackpad_natural_scrolling;
    bool tap_to_click;
    bool tap_and_drag;
    bool drag_lock;
    bool trackpad_disable_while_typing;
    bool trackpad_left_handed;
    int trackpad_click_method;     /* 0=none, 1=button_areas, 2=clickfinger */
    int trackpad_scroll_method;    /* 0=none, 1=two_finger, 2=edge */

    /* Cursor */
    char cursor_theme[64];
    int cursor_size;               /* 16, 20, 24, 32 */
    bool cursor_hide_on_keypress;
    int cursor_hide_timeout;       /* 0=Off, or seconds */

    /* Keyboard */
    int repeat_rate;               /* 10..80 */
    int repeat_delay;              /* 100..1000 ms */
    bool numlock_on;
    char xkb_model[32];
    KbdLayoutEntry layouts[MAX_KBD_LAYOUTS];
    int n_layouts;
    char opt_grp[48];              /* e.g. grp:menu_toggle */
    char opt_caps[48];             /* e.g. "" or caps:escape */
    char opt_lv3[48];              /* e.g. "" or lv3:ralt_switch */
    char opt_extra[128];           /* any preserved other options */

    /* Display compositor rules */
    bool xwayland_ignore_scale;

    /* Window Manager: Layout, Gaps, Focus & Animations */
    char default_layout[32];       /* dwindle, tile, scroller, grid, monocle, deck, fair */
    bool layout_override;
    int gap_inner;                 /* 0..24 px */
    int gap_outer;                 /* 0..24 px */
    bool smart_gaps;
    int border_px;                 /* 0..4 px */
    bool no_border_when_single;
    bool no_radius_when_single;
    bool sloppy_focus;
    bool warp_cursor;
    bool focus_cross_monitor;
    bool focus_on_activate;
    bool enable_floating_snap;
    bool drag_tile_to_tile;
    bool idle_inhibit_fullscreen;
    bool animations;
    bool layer_animations;
    char anim_type_open[16];       /* zoom | slide */
    char anim_type_close[16];      /* zoom | slide */
    int anim_dur_open;             /* 0..400 ms */
    int anim_dur_close;            /* 0..400 ms */
    int anim_dur_move;             /* 0..400 ms */
    int anim_dur_tag;              /* 0..400 ms */

    /* Theme overrides (synced from style_reg) */
    bool has_theme_override;
    char root_color[16];
    char border_color[16];
    char focus_color[16];
    char urgent_color[16];
    int border_radius;

    /* Live queried state */
    char active_kbd_name[64];
    int active_kbd_idx;
    InputDeviceInfo devices[MAX_INPUT_DEVICES];
    int n_devices;
} MangoCfg;

void xkb_catalog_load(XkbCatalog *cat);
const char *xkb_catalog_lookup_layout(const XkbCatalog *cat, const char *code);

void mango_cfg_defaults(MangoCfg *c);
void mango_cfg_load(MangoCfg *c);
void mango_cfg_query_live(MangoCfg *c, const XkbCatalog *cat);
bool mango_cfg_ensure_source_line(void);
bool mango_cfg_save_and_reload(const MangoCfg *c);
bool mango_cfg_validate_file(const char *path);
bool mango_cfg_switch_layout_index(MangoCfg *c, int target_idx);
void mango_cfg_reset_input_defaults(MangoCfg *c);
void mango_cfg_reset_wm_defaults(MangoCfg *c);

#endif
