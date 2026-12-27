#ifndef WLBAR_RENDER_H
#define WLBAR_RENDER_H

#include <cairo/cairo.h>
#include <cairo/cairo-ft.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BAR_TOP_MARGIN   4.0
#define BAR_PILL_H       24.0
#define BAR_TOTAL_H      28.0 /* 4px top margin + 24px pills (exact match to Waybar height=28) */
#define BAR_SIDE_MARGIN  6.0
#define BAR_PILL_GAP     6.0
#define BAR_PILL_RADIUS  8.0
#define BAR_WS_RADIUS    6.0
#define BAR_FONT_SIZE    12.0

#define MAX_WS_ITEMS     32
#define MAX_TRAY_ICONS   24
#define MAX_BAR_HITS     96
#define MAX_MENU_ITEMS   96

typedef struct {
    double r, g, b, a;
} Color;

typedef struct {
    Color bg;
    Color surface;
    Color surface_hover;
    Color border;
    Color border_hover;
    Color fg;
    Color fg_bright;
    Color fg_dim;
    Color muted;
    Color accent;
    Color accent_fg;
    Color warn;
    Color danger;

    double radius;
    double popover_radius;
    double inner_radius;
    double border_width;

    char font_regular[PATH_MAX];
    char font_bold[PATH_MAX];
} Theme;

typedef struct {
    Theme theme;
    FT_Library ft_lib;
    FT_Face ft_reg;
    FT_Face ft_bold;
    cairo_font_face_t *font_reg;
    cairo_font_face_t *font_bold;
} Renderer;

typedef struct {
    int sort_key;
    char id[64];
    char name[32];
    bool active;
    bool urgent;
    bool hidden;
    void *handle; /* ext_workspace_handle_v1* */
} WsSnap;

typedef enum {
    NET_OFF = 0,
    NET_WIFI,
    NET_ETH,
} NetKind;

typedef enum {
    BT_OFF = 0,
    BT_ON,
    BT_CONNECTED,
} BtKind;

typedef enum {
    BAT_DISCHARGING = 0,
    BAT_CHARGING,
    BAT_PLUGGED,
} BatStatus;

typedef enum {
    PROF_SAVER = 0,
    PROF_BALANCED,
    PROF_PERF,
    PROF_GAMEMODE,
} PowerProfile;

typedef struct {
    int tray_idx;
    cairo_surface_t *surface; /* borrowed from TrayMon, NULL -> fallback dot */
    int icon_w;
    int icon_h;
} TrayIconSnap;

typedef struct {
    /* Left: per-output workspaces */
    WsSnap ws[MAX_WS_ITEMS];
    int ws_count;

    /* Center: clock */
    char clock_str[64];

    /* Right: tray */
    TrayIconSnap tray[MAX_TRAY_ICONS];
    int tray_count;

    /* Right: conditional Phone Link (hidden when disconnected) */
    bool phone_connected;
    int phone_battery; /* -1 if unknown */
    bool phone_usb;

    /* Right: conditional status (recording / DND) */
    bool recording;
    bool dnd;

    /* Right: backlight */
    bool has_backlight;
    int backlight_pct;

    /* Right: audio */
    bool audio_ready;
    int audio_pct;
    bool audio_muted;

    /* Right: network */
    NetKind net_kind;
    char net_label[64];

    /* Right: VPN */
    bool vpn_connected;
    char vpn_cc[16];

    /* Right: Bluetooth */
    BtKind bt_kind;
    char bt_alias[64];
    int bt_battery; /* -1 if unknown */

    /* Right: battery + power profile */
    bool has_battery;
    int bat_pct;
    BatStatus bat_status;
    PowerProfile power_profile;
} BarSnap;

typedef enum {
    PILL_NONE = 0,
    PILL_WS_ITEM,
    PILL_CLOCK,
    PILL_TRAY_ITEM,
    PILL_STATUS,
    PILL_PHONE,
    PILL_BACKLIGHT,
    PILL_AUDIO,
    PILL_NETWORK,
    PILL_VPN,
    PILL_BLUETOOTH,
    PILL_BATTERY,
    PILL_POWER,
} PillKind;

typedef struct {
    PillKind kind;
    int sub_idx;       /* workspace idx or tray idx */
    double x, y, w, h; /* hit region in logical bar coordinates */
    double anchor_x;   /* horizontal center of the enclosing pill (for WL_ANCHOR_X) */
} BarHit;

typedef struct {
    BarHit hits[MAX_BAR_HITS];
    int count;
    double tray_x, tray_w;
} BarLayout;

/* DBusMenu popup item snapshot for Void Rose floating menu */
typedef struct {
    int32_t id;
    int depth;
    char label[128];
    bool is_separator;
    bool enabled;
    bool has_submenu;
    int toggle_type;  /* 0=none, 1=checkmark, 2=radio */
    int toggle_state; /* 0=off, 1=on */
} MenuRow;

typedef struct {
    MenuRow rows[MAX_MENU_ITEMS];
    int count;
    int hover_idx;
    double w, h;
    double row_y[MAX_MENU_ITEMS];
    double row_h[MAX_MENU_ITEMS];
} MenuView;

bool render_init(Renderer *r);
void render_reload_theme(Renderer *r);
void render_destroy(Renderer *r);

void utf8_truncate_chars(const char *src, size_t max_chars, char *dst, size_t dst_sz);

/* Draw the complete bar for one output and populate out_layout for exact hit-testing & WL_ANCHOR_X */
void render_bar(const Renderer *r, cairo_t *cr, int logical_w, int logical_h,
                const BarSnap *snap, PillKind hov_kind, int hov_sub,
                BarLayout *out_layout);

/* Hit-test logical (x, y) against the last rendered BarLayout */
bool bar_layout_hit(const BarLayout *lay, double x, double y, BarHit *out_hit);

/* Measure & render a Void Rose DBusMenu popup (Steam / OBS tray right-click menu) */
void render_menu_measure(const Renderer *r, MenuView *mv);
void render_menu_draw(const Renderer *r, cairo_t *cr, const MenuView *mv);
int  render_menu_hit(const MenuView *mv, double x, double y);

#endif
