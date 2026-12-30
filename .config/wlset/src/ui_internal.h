#ifndef WLSET_UI_INTERNAL_H
#define WLSET_UI_INTERNAL_H

#include "ui.h"
#include "textedit.h"

#define TOPBAR_H    42.0
#define SIDEBAR_W   216.0
#define MAX_HITS    512
#define HIST_MAX    32

typedef enum {
    HIT_NONE = 0,
    HIT_BACK,
    HIT_FWD,
    HIT_SEARCH_BOX,
    HIT_SEARCH_CLEAR,
    HIT_SEARCH_RESULT,
    HIT_NAV,
    HIT_SUBTAB,
    HIT_JUMP_PAGE,

    /* Overview & Shared Sliders/Toggles/Opts */
    HIT_SLIDER_BRIGHT,
    HIT_OPT_OV_SCALE,
    HIT_OPT_OV_DIM,
    HIT_OPT_OV_LOCK,
    HIT_OPT_OV_POWER,
    HIT_SW_KEEP_AWAKE,
    HIT_OPT_OV_KBD,
    HIT_OPT_OV_ACCEL,
    HIT_SW_OV_NATSCROLL,
    HIT_SW_OV_TAP,
    HIT_SW_WIFI,
    HIT_SW_VPN,
    HIT_SW_BT,
    HIT_SW_DND,
    HIT_WALL_THUMB,
    HIT_WALL_DEL,
    HIT_WALL_FIT,

    /* Displays */
    HIT_DISP_PRESET,
    HIT_DISP_APPLY,
    HIT_DISP_DISCARD,
    HIT_DISP_KEEP,
    HIT_DISP_REVERT,
    HIT_DISP_MONITOR,
    HIT_DISP_KANSHI,
    HIT_SW_DISP_ENABLED,
    HIT_PICK_DISP_RES,
    HIT_PICK_DISP_HZ,
    HIT_OPT_DISP_SCALE,
    HIT_OPT_DISP_ORIENT,
    HIT_OPT_DISP_VRR,
    HIT_OPT_DISP_XWL,

    /* Appearance */
    HIT_THEME_PRESET,
    HIT_ACCENT_SWATCH,
    HIT_OPT_RADIUS,
    HIT_OPT_BORDER_W,
    HIT_PICK_CURSOR_THEME,
    HIT_OPT_CURSOR_SIZE,
    HIT_PICK_ICON_THEME,
    HIT_PICK_GTK_THEME,
    HIT_SURF_VARIANT,
    HIT_SURF_OPT,
    HIT_SURF_PREVIEW,

    /* Mouse & Touchpad */
    HIT_INPUT_RESET,
    HIT_SLIDER_MOUSE_SPEED,
    HIT_OPT_MOUSE_ACCEL,
    HIT_SW_MOUSE_NATSCROLL,
    HIT_SW_MOUSE_LEFT,
    HIT_SW_MOUSE_MID,
    HIT_PICK_MOUSE_SCROLL,
    HIT_SW_CURSOR_HIDE_KEY,
    HIT_OPT_CURSOR_AUTOHIDE,
    HIT_SW_TP_ENABLE,
    HIT_SLIDER_TP_SPEED,
    HIT_OPT_TP_ACCEL,
    HIT_SLIDER_TP_SCROLL,
    HIT_SW_TP_NATSCROLL,
    HIT_SW_TP_TAP,
    HIT_SW_TP_TAPDRAG,
    HIT_SW_TP_DRAGLOCK,
    HIT_SW_TP_DWT,
    HIT_PICK_TP_CLICK,
    HIT_PICK_TP_SCROLL,

    /* Keyboard */
    HIT_KBD_ADD_OPEN,
    HIT_KBD_ROW,
    HIT_KBD_MOVE_UP,
    HIT_KBD_MOVE_DN,
    HIT_KBD_REMOVE,
    HIT_PICK_KBD_MODEL,
    HIT_PICK_KBD_GRP,
    HIT_PICK_KBD_CAPS,
    HIT_PICK_KBD_LV3,
    HIT_SLIDER_REP_RATE,
    HIT_SLIDER_REP_DELAY,
    HIT_SW_NUMLOCK,
    HIT_KBD_TEST_BOX,

    /* System */
    HIT_SYS_COPY,
    HIT_SW_NTP,
    HIT_PICK_TZ,

    /* Window Manager */
    HIT_WM_RESET,
    HIT_PICK_WM_LAYOUT,
    HIT_SLIDER_WM_GAP_IN,
    HIT_SLIDER_WM_GAP_OUT,
    HIT_SW_WM_SMART_GAPS,
    HIT_OPT_WM_BORDER_PX,
    HIT_SW_WM_NO_BORDER_SINGLE,
    HIT_SW_WM_NO_RADIUS_SINGLE,
    HIT_SW_WM_SLOPPY,
    HIT_SW_WM_WARP,
    HIT_SW_WM_CROSS_MON,
    HIT_SW_WM_SNAP,
    HIT_SW_WM_DRAG_TILE,
    HIT_SW_WM_IDLE_FS,
    HIT_SW_WM_ANIM,
    HIT_SW_WM_LAYER_ANIM,
    HIT_OPT_WM_ANIM_STYLE,
    HIT_OPT_WM_ANIM_SPEED,
    HIT_SLIDER_WM_ANIM_MOVE,
    HIT_SLIDER_WM_ANIM_TAG,

    /* Shortcuts */
    HIT_SC_FILTER_BOX,
    HIT_SC_FILTER_CLEAR,
    HIT_SC_BIND_ROW,
    HIT_PHONE_ADD_OPEN,
    HIT_PHONE_MOVE_UP,
    HIT_PHONE_MOVE_DN,
    HIT_PHONE_REMOVE,
    HIT_MODAL_PHONE_LABEL,
    HIT_MODAL_PHONE_TARGET,
    HIT_MODAL_PHONE_SAVE,

    /* Notifications */
    HIT_NOTIF_TEST,
    HIT_NOTIF_CLEAR,
    HIT_NOTIF_REFRESH,
    HIT_NOTIF_ROW,
    HIT_NOTIF_ITEM_DEL,

    /* Apps & Startup */
    HIT_PICK_DEFAULT_APP,
    HIT_SW_AUTOSTART,
    HIT_SW_USER_UNIT,

    /* Network (Wi-Fi + VPN) */
    HIT_WIFI_SCAN,
    HIT_WIFI_HIDDEN_OPEN,
    HIT_WIFI_DISCONNECT,
    HIT_WIFI_ROW,
    HIT_WIFI_AUTOCONN,
    HIT_WIFI_FORGET,
    HIT_VPN_DISCONNECT,
    HIT_VPN_FASTEST,
    HIT_VPN_AUTOCONN,
    HIT_VPN_ROW,
    HIT_VPN_REMOVE,

    /* Bluetooth */
    HIT_SW_BT_DISCOV,
    HIT_BT_SCAN,
    HIT_BT_ROW,
    HIT_BT_TRUST,
    HIT_BT_UNPAIR,
    HIT_OPT_BT_LHDC,
    HIT_SW_BT_AVRCP,

    /* Sound & Interactive Equalizer */
    HIT_AUDIO_SINK_MUTE,
    HIT_SLIDER_AUDIO_SINK,
    HIT_AUDIO_SINK_ROW,
    HIT_AUDIO_SRC_MUTE,
    HIT_SLIDER_AUDIO_SRC,
    HIT_AUDIO_SRC_ROW,
    HIT_PICK_AUDIO_CARD_PROF,
    HIT_SLIDER_AUDIO_STREAM,
    HIT_PICK_AUDIO_STREAM_ROUTE,
    HIT_AUDIO_SAVED_ROUTE_DEL,
    HIT_SW_EQ_ENABLE,
    HIT_EQ_PROF_ROW,
    HIT_PICK_EQ_ADD_PROF,
    HIT_PICK_EQ_PRESET,
    HIT_EQ_AB,
    HIT_EQ_AUTO_PRE,
    HIT_EQ_FLAT,
    HIT_EQ_UNDO,
    HIT_EQ_PREAMP,
    HIT_EQ_FADER,

    /* Phone Link */
    HIT_PHONE_PAIR,
    HIT_PHONE_DISCONNECT,
    HIT_PHONE_UNPAIR,
    HIT_SW_PHONE_RELAY,
    HIT_SW_PHONE_MIC,
    HIT_SW_PHONE_CAM,
    HIT_OPT_PHONE_RES,
    HIT_OPT_PHONE_FPS,
    HIT_OPT_PHONE_LENS,
    HIT_SW_PHONE_TORCH,

    /* Floating Picker & Modals */
    HIT_PICKER_ITEM,
    HIT_MODAL_BG,
    HIT_MODAL_CLOSE,
    HIT_MODAL_SEARCH,
    HIT_MODAL_XKB_ITEM,
    HIT_MODAL_WIFI_SSID,
    HIT_MODAL_WIFI_PASS,
    HIT_MODAL_WIFI_EYE,
    HIT_MODAL_WIFI_CONNECT,
    HIT_MODAL_BT_PIN,
    HIT_MODAL_BT_ACCEPT,
    HIT_MODAL_BT_REJECT,
} HitKind;

typedef struct {
    HitKind kind;
    double x, y, w, h;
    int a, b;
    WlCursorKind cursor;
} HitBox;

typedef enum {
    PICK_NONE = 0,
    PICK_DISP_RES,
    PICK_DISP_HZ,
    PICK_CURSOR_THEME,
    PICK_ICON_THEME,
    PICK_GTK_THEME,
    PICK_MOUSE_SCROLL,
    PICK_TP_CLICK,
    PICK_TP_SCROLL,
    PICK_KBD_MODEL,
    PICK_KBD_GRP,
    PICK_KBD_CAPS,
    PICK_KBD_LV3,
    PICK_TZ,
    PICK_WM_LAYOUT,
    PICK_DEFAULT_APP,
    PICK_AUDIO_CARD_PROF,
    PICK_AUDIO_STREAM_ROUTE,
    PICK_EQ_PRESET,
    PICK_EQ_ADD_PROF,
} PickerKind;

typedef enum {
    FOCUS_NONE = 0,
    FOCUS_SEARCH,
    FOCUS_KBD_TEST,
    FOCUS_MODAL_XKB,
    FOCUS_SC_FILTER,
    FOCUS_SC_RECORD,
    FOCUS_PHONE_LABEL,
    FOCUS_PHONE_TARGET,
    FOCUS_WIFI_SSID,
    FOCUS_WIFI_PASS,
    FOCUS_BT_PIN,
} FocusField;

typedef struct {
    const char *val;
    const char *label;
} OptPair;

struct UiState {
    UiDeps d;
    int lw, lh;

    PageId page;
    int subtab;
    PageId hist[HIST_MAX];
    int hist_sub[HIST_MAX];
    int hist_pos;
    int hist_len;

    /* Wallpaper */
    double wall_scroll;
    double wall_max_scroll;
    int wall_fit_idx;
    int wall_del_confirm_idx;

    /* Input & identity-based hover (zero stale-index ghosts) */
    double ptr_x, ptr_y;
    bool ptr_inside;
    HitBox hits[MAX_HITS];
    int n_hits;
    HitKind hov_kind;
    int hov_a;
    int hov_b;

    /* Dragging (horizontal sliders, vertical EQ faders, display canvas) */
    HitKind drag_slider;
    int drag_slider_arg;
    double drag_sx, drag_sw;
    double drag_sy, drag_sh;
    int drag_mon_idx;
    double drag_mon_ox, drag_mon_oy;
    int drag_mon_init_px, drag_mon_init_py;
    double canvas_scale;
    double canvas_ox, canvas_oy;

    /* Floating picker overlay */
    PickerKind picker;
    int picker_cat_idx;
    double picker_anchor_rx;
    double picker_anchor_y;
    double picker_scroll;

    /* Modal: Add Keyboard Layout */
    bool modal_add_kbd;
    TextEdit modal_xkb_search;
    double modal_xkb_scroll;

    /* Modal: Native Wi-Fi Password / Hidden Network */
    bool modal_wifi_pass;
    bool modal_wifi_hidden;
    char modal_wifi_ssid[64];
    TextEdit wifi_ssid_te;
    TextEdit wifi_pass_te;

    /* Modal: Native BlueZ Agent1 Pairing */
    BtPairPrompt bt_pair_active;
    TextEdit bt_pin_te;

    /* Shortcuts page state */
    double sc_scroll;
    double sc_max_scroll;
    TextEdit sc_filter_te;
    int sc_record_idx;
    char sc_conflict_msg[128];
    bool modal_add_phone;
    TextEdit phone_label_te;
    TextEdit phone_target_te;
    int phone_del_confirm;

    /* Notifications page state */
    double notif_scroll;
    double notif_max_scroll;
    bool notif_clear_confirm;

    /* Apps & Startup page state */
    double apps_scroll;
    double apps_max_scroll;

    /* Network, Bluetooth, Appearance Style, Phone */
    double net_scroll;
    double net_max_scroll;
    int wifi_forget_confirm;
    int vpn_del_confirm;
    double bt_scroll;
    double bt_max_scroll;
    int bt_unpair_confirm;
    double style_scroll;
    double style_max_scroll;
    bool phone_unpair_confirm;

    /* Text inputs */
    FocusField focus;
    TextEdit search_te;
    TextEdit kbd_test_te;

    /* Two-step destructive confirm for layout removal */
    int kbd_del_confirm;

    /* Quiet inline feedback for copy */
    bool copied_flash;
};

/* Shared constants defined in ui.c */
extern const OptPair WM_LAYOUTS[];
extern const int WM_LAYOUTS_N;
extern const char *const ACCENT_SWATCHES[];
extern const int ACCENT_SWATCHES_N;
extern const OptPair GRP_OPTS[];
extern const int GRP_OPTS_N;
extern const OptPair CAPS_OPTS[];
extern const int CAPS_OPTS_N;
extern const OptPair LV3_OPTS[];
extern const int LV3_OPTS_N;
extern const char *const MOUSE_SCROLL_LABELS[];
extern const char *const TP_CLICK_LABELS[];
extern const char *const TP_SCROLL_LABELS[];
extern const char *const WALL_FITS[];
extern const char *const WALL_FIT_LABELS[];
extern const char *const COMMON_TZS[];
extern const int COMMON_TZS_N;

/* Shared UI draw helpers defined in ui.c */
void hit_add(UiState *ui, HitKind k, double x, double y, double w, double h, int a, int b, WlCursorKind cur);
bool is_hov(const UiState *ui, HitKind k, int a, int b);
const char *lookup_opt_label(const char *val, const OptPair *arr, int n);
void draw_inline_opts(UiState *ui, cairo_t *cr, double right_x, double cy,
                      const char *const *labels, int n, int active, HitKind hk, int arg_b);
void draw_flat_tabs(UiState *ui, cairo_t *cr, double start_x, double cy,
                    const char *const *tabs, int n);
void draw_picker_trigger_arg(UiState *ui, cairo_t *cr, double right_x, double cy,
                             const char *val, HitKind hk, PickerKind pk, int arg_b);
void draw_picker_trigger(UiState *ui, cairo_t *cr, double right_x, double cy,
                         const char *val, HitKind hk, PickerKind pk);
void draw_link(UiState *ui, cairo_t *cr, double right_x, double cy, const char *label,
               HitKind hk, int a, int b);
void draw_swatch_dots(cairo_t *cr, Theme *t, double x, double cy,
                      const char *c0, const char *c1, const char *c2, const char *c3);

/* Page renderers in ui_pages_sys.c */
void draw_page_overview(UiState *ui, cairo_t *cr);
void draw_page_displays(UiState *ui, cairo_t *cr);
void draw_page_wallpaper(UiState *ui, cairo_t *cr);
void draw_page_appearance(UiState *ui, cairo_t *cr);
void draw_page_wm(UiState *ui, cairo_t *cr);
void draw_page_input(UiState *ui, cairo_t *cr);
void draw_page_keyboard(UiState *ui, cairo_t *cr);
void draw_page_shortcuts(UiState *ui, cairo_t *cr);
void draw_page_power(UiState *ui, cairo_t *cr);
void draw_page_notifications(UiState *ui, cairo_t *cr);
void draw_page_apps(UiState *ui, cairo_t *cr);
void draw_page_system(UiState *ui, cairo_t *cr);

/* Page renderers in ui_pages_conn.c */
void draw_page_network(UiState *ui, cairo_t *cr);
void draw_page_bluetooth(UiState *ui, cairo_t *cr);
void draw_page_sound(UiState *ui, cairo_t *cr);
void draw_page_phone(UiState *ui, cairo_t *cr);

#endif
