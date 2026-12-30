#define _GNU_SOURCE
#include "ui_internal.h"
#include <ctype.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon-keysyms.h>

typedef struct {
    const char *title;
    const char *keywords;
    PageId page;
    int subtab;
} SearchEntry;

static const struct {
    PageId id;
    const char *label;
    const char *group;
    VecGlyph glyph;
} NAV_ITEMS[] = {
    { PAGE_OVERVIEW,      "Overview",         NULL,                   GLYPH_OVERVIEW },
    { PAGE_DISPLAYS,      "Displays",         "Display & Appearance", GLYPH_DISPLAY },
    { PAGE_WALLPAPER,     "Wallpaper",        "Display & Appearance", GLYPH_WALLPAPER },
    { PAGE_APPEARANCE,    "Appearance",       "Display & Appearance", GLYPH_APPEARANCE },
    { PAGE_WM,            "Window Manager",   "Display & Appearance", GLYPH_WM },
    { PAGE_INPUT,         "Mouse & Touchpad", "Input",                GLYPH_MOUSE },
    { PAGE_KEYBOARD,      "Keyboard",         "Input",                GLYPH_KEYBOARD },
    { PAGE_SHORTCUTS,     "Shortcuts",        "Input",                GLYPH_SHORTCUTS },
    { PAGE_NETWORK,       "Network",          "Connectivity & Audio", GLYPH_NETWORK },
    { PAGE_BLUETOOTH,     "Bluetooth",        "Connectivity & Audio", GLYPH_BLUETOOTH },
    { PAGE_SOUND,         "Sound",            "Connectivity & Audio", GLYPH_SOUND },
    { PAGE_PHONE,         "Phone Link",       "Connectivity & Audio", GLYPH_PHONE },
    { PAGE_POWER,         "Power & Idle",     "System",               GLYPH_POWER },
    { PAGE_NOTIFICATIONS, "Notifications",    "System",               GLYPH_NOTIFY },
    { PAGE_APPS,          "Apps & Startup",   "System",               GLYPH_APPS },
    { PAGE_SYSTEM,        "System",           "System",               GLYPH_SYSTEM },
};

static const SearchEntry SEARCH_INDEX[] = {
    { "Overview · Quick Settings",        "home quick brightness power wifi vpn bluetooth dnd", PAGE_OVERVIEW, 0 },
    { "Display Resolution & Refresh Rate","monitor screen size hz mode output",                 PAGE_DISPLAYS, 0 },
    { "Display Scale & Arrangement",      "dpi scaling fractional multi monitor extend mirror", PAGE_DISPLAYS, 0 },
    { "Adaptive Sync / VRR",              "freesync gsync variable refresh",                    PAGE_DISPLAYS, 0 },
    { "XWayland Scaling",                 "xwayland blurry games scale",                        PAGE_DISPLAYS, 0 },
    { "Hotplug Profiles (kanshi)",        "hdmi external monitor docking profile",              PAGE_DISPLAYS, 0 },
    { "Wallpaper Gallery",                "background image swaybg wallpick fit",               PAGE_WALLPAPER, 0 },
    { "Theme Presets & Accent Color",     "void rose palette color scheme theme.conf",          PAGE_APPEARANCE, 0 },
    { "Corner Radius & UI Border",        "rounded corners border px style geometry",           PAGE_APPEARANCE, 0 },
    { "Cursor Theme & Size",              "bibata pointer cursor size",                         PAGE_APPEARANCE, 0 },
    { "Icon & GTK Theme",                 "tela icons gtk adw qt",                              PAGE_APPEARANCE, 0 },
    { "Desktop Style · Lock Screen",      "lockwl swiss left center minimal obsidian layout",   PAGE_APPEARANCE, 1 },
    { "Window Manager · Layout & Gaps",   "wm mango tiling dwindle scroller grid gaps border",  PAGE_WM, 0 },
    { "Window Focus & Animations",        "sloppy focus warp cursor snap animations zoom slide",PAGE_WM, 0 },
    { "Pointer Speed & Acceleration",     "mouse sensitivity flat adaptive dpi libinput",       PAGE_INPUT, 0 },
    { "Mouse Natural Scrolling & Handed", "mouse wheel left handed middle emulation",           PAGE_INPUT, 0 },
    { "Touchpad Speed, Tap & Gestures",   "trackpad tap click drag lock disable typing scroll", PAGE_INPUT, 0 },
    { "Cursor Auto-Hide",                 "hide cursor typing timeout",                         PAGE_INPUT, 0 },
    { "Keyboard Layouts (BR / US)",       "xkb abnt2 portuguese english add layout",            PAGE_KEYBOARD, 0 },
    { "Layout Switch Shortcut",           "menu key alt shift super space caps lock",           PAGE_KEYBOARD, 0 },
    { "Keyboard Repeat Rate & Delay",     "typing speed repeat delay numlock test",             PAGE_KEYBOARD, 0 },
    { "Compositor Keybindings",           "shortcuts keybinds hotkeys super bind mango",        PAGE_SHORTCUTS, 0 },
    { "Phone Link Shortcuts",             "wllink android remote shortcuts",                    PAGE_SHORTCUTS, 1 },
    { "Wi-Fi Networks & Link",            "wifi ssid iwd wireless ip signal scan forget hidden",PAGE_NETWORK, 0 },
    { "WireGuard VPN",                    "vpn wireguard tunnel server fastest autoconnect",    PAGE_NETWORK, 1 },
    { "Bluetooth Devices & Pairing",      "bt bluez earbuds headphones pair trust unpair",      PAGE_BLUETOOTH, 0 },
    { "Bluetooth Audio · LHDC v5 & AVRCP","codec lhdc sbc avrcp hardware volume bitrate",       PAGE_BLUETOOTH, 0 },
    { "Sound · Output, Input & Profiles", "audio volume mute speaker mic pipewire card",        PAGE_SOUND, 0 },
    { "Sound · App Routing",              "per app stream sink route pin wireplumber",          PAGE_SOUND, 1 },
    { "Sound · Parametric Equalizer",     "eq equalizer pweq bass treble curve preset preamp",  PAGE_SOUND, 2 },
    { "Phone Link · Camera, Mic & Relay", "wllink android phone camera mic audiorelay pair",    PAGE_PHONE, 0 },
    { "Power Profile, Battery & Idle",    "battery watt epp gamemode swayidle sleep",           PAGE_POWER, 0 },
    { "Notifications & Do Not Disturb",   "dnd alerts toast wlnotify history clear",            PAGE_NOTIFICATIONS, 0 },
    { "Default Applications",             "browser file manager terminal editor image video pdf",PAGE_APPS, 0 },
    { "Autostart & Background Services",  "startup exec_once systemd daemon service",           PAGE_APPS, 1 },
    { "Date, Timezone & NTP",             "clock ntp timezone sao paulo locale",                PAGE_SYSTEM, 0 },
    { "About This System",                "arch linux kernel mangowm cpu ram zram disk copy",   PAGE_SYSTEM, 0 },
};

const OptPair WM_LAYOUTS[] = {
    { "dwindle",  "Dwindle" },
    { "tile",     "Tile" },
    { "scroller", "Scroller" },
    { "grid",     "Grid" },
    { "monocle",  "Monocle" },
    { "deck",     "Deck" },
    { "fair",     "Fair" },
};
const int WM_LAYOUTS_N = (int)(sizeof(WM_LAYOUTS) / sizeof(WM_LAYOUTS[0]));

const char *const ACCENT_SWATCHES[] = {
    "#f472b6", "#93c5fd", "#86efac", "#fbbf24", "#c084fc", "#67e8f9", "#e4e4e7"
};
const int ACCENT_SWATCHES_N = (int)(sizeof(ACCENT_SWATCHES) / sizeof(ACCENT_SWATCHES[0]));

const OptPair GRP_OPTS[] = {
    { "grp:menu_toggle",      "Menu key" },
    { "grp:alt_shift_toggle", "Alt + Shift" },
    { "grp:win_space_toggle", "Super + Space" },
    { "grp:ctrl_shift_toggle","Ctrl + Shift" },
    { "grp:caps_toggle",      "Caps Lock" },
    { "",                     "None" },
};
const int GRP_OPTS_N = (int)(sizeof(GRP_OPTS) / sizeof(GRP_OPTS[0]));

const OptPair CAPS_OPTS[] = {
    { "",                   "Default" },
    { "caps:escape",        "Escape" },
    { "caps:swapescape",    "Swap with Escape" },
    { "caps:ctrl_modifier", "Ctrl" },
    { "caps:none",          "Disabled" },
};
const int CAPS_OPTS_N = (int)(sizeof(CAPS_OPTS) / sizeof(CAPS_OPTS[0]));

const OptPair LV3_OPTS[] = {
    { "",                "Right Alt" },
    { "lv3:ralt_switch", "Right Alt (explicit)" },
    { "lv3:lalt_switch", "Left Alt" },
    { "lv3:menu_switch", "Menu key" },
};
const int LV3_OPTS_N = (int)(sizeof(LV3_OPTS) / sizeof(LV3_OPTS[0]));

const char *const MOUSE_SCROLL_LABELS[] = { "No scroll", "Two-Finger", "Edge", "On Button Down" };
const char *const TP_CLICK_LABELS[]     = { "None", "Button Areas", "Clickfinger" };
const char *const TP_SCROLL_LABELS[]    = { "None", "Two-Finger", "Edge" };
const char *const WALL_FITS[]           = { "fill", "fit", "stretch", "center" };
const char *const WALL_FIT_LABELS[]     = { "Fill", "Fit", "Stretch", "Center" };
const char *const COMMON_TZS[] = {
    "America/Sao_Paulo", "America/New_York", "America/Chicago", "America/Los_Angeles",
    "UTC", "Europe/London", "Europe/Berlin", "Europe/Lisbon", "Asia/Tokyo"
};
const int COMMON_TZS_N = (int)(sizeof(COMMON_TZS) / sizeof(COMMON_TZS[0]));

/* ---------- Shared Hit & Helper Primitives ---------- */

void hit_add(UiState *ui, HitKind k, double x, double y, double w, double h, int a, int b, WlCursorKind cur) {
    if (ui->n_hits >= MAX_HITS) return;
    ui->hits[ui->n_hits++] = (HitBox){ k, x, y, w, h, a, b, cur };
}

bool is_hov(const UiState *ui, HitKind k, int a, int b) {
    return ui->hov_kind == k && ui->hov_a == a && ui->hov_b == b;
}

static int hit_find(const UiState *ui, double x, double y) {
    for (int i = ui->n_hits - 1; i >= 0; i--) {
        const HitBox *hb = &ui->hits[i];
        if (x >= hb->x && x <= hb->x + hb->w && y >= hb->y && y <= hb->y + hb->h) return i;
    }
    return -1;
}

const char *lookup_opt_label(const char *val, const OptPair *arr, int n) {
    for (int i = 0; i < n; i++) {
        if (strcmp(arr[i].val, val) == 0) return arr[i].label;
    }
    return val[0] ? val : "Default";
}

static void clear_all_confirms(UiState *ui) {
    ui->wall_del_confirm_idx = -1;
    ui->kbd_del_confirm = -1;
    ui->phone_del_confirm = -1;
    ui->wifi_forget_confirm = -1;
    ui->vpn_del_confirm = -1;
    ui->bt_unpair_confirm = -1;
    ui->phone_unpair_confirm = false;
    ui->notif_clear_confirm = false;
}

static bool has_any_confirm(const UiState *ui) {
    return ui->wall_del_confirm_idx >= 0 || ui->kbd_del_confirm >= 0 ||
           ui->phone_del_confirm >= 0 || ui->wifi_forget_confirm >= 0 ||
           ui->vpn_del_confirm >= 0 || ui->bt_unpair_confirm >= 0 ||
           ui->phone_unpair_confirm || ui->notif_clear_confirm;
}

static void close_wifi_modal(UiState *ui) {
    ui->modal_wifi_pass = false;
    ui->modal_wifi_hidden = false;
    ui->modal_wifi_ssid[0] = '\0';
    te_clear(&ui->wifi_ssid_te);
    te_clear(&ui->wifi_pass_te); /* runs explicit_bzero */
    if (ui->focus == FOCUS_WIFI_SSID || ui->focus == FOCUS_WIFI_PASS) ui->focus = FOCUS_NONE;
}

static bool any_modal_open(const UiState *ui) {
    return ui->modal_add_kbd || ui->modal_add_phone ||
           ui->modal_wifi_pass || ui->modal_wifi_hidden ||
           ui->bt_pair_active.kind != BT_PAIR_NONE;
}

static void sync_pair_timer(UiState *ui) {
    if (!ui || !ui->d.on_pair_timer) return;
    bool need = (ui->page == PAGE_PHONE && ui->d.phone && ui->d.phone->pairing);
    ui->d.on_pair_timer(need, ui->d.timer_ud);
}

static void sync_bt_pair_prompt(UiState *ui) {
    if (!ui || !ui->d.net_bt) return;
    BtPairPrompt p;
    bool has = bt_get_pair_prompt(ui->d.net_bt, &p);
    if (has) {
        bool was_none = (ui->bt_pair_active.kind == BT_PAIR_NONE);
        ui->bt_pair_active = p;
        if (was_none && p.kind == BT_PAIR_INPUT) {
            te_clear(&ui->bt_pin_te);
            ui->focus = FOCUS_BT_PIN;
        }
    } else if (ui->bt_pair_active.kind != BT_PAIR_NONE) {
        memset(&ui->bt_pair_active, 0, sizeof(ui->bt_pair_active));
        te_clear(&ui->bt_pin_te);
        if (ui->focus == FOCUS_BT_PIN) ui->focus = FOCUS_NONE;
    }
}

static void push_history(UiState *ui, PageId p, int sub) {
    if (ui->hist_pos >= 0 && ui->hist_pos < ui->hist_len &&
        ui->hist[ui->hist_pos] == p && ui->hist_sub[ui->hist_pos] == sub) {
        return;
    }
    if (ui->hist_pos + 1 < HIST_MAX) {
        ui->hist_pos++;
    } else {
        memmove(&ui->hist[0], &ui->hist[1], (HIST_MAX - 1) * sizeof(PageId));
        memmove(&ui->hist_sub[0], &ui->hist_sub[1], (HIST_MAX - 1) * sizeof(int));
    }
    ui->hist[ui->hist_pos] = p;
    ui->hist_sub[ui->hist_pos] = sub;
    ui->hist_len = ui->hist_pos + 1;
}

static void activate_page(UiState *ui, PageId page, int subtab, bool record_hist) {
    if (!ui || page >= PAGE_COUNT) return;
    ui->page = page;
    ui->subtab = subtab;
    ui->picker = PICK_NONE;
    ui->modal_add_kbd = false;
    ui->modal_add_phone = false;
    close_wifi_modal(ui);
    clear_all_confirms(ui);
    ui->sc_record_idx = -1;
    ui->sc_conflict_msg[0] = '\0';
    ui->copied_flash = false;

    if (ui->focus == FOCUS_SEARCH) {
        te_clear(&ui->search_te);
        ui->focus = FOCUS_NONE;
    } else if (ui->focus != FOCUS_BT_PIN) {
        ui->focus = FOCUS_NONE;
    }

    /* Native BlueZ Agent1 thread runs ONLY while on Bluetooth page (zero idle overhead) */
    if (ui->d.net_bt && ui->d.win) {
        bt_agent_set_active(ui->d.net_bt, page == PAGE_BLUETOOTH || ui->bt_pair_active.kind != BT_PAIR_NONE);
    }

    /* Lazy-load heavy pages on first visit & refresh live dynamic data */
    if (page == PAGE_SHORTCUTS) {
        if (ui->d.shortcuts && !ui->d.shortcuts->loaded) shortcuts_load(ui->d.shortcuts);
    } else if (page == PAGE_APPS) {
        if (ui->d.apps && !ui->d.apps->loaded) apps_state_load(ui->d.apps);
    } else if (page == PAGE_NOTIFICATIONS) {
        if (ui->d.sys) sys_sync_refresh_notif_history(ui->d.sys);
    } else if (page == PAGE_NETWORK) {
        if (ui->d.net_bt) {
            if (!ui->d.net_bt->loaded) net_bt_refresh(ui->d.net_bt);
            else if (subtab == 0) net_bt_refresh_wifi(ui->d.net_bt);
            else net_bt_refresh_vpn(ui->d.net_bt);
        }
        if (ui->d.apps) {
            if (!ui->d.apps->loaded) apps_state_load(ui->d.apps);
            else apps_reload_autostart(ui->d.apps);
        }
    } else if (page == PAGE_BLUETOOTH) {
        if (ui->d.net_bt) {
            if (!ui->d.net_bt->loaded) net_bt_refresh(ui->d.net_bt);
            else net_bt_refresh_bt(ui->d.net_bt);
        }
        if (ui->d.audio) audio_cfg_refresh(ui->d.audio);
    } else if (page == PAGE_SOUND) {
        if (subtab == 2) {
            if (ui->d.eq) eq_ctrl_refresh(ui->d.eq);
        } else if (ui->d.audio) {
            audio_cfg_refresh(ui->d.audio);
        }
    } else if (page == PAGE_PHONE) {
        if (ui->d.phone) phone_cfg_refresh(ui->d.phone);
    }

    sync_pair_timer(ui);
    if (record_hist) push_history(ui, page, subtab);
    if (ui->d.win) wl_win_request_redraw(ui->d.win);
}

static void navigate_history(UiState *ui, int delta) {
    int np = ui->hist_pos + delta;
    if (np < 0 || np >= ui->hist_len) return;
    ui->hist_pos = np;
    activate_page(ui, ui->hist[np], ui->hist_sub[np], false);
}

PageId ui_parse_page_arg(const char *arg) {
    if (!arg || !*arg) return PAGE_OVERVIEW;
    if (strcasecmp(arg, "overview") == 0) return PAGE_OVERVIEW;
    if (strcasecmp(arg, "displays") == 0 || strcasecmp(arg, "display") == 0) return PAGE_DISPLAYS;
    if (strcasecmp(arg, "wallpaper") == 0) return PAGE_WALLPAPER;
    if (strcasecmp(arg, "appearance") == 0 || strcasecmp(arg, "theme") == 0 || strcasecmp(arg, "lock") == 0 || strcasecmp(arg, "style") == 0) return PAGE_APPEARANCE;
    if (strcasecmp(arg, "wm") == 0 || strcasecmp(arg, "window") == 0 || strcasecmp(arg, "mango") == 0) return PAGE_WM;
    if (strcasecmp(arg, "input") == 0 || strcasecmp(arg, "mouse") == 0 || strcasecmp(arg, "touchpad") == 0) return PAGE_INPUT;
    if (strcasecmp(arg, "keyboard") == 0 || strcasecmp(arg, "kbd") == 0) return PAGE_KEYBOARD;
    if (strcasecmp(arg, "shortcuts") == 0 || strcasecmp(arg, "binds") == 0 || strcasecmp(arg, "keys") == 0) return PAGE_SHORTCUTS;
    if (strcasecmp(arg, "network") == 0 || strcasecmp(arg, "wifi") == 0 || strcasecmp(arg, "vpn") == 0) return PAGE_NETWORK;
    if (strcasecmp(arg, "bluetooth") == 0 || strcasecmp(arg, "bt") == 0) return PAGE_BLUETOOTH;
    if (strcasecmp(arg, "sound") == 0 || strcasecmp(arg, "audio") == 0 || strcasecmp(arg, "eq") == 0 || strcasecmp(arg, "equalizer") == 0) return PAGE_SOUND;
    if (strcasecmp(arg, "phone") == 0 || strcasecmp(arg, "wllink") == 0) return PAGE_PHONE;
    if (strcasecmp(arg, "power") == 0 || strcasecmp(arg, "battery") == 0 || strcasecmp(arg, "idle") == 0) return PAGE_POWER;
    if (strcasecmp(arg, "notifications") == 0 || strcasecmp(arg, "notify") == 0 || strcasecmp(arg, "dnd") == 0) return PAGE_NOTIFICATIONS;
    if (strcasecmp(arg, "apps") == 0 || strcasecmp(arg, "defaults") == 0 || strcasecmp(arg, "autostart") == 0 || strcasecmp(arg, "startup") == 0) return PAGE_APPS;
    if (strcasecmp(arg, "system") == 0 || strcasecmp(arg, "about") == 0) return PAGE_SYSTEM;
    return PAGE_OVERVIEW;
}

UiState *ui_create(const UiDeps *deps, PageId initial_page) {
    UiState *ui = calloc(1, sizeof(*ui));
    if (!ui) return NULL;
    ui->d = *deps;
    ui->lw = 1180;
    ui->lh = 740;
    ui->page = initial_page;
    ui->hist[0] = initial_page;
    ui->hist_pos = 0;
    ui->hist_len = 1;
    ui->drag_mon_idx = -1;
    ui->sc_record_idx = -1;
    ui->wifi_pass_te.masked = true;
    clear_all_confirms(ui);
    if (initial_page != PAGE_OVERVIEW) activate_page(ui, initial_page, 0, false);
    return ui;
}

void ui_destroy(UiState *ui) {
    if (!ui) return;
    te_clear(&ui->wifi_pass_te);
    te_clear(&ui->bt_pin_te);
    free(ui);
}

void ui_set_page(UiState *ui, PageId page, int subtab) {
    activate_page(ui, page, subtab, true);
}

PageId ui_current_page(const UiState *ui) { return ui ? ui->page : PAGE_OVERVIEW; }
int ui_current_subtab(const UiState *ui) { return ui ? ui->subtab : 0; }

void ui_on_theme_reloaded(UiState *ui) {
    if (!ui) return;
    renderer_reload_theme(ui->d.r);
    style_reg_reload(ui->d.style);
    if (ui->d.win) wl_win_request_redraw(ui->d.win);
}

void ui_on_kbd_layout(UiState *ui, uint32_t group, const char *name) {
    if (!ui || !ui->d.mango) return;
    if ((int)group < ui->d.mango->n_layouts) ui->d.mango->active_kbd_idx = (int)group;
    if (name && *name) snprintf(ui->d.mango->active_kbd_name, sizeof(ui->d.mango->active_kbd_name), "%s", name);
    if (ui->d.win) wl_win_request_redraw(ui->d.win);
}

void ui_on_outputs_changed(UiState *ui) {
    if (!ui || !ui->d.disp) return;
    displays_reload(ui->d.disp);
    if (ui->d.win) wl_win_request_redraw(ui->d.win);
}

void ui_on_confirm_tick(UiState *ui) {
    if (!ui || !ui->d.disp || !ui->d.disp->confirm_pending) return;
    ui->d.disp->confirm_sec_left--;
    if (ui->d.disp->confirm_sec_left <= 0) {
        displays_revert_backup(ui->d.disp);
        if (ui->d.on_confirm_timer) ui->d.on_confirm_timer(false, ui->d.timer_ud);
    }
    if (ui->d.win) wl_win_request_redraw(ui->d.win);
}

void ui_on_phone_tick(UiState *ui) {
    if (!ui || !ui->d.phone) return;
    if (ui->page == PAGE_PHONE) {
        phone_cfg_refresh(ui->d.phone);
        if (ui->d.win) wl_win_request_redraw(ui->d.win);
    }
    sync_pair_timer(ui);
}

void ui_on_net_bt_event(UiState *ui) {
    if (!ui) return;
    sync_bt_pair_prompt(ui);
    if (ui->d.win) wl_win_request_redraw(ui->d.win);
}

/* ---------- Reusable Void Rose Control Draw Helpers ---------- */

void draw_inline_opts(UiState *ui, cairo_t *cr, double right_x, double cy,
                      const char *const *labels, int n, int active, HitKind hk, int arg_b) {
    Theme *t = &ui->d.r->theme;
    double ws[8];
    double total = 0.0, pad_x = 9.0, gap = 4.0, h = 24.0;
    for (int i = 0; i < n && i < 8; i++) {
        ws[i] = cr_text_width(ui->d.r, cr, 11.5, true, labels[i]) + pad_x * 2.0;
        total += ws[i] + (i > 0 ? gap : 0.0);
    }
    double x = right_x - total;
    for (int i = 0; i < n && i < 8; i++) {
        hit_add(ui, hk, x, cy - h * 0.5, ws[i], h, i, arg_b, CURSOR_POINTER);
        bool hov = is_hov(ui, hk, i, arg_b);
        if (i == active) {
            cr_fill_rounded(cr, x, cy - h * 0.5, ws[i], h, t->inner_radius, t->surface_hover);
        } else if (hov) {
            cr_fill_rounded(cr, x, cy - h * 0.5, ws[i], h, t->inner_radius, t->surface);
        }
        cr_draw_text_mid(ui->d.r, cr, x, cy, ws[i], 11.5, i == active,
                         i == active ? t->fg_bright : (hov ? t->fg : t->muted), ALIGN_CENTER, labels[i]);
        x += ws[i] + gap;
    }
}

void draw_flat_tabs(UiState *ui, cairo_t *cr, double start_x, double cy,
                    const char *const *tabs, int n) {
    Theme *t = &ui->d.r->theme;
    double tx = start_x;
    for (int i = 0; i < n; i++) {
        double bw = cr_text_width(ui->d.r, cr, 12.0, true, tabs[i]) + 18.0;
        hit_add(ui, HIT_SUBTAB, tx, cy - 12.5, bw, 25.0, i, 0, CURSOR_POINTER);
        bool hov = is_hov(ui, HIT_SUBTAB, i, 0);
        if (ui->subtab == i) cr_fill_rounded(cr, tx, cy - 12.5, bw, 25.0, t->inner_radius, t->surface_hover);
        else if (hov) cr_fill_rounded(cr, tx, cy - 12.5, bw, 25.0, t->inner_radius, t->surface);
        cr_draw_text_mid(ui->d.r, cr, tx, cy, bw, 12.0, ui->subtab == i,
                         ui->subtab == i ? t->fg_bright : (hov ? t->fg : t->muted), ALIGN_CENTER, tabs[i]);
        tx += bw + 4.0;
    }
}

void draw_picker_trigger_arg(UiState *ui, cairo_t *cr, double right_x, double cy,
                             const char *val, HitKind hk, PickerKind pk, int arg_b) {
    Theme *t = &ui->d.r->theme;
    bool keyed = (pk == PICK_DEFAULT_APP || pk == PICK_AUDIO_CARD_PROF || pk == PICK_AUDIO_STREAM_ROUTE);
    bool open = (ui->picker == pk && (!keyed || ui->picker_cat_idx == arg_b));
    double tw = cr_text_width(ui->d.r, cr, 12.0, false, val);
    double bw = tw + 34.0, bh = 26.0;
    double bx = right_x - bw, by = cy - bh * 0.5;
    hit_add(ui, hk, bx, by, bw, bh, (int)pk, arg_b, CURSOR_POINTER);
    bool hov = is_hov(ui, hk, (int)pk, arg_b);
    if (open) {
        cr_fill_rounded(cr, bx, by, bw, bh, t->inner_radius, t->surface);
        cr_stroke_rounded(cr, bx, by, bw, bh, t->inner_radius, 1.0, t->border_strong);
    } else if (hov) {
        cr_fill_rounded(cr, bx, by, bw, bh, t->inner_radius, t->surface);
    }
    cr_draw_text_mid(ui->d.r, cr, right_x - 22.0, cy, 0, 12.0, false,
                     (open || hov) ? t->fg_bright : t->fg, ALIGN_RIGHT, val);
    cr_draw_glyph(cr, open ? GLYPH_CHEVRON_UP : GLYPH_CHEVRON_DOWN,
                  right_x - 10.0, cy, 8.5,
                  (open || hov) ? t->fg : t->muted);
}

void draw_picker_trigger(UiState *ui, cairo_t *cr, double right_x, double cy,
                         const char *val, HitKind hk, PickerKind pk) {
    draw_picker_trigger_arg(ui, cr, right_x, cy, val, hk, pk, 0);
}

void draw_link(UiState *ui, cairo_t *cr, double right_x, double cy, const char *label,
               HitKind hk, int a, int b) {
    Theme *t = &ui->d.r->theme;
    double tw = cr_text_width(ui->d.r, cr, 11.5, false, label);
    hit_add(ui, hk, right_x - tw - 6.0, cy - 12.0, tw + 12.0, 24.0, a, b, CURSOR_POINTER);
    bool hov = is_hov(ui, hk, a, b);
    cr_draw_text_mid(ui->d.r, cr, right_x, cy, 0, 11.5, false, hov ? t->fg_bright : t->muted, ALIGN_RIGHT, label);
}

void draw_swatch_dots(cairo_t *cr, Theme *t, double x, double cy,
                      const char *c0, const char *c1, const char *c2, const char *c3) {
    const char *cols[4] = { c0, c1, c2, c3 };
    for (int i = 0; i < 4; i++) {
        unsigned int v = (cols[i] && cols[i][0] == '#') ? (unsigned int)strtoul(cols[i] + 1, NULL, 16) : 0x09090b;
        cr_dot(cr, x + i * 16.0, cy, 4.5, cr_hex(v));
        cairo_new_path(cr);
        cairo_arc(cr, x + i * 16.0, cy, 4.5, 0, 2 * M_PI);
        cr_set_color(cr, t->border_strong);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    }
}

/* ---------- Shell (42px Topbar + 216px Sidebar on #09090b) ---------- */

static void draw_shell(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    double W = ui->lw, H = ui->lh;

    cr_set_color(cr, t->bg);
    cairo_paint(cr);

    cr_hline(cr, 0, W, TOPBAR_H - 1.0, t->border);

    bool can_b = (ui->hist_pos > 0);
    bool can_f = (ui->hist_pos + 1 < ui->hist_len);
    hit_add(ui, HIT_BACK, 8.0, 8.0, 26.0, 26.0, 0, 0, can_b ? CURSOR_POINTER : CURSOR_DEFAULT);
    hit_add(ui, HIT_FWD, 34.0, 8.0, 26.0, 26.0, 0, 0, can_f ? CURSOR_POINTER : CURSOR_DEFAULT);
    if (can_b && is_hov(ui, HIT_BACK, 0, 0)) cr_fill_rounded(cr, 8.0, 8.0, 26.0, 26.0, 5.0, t->surface_hover);
    if (can_f && is_hov(ui, HIT_FWD, 0, 0)) cr_fill_rounded(cr, 34.0, 8.0, 26.0, 26.0, 5.0, t->surface_hover);
    cr_draw_glyph(cr, GLYPH_BACK, 21.0, TOPBAR_H * 0.5, 11.0, can_b ? t->fg : t->dim);
    cr_draw_glyph(cr, GLYPH_FORWARD, 47.0, TOPBAR_H * 0.5, 11.0, can_f ? t->fg : t->dim);

    double cx = 72.0;
    const char *grp = NAV_ITEMS[ui->page].group;
    const char *leaf = NAV_ITEMS[ui->page].label;
    if (grp && strcmp(grp, leaf) != 0) {
        cr_draw_text_mid(ui->d.r, cr, cx, TOPBAR_H * 0.5, 0, 12.5, false, t->muted, ALIGN_LEFT, grp);
        cx += cr_text_width(ui->d.r, cr, 12.5, false, grp) + 8.0;
        cr_draw_text_mid(ui->d.r, cr, cx, TOPBAR_H * 0.5, 0, 12.5, false, t->dim, ALIGN_LEFT, "/");
        cx += 14.0;
    }
    cr_draw_text_mid(ui->d.r, cr, cx, TOPBAR_H * 0.5, 0, 12.5, true, t->fg_bright, ALIGN_LEFT, leaf);

    double sw = 236.0, sh = 26.0, sx = W - sw - 14.0, sy = (TOPBAR_H - sh) * 0.5;
    hit_add(ui, HIT_SEARCH_BOX, sx, sy, sw, sh, 0, 0, CURSOR_TEXT);
    te_draw(&ui->search_te, ui->d.r, cr, sx, sy, sw, sh, 11.5, ui->focus == FOCUS_SEARCH, "Search settings...", 28.0);
    cr_draw_glyph(cr, GLYPH_SEARCH, sx + 14.0, TOPBAR_H * 0.5, 11.0,
                  ui->focus == FOCUS_SEARCH ? t->fg : t->muted);
    if (ui->search_te.len > 0) {
        hit_add(ui, HIT_SEARCH_CLEAR, sx + sw - 22.0, sy + 2.0, 20.0, 22.0, 0, 0, CURSOR_POINTER);
        cr_draw_glyph(cr, GLYPH_CLOSE, sx + sw - 12.0, TOPBAR_H * 0.5, 8.5,
                      is_hov(ui, HIT_SEARCH_CLEAR, 0, 0) ? t->fg_bright : t->muted);
    }

    cr_vline(cr, SIDEBAR_W - 1.0, TOPBAR_H, H, t->border);

    double y = TOPBAR_H + 8.0;
    const char *last_g = NULL;
    for (int i = 0; i < (int)(sizeof(NAV_ITEMS) / sizeof(NAV_ITEMS[0])); i++) {
        const char *g = NAV_ITEMS[i].group;
        if (g != last_g && (!g || !last_g || strcmp(g, last_g) != 0)) {
            if (i > 0) {
                y += 5.0;
                cr_hline(cr, 12.0, SIDEBAR_W - 13.0, y, t->border);
                y += 9.0;
            }
            if (g) {
                cr_draw_text_mid(ui->d.r, cr, 18.0, y + 6.0, SIDEBAR_W - 30.0, 10.5, false, t->muted, ALIGN_LEFT, g);
                y += 18.0;
            }
            last_g = g;
        }
        bool act = ((int)ui->page == i);
        double rh = 28.0;
        hit_add(ui, HIT_NAV, 8.0, y, SIDEBAR_W - 17.0, rh, i, 0, CURSOR_POINTER);
        bool hov = is_hov(ui, HIT_NAV, i, 0);
        if (act) cr_fill_rounded(cr, 8.0, y, SIDEBAR_W - 17.0, rh, t->inner_radius, t->surface_hover);
        else if (hov) cr_fill_rounded(cr, 8.0, y, SIDEBAR_W - 17.0, rh, t->inner_radius, t->surface);

        cr_draw_glyph(cr, NAV_ITEMS[i].glyph, 24.0, y + rh * 0.5, 11.5,
                      act ? t->fg_bright : (hov ? t->fg : t->muted));
        cr_draw_text_mid(ui->d.r, cr, 40.0, y + rh * 0.5, SIDEBAR_W - 52.0, 12.0, act,
                         act ? t->fg_bright : (hov ? t->fg_bright : t->fg), ALIGN_LEFT, NAV_ITEMS[i].label);
        y += rh + 2.0;
    }
}

/* ---------- Floating Pickers & Modals (Solid #09090b, Zero Backdrop Dimming) ---------- */

static int build_picker_items(UiState *ui, char labels[][96], int max_n, int *active_out) {
    *active_out = -1;
    MangoCfg *mc = ui->d.mango;
    DisplayState *ds = ui->d.disp;
    StyleRegistry *sr = ui->d.style;
    const SysSnapshot *sn = sys_sync_snap(ui->d.sys);
    int n = 0;

    switch (ui->picker) {
    case PICK_DISP_RES:
        if (ds->n_outputs > 0) {
            const DisplayOut *o = &ds->draft[ds->selected_idx];
            int ws[32], hs[32];
            int cnt = display_unique_resolutions(o, ws, hs, 32);
            int cw = (o->cur_mode_idx >= 0 && o->cur_mode_idx < o->n_modes) ? o->modes[o->cur_mode_idx].width : 0;
            int ch = (o->cur_mode_idx >= 0 && o->cur_mode_idx < o->n_modes) ? o->modes[o->cur_mode_idx].height : 0;
            for (int i = 0; i < cnt && n < max_n; i++) {
                snprintf(labels[n], 96, "%d × %d", ws[i], hs[i]);
                if (ws[i] == cw && hs[i] == ch) *active_out = n;
                n++;
            }
        }
        break;
    case PICK_DISP_HZ:
        if (ds->n_outputs > 0) {
            const DisplayOut *o = &ds->draft[ds->selected_idx];
            int cw = (o->cur_mode_idx >= 0 && o->cur_mode_idx < o->n_modes) ? o->modes[o->cur_mode_idx].width : 0;
            int ch = (o->cur_mode_idx >= 0 && o->cur_mode_idx < o->n_modes) ? o->modes[o->cur_mode_idx].height : 0;
            int idxs[32];
            int cnt = display_refresh_rates_for_res(o, cw, ch, idxs, 32);
            for (int i = 0; i < cnt && n < max_n; i++) {
                snprintf(labels[n], 96, "%.2f Hz", o->modes[idxs[i]].refresh);
                if (idxs[i] == o->cur_mode_idx) *active_out = n;
                n++;
            }
        }
        break;
    case PICK_CURSOR_THEME:
        for (int i = 0; i < sr->n_cursor_themes && n < max_n; i++) {
            snprintf(labels[n], 96, "%s", sr->cursor_themes[i]);
            if (strcmp(sr->cursor_themes[i], sr->cur_cursor_theme) == 0) *active_out = n;
            n++;
        }
        break;
    case PICK_ICON_THEME:
        for (int i = 0; i < sr->n_icon_themes && n < max_n; i++) {
            snprintf(labels[n], 96, "%s", sr->icon_themes[i]);
            if (strcmp(sr->icon_themes[i], sr->cur_icon_theme) == 0) *active_out = n;
            n++;
        }
        break;
    case PICK_GTK_THEME:
        for (int i = 0; i < sr->n_gtk_themes && n < max_n; i++) {
            snprintf(labels[n], 96, "%s", sr->gtk_themes[i]);
            if (strcmp(sr->gtk_themes[i], sr->gtk_theme) == 0) *active_out = n;
            n++;
        }
        break;
    case PICK_MOUSE_SCROLL:
        for (int i = 0; i < 4 && n < max_n; i++) snprintf(labels[n++], 96, "%s", MOUSE_SCROLL_LABELS[i]);
        *active_out = mc->mouse_scroll_method;
        break;
    case PICK_TP_CLICK:
        for (int i = 0; i < 3 && n < max_n; i++) snprintf(labels[n++], 96, "%s", TP_CLICK_LABELS[i]);
        *active_out = mc->trackpad_click_method;
        break;
    case PICK_TP_SCROLL:
        for (int i = 0; i < 3 && n < max_n; i++) snprintf(labels[n++], 96, "%s", TP_SCROLL_LABELS[i]);
        *active_out = mc->trackpad_scroll_method;
        break;
    case PICK_KBD_MODEL: {
        static const char *models[] = { "abnt2", "pc105", "pc104", "pc101", "apple" };
        for (int i = 0; i < 5 && n < max_n; i++) {
            snprintf(labels[n], 96, "%s", models[i]);
            if (strcmp(mc->xkb_model, models[i]) == 0) *active_out = n;
            n++;
        }
        break;
    }
    case PICK_KBD_GRP:
        for (int i = 0; i < GRP_OPTS_N && n < max_n; i++) {
            snprintf(labels[n], 96, "%s", GRP_OPTS[i].label);
            if (strcmp(mc->opt_grp, GRP_OPTS[i].val) == 0) *active_out = n;
            n++;
        }
        break;
    case PICK_KBD_CAPS:
        for (int i = 0; i < CAPS_OPTS_N && n < max_n; i++) {
            snprintf(labels[n], 96, "%s", CAPS_OPTS[i].label);
            if (strcmp(mc->opt_caps, CAPS_OPTS[i].val) == 0) *active_out = n;
            n++;
        }
        break;
    case PICK_KBD_LV3:
        for (int i = 0; i < LV3_OPTS_N && n < max_n; i++) {
            snprintf(labels[n], 96, "%s", LV3_OPTS[i].label);
            if (strcmp(mc->opt_lv3, LV3_OPTS[i].val) == 0) *active_out = n;
            n++;
        }
        break;
    case PICK_TZ:
        for (int i = 0; i < COMMON_TZS_N && n < max_n; i++) {
            snprintf(labels[n], 96, "%s", COMMON_TZS[i]);
            if (strcmp(sn->timezone, COMMON_TZS[i]) == 0) *active_out = n;
            n++;
        }
        break;
    case PICK_WM_LAYOUT:
        for (int i = 0; i < WM_LAYOUTS_N && n < max_n; i++) {
            snprintf(labels[n], 96, "%s", WM_LAYOUTS[i].label);
            if (strcasecmp(mc->default_layout, WM_LAYOUTS[i].val) == 0) *active_out = n;
            n++;
        }
        break;
    case PICK_DEFAULT_APP:
        if (ui->d.apps && ui->picker_cat_idx >= 0 && ui->picker_cat_idx < ui->d.apps->n_cats) {
            const DefaultAppCat *cat = &ui->d.apps->cats[ui->picker_cat_idx];
            for (int i = 0; i < cat->n_cands && n < max_n; i++) {
                snprintf(labels[n], 96, "%s", cat->cands[i].name);
                if (strcmp(cat->cands[i].desktop_id, cat->cur_desktop) == 0) *active_out = n;
                n++;
            }
        }
        break;
    case PICK_AUDIO_CARD_PROF:
        if (ui->d.audio && ui->picker_cat_idx >= 0 && ui->picker_cat_idx < ui->d.audio->n_cards) {
            const AudioCardInfo *c = &ui->d.audio->cards[ui->picker_cat_idx];
            for (int i = 0; i < c->n_profs && n < max_n; i++) {
                snprintf(labels[n], 96, "%s", c->prof_labels[i]);
                if (strcmp(c->prof_names[i], c->active_prof) == 0) *active_out = n;
                n++;
            }
        }
        break;
    case PICK_AUDIO_STREAM_ROUTE:
        if (ui->d.audio && ui->picker_cat_idx >= 0 && ui->picker_cat_idx < ui->d.audio->n_streams) {
            const AudioAppStream *st = &ui->d.audio->streams[ui->picker_cat_idx];
            snprintf(labels[n], 96, "Default");
            if (!st->pinned) *active_out = n;
            n++;
            for (int i = 0; i < ui->d.audio->n_sinks && n < max_n; i++) {
                snprintf(labels[n], 96, "%s", ui->d.audio->sinks[i].label);
                if (st->pinned && ui->d.audio->sinks[i].idx == st->sink_idx) *active_out = n;
                n++;
            }
        }
        break;
    case PICK_EQ_PRESET:
        if (ui->d.eq) {
            int cnt = eq_ctrl_preset_count(ui->d.eq);
            for (int i = 0; i < cnt && n < max_n; i++) {
                snprintf(labels[n++], 96, "%.95s", eq_ctrl_preset_name(ui->d.eq, i));
            }
        }
        break;
    case PICK_EQ_ADD_PROF:
        if (ui->d.eq) {
            int cnt = eq_ctrl_addable_sink_count(ui->d.eq);
            for (int i = 0; i < cnt && n < max_n; i++) {
                snprintf(labels[n++], 96, "%.95s", eq_ctrl_addable_sink_label(ui->d.eq, i));
            }
        }
        break;
    default: break;
    }
    return n;
}

static void draw_picker_overlay(UiState *ui, cairo_t *cr) {
    if (ui->picker == PICK_NONE) return;
    Theme *t = &ui->d.r->theme;
    char labels[128][96];
    int active = -1;
    int n = build_picker_items(ui, labels, 128, &active);
    if (n <= 0) return;

    double max_tw = 156.0;
    for (int i = 0; i < n; i++) {
        double w = cr_text_width(ui->d.r, cr, 12.0, i == active, labels[i]) + 46.0;
        if (w > max_tw) max_tw = w;
    }
    if (max_tw > 296.0) max_tw = 296.0;

    int vis = n > 8 ? 8 : n;
    double rh = 30.0, ph = vis * rh + 12.0;
    double px = ui->picker_anchor_rx - max_tw;
    double py = ui->picker_anchor_y + 18.0;
    if (py + ph > ui->lh - 12.0) py = ui->picker_anchor_y - ph - 18.0;
    if (px < SIDEBAR_W + 8.0) px = SIDEBAR_W + 8.0;

    cr_fill_rounded(cr, px, py, max_tw, ph, 8.0, t->bg);
    cr_stroke_rounded(cr, px, py, max_tw, ph, 8.0, 1.0, t->border_strong);

    double max_sc = fmax(0.0, n * rh - vis * rh);
    if (ui->picker_scroll > max_sc) ui->picker_scroll = max_sc;
    if (ui->picker_scroll < 0.0) ui->picker_scroll = 0.0;

    cairo_save(cr);
    cairo_rectangle(cr, px + 1.0, py + 5.0, max_tw - 2.0, ph - 10.0);
    cairo_clip(cr);
    for (int i = 0; i < n; i++) {
        double iy = py + 6.0 + i * rh - ui->picker_scroll;
        if (iy + rh < py || iy > py + ph) continue;
        hit_add(ui, HIT_PICKER_ITEM, px + 6.0, iy, max_tw - 12.0, rh - 2.0, i, 0, CURSOR_POINTER);
        bool hov = is_hov(ui, HIT_PICKER_ITEM, i, 0);
        if (i == active || hov) {
            cr_fill_rounded(cr, px + 6.0, iy, max_tw - 12.0, rh - 2.0, 5.0,
                            hov ? t->surface_hover : t->surface);
        }
        if (i == active) cr_dot(cr, px + 16.0, iy + (rh - 2.0) * 0.5, 2.5, t->fg_bright);
        cr_draw_text_mid(ui->d.r, cr, px + 28.0, iy + (rh - 2.0) * 0.5, max_tw - 38.0, 12.0, i == active,
                         (i == active || hov) ? t->fg_bright : t->fg, ALIGN_LEFT, labels[i]);
    }
    cairo_restore(cr);
    cr_draw_scrollbar(cr, px + max_tw - 4.0, py + 7.0, ph - 14.0, ui->picker_scroll, max_sc, t->border_strong);
}

static void draw_search_dropdown(UiState *ui, cairo_t *cr) {
    if (ui->focus != FOCUS_SEARCH || ui->search_te.len == 0) return;
    Theme *t = &ui->d.r->theme;
    int matches[16], nm = 0;
    for (int i = 0; i < (int)(sizeof(SEARCH_INDEX) / sizeof(SEARCH_INDEX[0])) && nm < 10; i++) {
        if (strcasestr(SEARCH_INDEX[i].title, ui->search_te.buf) ||
            strcasestr(SEARCH_INDEX[i].keywords, ui->search_te.buf)) {
            matches[nm++] = i;
        }
    }

    double pw = 360.0, rh = 34.0;
    double ph = (nm > 0 ? nm * rh : rh) + 12.0;
    double px = ui->lw - pw - 14.0, py = TOPBAR_H + 6.0;
    cr_fill_rounded(cr, px, py, pw, ph, 8.0, t->bg);
    cr_stroke_rounded(cr, px, py, pw, ph, 8.0, 1.0, t->border_strong);

    if (nm == 0) {
        cr_draw_text_mid(ui->d.r, cr, px + 14.0, py + ph * 0.5, pw - 28.0, 12.0, false, t->muted, ALIGN_LEFT, "No matching settings");
        return;
    }
    for (int k = 0; k < nm; k++) {
        const SearchEntry *se = &SEARCH_INDEX[matches[k]];
        double iy = py + 6.0 + k * rh;
        hit_add(ui, HIT_SEARCH_RESULT, px + 6.0, iy, pw - 12.0, rh - 2.0, matches[k], 0, CURSOR_POINTER);
        bool hov = is_hov(ui, HIT_SEARCH_RESULT, matches[k], 0);
        if (hov) cr_fill_rounded(cr, px + 6.0, iy, pw - 12.0, rh - 2.0, 5.0, t->surface_hover);
        cr_draw_text_mid(ui->d.r, cr, px + 14.0, iy + (rh - 2.0) * 0.5, pw - 120.0, 12.0, false,
                         hov ? t->fg_bright : t->fg, ALIGN_LEFT, se->title);
        cr_draw_text_mid(ui->d.r, cr, px + pw - 14.0, iy + (rh - 2.0) * 0.5, 0, 10.5, false,
                         t->muted, ALIGN_RIGHT, NAV_ITEMS[se->page].label);
    }
}

static void draw_modal_add_kbd(UiState *ui, cairo_t *cr) {
    if (!ui->modal_add_kbd) return;
    Theme *t = &ui->d.r->theme;
    double mw = 420.0, mh = 430.0;
    double mx = floor((ui->lw - mw) * 0.5), my = floor((ui->lh - mh) * 0.5);
    hit_add(ui, HIT_MODAL_BG, mx, my, mw, mh, 0, 0, CURSOR_DEFAULT);
    cr_fill_rounded(cr, mx, my, mw, mh, t->popover_radius, t->bg);
    cr_stroke_rounded(cr, mx, my, mw, mh, t->popover_radius, 1.0, t->border_strong);

    cr_draw_text_mid(ui->d.r, cr, mx + 18.0, my + 24.0, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Add Keyboard Layout");
    hit_add(ui, HIT_MODAL_CLOSE, mx + mw - 36.0, my + 11.0, 26.0, 26.0, 0, 0, CURSOR_POINTER);
    cr_draw_glyph(cr, GLYPH_CLOSE, mx + mw - 23.0, my + 24.0, 10.0,
                  is_hov(ui, HIT_MODAL_CLOSE, 0, 0) ? t->fg_bright : t->muted);
    cr_hline(cr, mx + 1.0, mx + mw - 1.0, my + 46.0, t->border);

    double sx = mx + 16.0, sy = my + 56.0, sw = mw - 32.0;
    hit_add(ui, HIT_MODAL_SEARCH, sx, sy, sw, 30.0, 0, 0, CURSOR_TEXT);
    te_draw(&ui->modal_xkb_search, ui->d.r, cr, sx, sy, sw, 30.0, 12.0,
            ui->focus == FOCUS_MODAL_XKB, "Filter layouts (e.g. br, us, de, jp)...", 12.0);

    double list_y = sy + 40.0, list_h = mh - (list_y - my) - 12.0;
    int idxs[MAX_XKB_ENTRIES], nm = 0;
    for (int i = 0; i < ui->d.xkb->n_layouts; i++) {
        const XkbItem *it = &ui->d.xkb->layouts[i];
        if (ui->modal_xkb_search.len == 0 ||
            strcasestr(it->code, ui->modal_xkb_search.buf) ||
            strcasestr(it->desc, ui->modal_xkb_search.buf)) {
            idxs[nm++] = i;
        }
    }
    double rh = 32.0;
    double max_sc = fmax(0.0, nm * rh - list_h);
    if (ui->modal_xkb_scroll > max_sc) ui->modal_xkb_scroll = max_sc;
    if (ui->modal_xkb_scroll < 0.0) ui->modal_xkb_scroll = 0.0;

    cairo_save(cr);
    cairo_rectangle(cr, mx + 8.0, list_y, mw - 16.0, list_h);
    cairo_clip(cr);
    for (int k = 0; k < nm; k++) {
        double iy = list_y + k * rh - ui->modal_xkb_scroll;
        if (iy + rh < list_y || iy > list_y + list_h) continue;
        const XkbItem *it = &ui->d.xkb->layouts[idxs[k]];
        hit_add(ui, HIT_MODAL_XKB_ITEM, mx + 12.0, iy, mw - 24.0, rh - 2.0, idxs[k], 0, CURSOR_POINTER);
        bool hov = is_hov(ui, HIT_MODAL_XKB_ITEM, idxs[k], 0);
        if (hov) cr_fill_rounded(cr, mx + 12.0, iy, mw - 24.0, rh - 2.0, 5.0, t->surface_hover);
        cr_draw_text_mid(ui->d.r, cr, mx + 20.0, iy + (rh - 2.0) * 0.5, mw - 90.0, 12.0, false,
                         hov ? t->fg_bright : t->fg, ALIGN_LEFT, it->desc);
        cr_draw_text_mid(ui->d.r, cr, mx + mw - 20.0, iy + (rh - 2.0) * 0.5, 0, 11.5, false,
                         t->muted, ALIGN_RIGHT, it->code);
    }
    cairo_restore(cr);
    cr_draw_scrollbar(cr, mx + mw - 6.0, list_y + 4.0, list_h - 8.0, ui->modal_xkb_scroll, max_sc, t->border_strong);
}

static void draw_modal_add_phone(UiState *ui, cairo_t *cr) {
    if (!ui->modal_add_phone) return;
    Theme *t = &ui->d.r->theme;
    double mw = 420.0, mh = 248.0;
    double mx = floor((ui->lw - mw) * 0.5), my = floor((ui->lh - mh) * 0.5);
    hit_add(ui, HIT_MODAL_BG, mx, my, mw, mh, 0, 0, CURSOR_DEFAULT);
    cr_fill_rounded(cr, mx, my, mw, mh, t->popover_radius, t->bg);
    cr_stroke_rounded(cr, mx, my, mw, mh, t->popover_radius, 1.0, t->border_strong);

    cr_draw_text_mid(ui->d.r, cr, mx + 18.0, my + 24.0, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Add Phone Shortcut");
    hit_add(ui, HIT_MODAL_CLOSE, mx + mw - 36.0, my + 11.0, 26.0, 26.0, 0, 0, CURSOR_POINTER);
    cr_draw_glyph(cr, GLYPH_CLOSE, mx + mw - 23.0, my + 24.0, 10.0,
                  is_hov(ui, HIT_MODAL_CLOSE, 0, 0) ? t->fg_bright : t->muted);
    cr_hline(cr, mx + 1.0, mx + mw - 1.0, my + 46.0, t->border);

    double fx = mx + 18.0, fw = mw - 36.0;
    cr_draw_text_mid(ui->d.r, cr, fx, my + 66.0, 0, 11.5, false, t->muted_hi, ALIGN_LEFT, "Label");
    hit_add(ui, HIT_MODAL_PHONE_LABEL, fx, my + 78.0, fw, 32.0, 0, 0, CURSOR_TEXT);
    te_draw(&ui->phone_label_te, ui->d.r, cr, fx, my + 78.0, fw, 32.0, 12.0,
            ui->focus == FOCUS_PHONE_LABEL, "e.g. Lock, Mute, Terminal", 10.0);

    cr_draw_text_mid(ui->d.r, cr, fx, my + 130.0, 0, 11.5, false, t->muted_hi, ALIGN_LEFT, "Key Combo or mmsg Action");
    hit_add(ui, HIT_MODAL_PHONE_TARGET, fx, my + 142.0, fw, 32.0, 0, 0, CURSOR_TEXT);
    te_draw(&ui->phone_target_te, ui->d.r, cr, fx, my + 142.0, fw, 32.0, 12.0,
            ui->focus == FOCUS_PHONE_TARGET, "e.g. SUPER+l or mmsg:viewtoright", 10.0);

    bool ready = (ui->phone_label_te.len > 0 && ui->phone_target_te.len > 0);
    double by = my + mh - 46.0;
    draw_link(ui, cr, mx + mw - 102.0, by + 13.0, "Cancel", HIT_MODAL_CLOSE, 0, 0);
    double sw = 74.0, sx = mx + mw - 18.0 - sw;
    hit_add(ui, HIT_MODAL_PHONE_SAVE, sx, by, sw, 26.0, 0, 0, ready ? CURSOR_POINTER : CURSOR_DEFAULT);
    bool hs = ready && is_hov(ui, HIT_MODAL_PHONE_SAVE, 0, 0);
    cr_fill_rounded(cr, sx, by, sw, 26.0, t->inner_radius,
                    ready ? (hs ? t->fg_bright : t->surface_hover) : t->surface);
    cr_stroke_rounded(cr, sx, by, sw, 26.0, t->inner_radius, 1.0,
                      ready ? t->border_strong : t->border);
    cr_draw_text_mid(ui->d.r, cr, sx, by + 13.0, sw, 12.0, ready,
                     ready ? (hs ? t->bg : t->fg_bright) : t->dim, ALIGN_CENTER, "Add");
}

static void draw_modal_wifi(UiState *ui, cairo_t *cr) {
    if (!ui->modal_wifi_pass && !ui->modal_wifi_hidden) return;
    Theme *t = &ui->d.r->theme;
    bool hid = ui->modal_wifi_hidden;
    double mw = 416.0, mh = hid ? 248.0 : 186.0;
    double mx = floor((ui->lw - mw) * 0.5), my = floor((ui->lh - mh) * 0.5);
    hit_add(ui, HIT_MODAL_BG, mx, my, mw, mh, 0, 0, CURSOR_DEFAULT);
    cr_fill_rounded(cr, mx, my, mw, mh, t->popover_radius, t->bg);
    cr_stroke_rounded(cr, mx, my, mw, mh, t->popover_radius, 1.0, t->border_strong);

    char title[96];
    if (hid) snprintf(title, sizeof(title), "Join Hidden Network");
    else snprintf(title, sizeof(title), "Connect to %.48s", ui->modal_wifi_ssid);
    cr_draw_text_mid(ui->d.r, cr, mx + 18.0, my + 24.0, mw - 64.0, 13.0, true, t->fg_bright, ALIGN_LEFT, title);
    hit_add(ui, HIT_MODAL_CLOSE, mx + mw - 36.0, my + 11.0, 26.0, 26.0, 0, 0, CURSOR_POINTER);
    cr_draw_glyph(cr, GLYPH_CLOSE, mx + mw - 23.0, my + 24.0, 10.0,
                  is_hov(ui, HIT_MODAL_CLOSE, 0, 0) ? t->fg_bright : t->muted);
    cr_hline(cr, mx + 1.0, mx + mw - 1.0, my + 46.0, t->border);

    double fx = mx + 18.0, fw = mw - 36.0;
    double fy = my + 66.0;
    if (hid) {
        cr_draw_text_mid(ui->d.r, cr, fx, fy, 0, 11.5, false, t->muted_hi, ALIGN_LEFT, "Network Name (SSID)");
        hit_add(ui, HIT_MODAL_WIFI_SSID, fx, fy + 12.0, fw, 32.0, 0, 0, CURSOR_TEXT);
        te_draw(&ui->wifi_ssid_te, ui->d.r, cr, fx, fy + 12.0, fw, 32.0, 12.0,
                ui->focus == FOCUS_WIFI_SSID, "SSID", 10.0);
        fy += 64.0;
    }

    cr_draw_text_mid(ui->d.r, cr, fx, fy, 0, 11.5, false, t->muted_hi, ALIGN_LEFT,
                     hid ? "Passphrase (optional)" : "Passphrase");
    hit_add(ui, HIT_MODAL_WIFI_PASS, fx, fy + 12.0, fw - 30.0, 32.0, 0, 0, CURSOR_TEXT);
    te_draw(&ui->wifi_pass_te, ui->d.r, cr, fx, fy + 12.0, fw, 32.0, 12.0,
            ui->focus == FOCUS_WIFI_PASS, "Enter passphrase...", 10.0);
    hit_add(ui, HIT_MODAL_WIFI_EYE, fx + fw - 30.0, fy + 14.0, 28.0, 28.0, 0, 0, CURSOR_POINTER);
    cr_draw_glyph(cr, ui->wifi_pass_te.masked ? GLYPH_EYE : GLYPH_EYE_OFF,
                  fx + fw - 16.0, fy + 28.0, 12.0,
                  is_hov(ui, HIT_MODAL_WIFI_EYE, 0, 0) ? t->fg_bright : t->muted);

    bool ready = hid ? (ui->wifi_ssid_te.len > 0) : (ui->wifi_pass_te.len > 0);
    double by = my + mh - 46.0;
    draw_link(ui, cr, mx + mw - 110.0, by + 13.0, "Cancel", HIT_MODAL_CLOSE, 0, 0);
    double cw = 82.0, cx = mx + mw - 18.0 - cw;
    hit_add(ui, HIT_MODAL_WIFI_CONNECT, cx, by, cw, 26.0, 0, 0, ready ? CURSOR_POINTER : CURSOR_DEFAULT);
    bool hc = ready && is_hov(ui, HIT_MODAL_WIFI_CONNECT, 0, 0);
    cr_fill_rounded(cr, cx, by, cw, 26.0, t->inner_radius,
                    ready ? (hc ? t->fg_bright : t->surface_hover) : t->surface);
    cr_stroke_rounded(cr, cx, by, cw, 26.0, t->inner_radius, 1.0,
                      ready ? t->border_strong : t->border);
    cr_draw_text_mid(ui->d.r, cr, cx, by + 13.0, cw, 12.0, ready,
                     ready ? (hc ? t->bg : t->fg_bright) : t->dim, ALIGN_CENTER, "Connect");
}

static void draw_modal_bt_pair(UiState *ui, cairo_t *cr) {
    if (ui->bt_pair_active.kind == BT_PAIR_NONE) return;
    Theme *t = &ui->d.r->theme;
    const BtPairPrompt *p = &ui->bt_pair_active;
    double mw = 396.0, mh = 206.0;
    double mx = floor((ui->lw - mw) * 0.5), my = floor((ui->lh - mh) * 0.5);
    hit_add(ui, HIT_MODAL_BG, mx, my, mw, mh, 0, 0, CURSOR_DEFAULT);
    cr_fill_rounded(cr, mx, my, mw, mh, t->popover_radius, t->bg);
    cr_stroke_rounded(cr, mx, my, mw, mh, t->popover_radius, 1.0, t->border_strong);

    cr_draw_text_mid(ui->d.r, cr, mx + 18.0, my + 24.0, mw - 64.0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Bluetooth Pairing");
    hit_add(ui, HIT_MODAL_BT_REJECT, mx + mw - 36.0, my + 11.0, 26.0, 26.0, 0, 0, CURSOR_POINTER);
    cr_draw_glyph(cr, GLYPH_CLOSE, mx + mw - 23.0, my + 24.0, 10.0,
                  is_hov(ui, HIT_MODAL_BT_REJECT, 0, 0) ? t->fg_bright : t->muted);
    cr_hline(cr, mx + 1.0, mx + mw - 1.0, my + 46.0, t->border);

    double fx = mx + 18.0, fw = mw - 36.0;
    cr_draw_text_mid(ui->d.r, cr, fx, my + 68.0, fw, 12.0, true, t->fg, ALIGN_LEFT,
                     p->dev_name[0] ? p->dev_name : "Bluetooth Device");

    double by = my + mh - 46.0;
    if (p->kind == BT_PAIR_CONFIRM || p->kind == BT_PAIR_DISPLAY) {
        cr_draw_text_mid(ui->d.r, cr, mx, my + 106.0, mw, 24.0, true, t->fg_bright, ALIGN_CENTER, p->code);
        cr_draw_text_mid(ui->d.r, cr, mx, my + 136.0, mw, 11.0, false, t->muted, ALIGN_CENTER,
                         p->kind == BT_PAIR_CONFIRM ? "Match passkey on device" : "Type passkey on device");
        if (p->kind == BT_PAIR_CONFIRM) {
            draw_link(ui, cr, mx + mw - 102.0, by + 13.0, "Reject", HIT_MODAL_BT_REJECT, 1, 0);
            double pw = 74.0, px = mx + mw - 18.0 - pw;
            hit_add(ui, HIT_MODAL_BT_ACCEPT, px, by, pw, 26.0, 0, 0, CURSOR_POINTER);
            bool ha = is_hov(ui, HIT_MODAL_BT_ACCEPT, 0, 0);
            cr_fill_rounded(cr, px, by, pw, 26.0, t->inner_radius, ha ? t->fg_bright : t->surface_hover);
            cr_stroke_rounded(cr, px, by, pw, 26.0, t->inner_radius, 1.0, t->border_strong);
            cr_draw_text_mid(ui->d.r, cr, px, by + 13.0, pw, 12.0, true, ha ? t->bg : t->fg_bright, ALIGN_CENTER, "Pair");
        } else {
            draw_link(ui, cr, mx + mw - 18.0, by + 13.0, "Cancel", HIT_MODAL_BT_REJECT, 1, 0);
        }
    } else if (p->kind == BT_PAIR_INPUT) {
        cr_draw_text_mid(ui->d.r, cr, fx, my + 90.0, 0, 11.5, false, t->muted_hi, ALIGN_LEFT, "PIN / Passkey");
        hit_add(ui, HIT_MODAL_BT_PIN, fx, my + 102.0, fw, 32.0, 0, 0, CURSOR_TEXT);
        te_draw(&ui->bt_pin_te, ui->d.r, cr, fx, my + 102.0, fw, 32.0, 12.0,
                ui->focus == FOCUS_BT_PIN, "Enter PIN...", 10.0);

        bool ready = (ui->bt_pin_te.len > 0);
        draw_link(ui, cr, mx + mw - 102.0, by + 13.0, "Cancel", HIT_MODAL_BT_REJECT, 1, 0);
        double pw = 74.0, px = mx + mw - 18.0 - pw;
        hit_add(ui, HIT_MODAL_BT_ACCEPT, px, by, pw, 26.0, 0, 0, ready ? CURSOR_POINTER : CURSOR_DEFAULT);
        bool ha = ready && is_hov(ui, HIT_MODAL_BT_ACCEPT, 0, 0);
        cr_fill_rounded(cr, px, by, pw, 26.0, t->inner_radius,
                        ready ? (ha ? t->fg_bright : t->surface_hover) : t->surface);
        cr_stroke_rounded(cr, px, by, pw, 26.0, t->inner_radius, 1.0,
                          ready ? t->border_strong : t->border);
        cr_draw_text_mid(ui->d.r, cr, px, by + 13.0, pw, 12.0, ready,
                         ready ? (ha ? t->bg : t->fg_bright) : t->dim, ALIGN_CENTER, "Pair");
    }
}

void ui_draw(UiState *ui, cairo_t *cr, int lw, int lh) {
    ui->lw = lw;
    ui->lh = lh;
    ui->n_hits = 0;
    sync_bt_pair_prompt(ui);

    draw_shell(ui, cr);
    switch (ui->page) {
    case PAGE_OVERVIEW:      draw_page_overview(ui, cr); break;
    case PAGE_DISPLAYS:      draw_page_displays(ui, cr); break;
    case PAGE_WALLPAPER:     draw_page_wallpaper(ui, cr); break;
    case PAGE_APPEARANCE:    draw_page_appearance(ui, cr); break;
    case PAGE_WM:            draw_page_wm(ui, cr); break;
    case PAGE_INPUT:         draw_page_input(ui, cr); break;
    case PAGE_KEYBOARD:      draw_page_keyboard(ui, cr); break;
    case PAGE_SHORTCUTS:     draw_page_shortcuts(ui, cr); break;
    case PAGE_NETWORK:       draw_page_network(ui, cr); break;
    case PAGE_BLUETOOTH:     draw_page_bluetooth(ui, cr); break;
    case PAGE_SOUND:         draw_page_sound(ui, cr); break;
    case PAGE_PHONE:         draw_page_phone(ui, cr); break;
    case PAGE_POWER:         draw_page_power(ui, cr); break;
    case PAGE_NOTIFICATIONS: draw_page_notifications(ui, cr); break;
    case PAGE_APPS:          draw_page_apps(ui, cr); break;
    case PAGE_SYSTEM:        draw_page_system(ui, cr); break;
    default: break;
    }

    draw_picker_overlay(ui, cr);
    draw_search_dropdown(ui, cr);
    draw_modal_add_kbd(ui, cr);
    draw_modal_add_phone(ui, cr);
    draw_modal_wifi(ui, cr);
    draw_modal_bt_pair(ui, cr);

    if (ui->ptr_inside) {
        int nh = hit_find(ui, ui->ptr_x, ui->ptr_y);
        if (nh >= 0) {
            ui->hov_kind = ui->hits[nh].kind;
            ui->hov_a = ui->hits[nh].a;
            ui->hov_b = ui->hits[nh].b;
        } else {
            ui->hov_kind = HIT_NONE;
            ui->hov_a = 0;
            ui->hov_b = 0;
        }
        if (ui->d.win) {
            WlCursorKind cur = (nh >= 0) ? ui->hits[nh].cursor : CURSOR_DEFAULT;
            if (ui->drag_mon_idx >= 0) cur = CURSOR_GRABBING;
            wl_win_set_cursor(ui->d.win, cur);
        }
    }
}

/* ---------- Slider / EQ Fader Dragging & Pickers ---------- */

static void apply_slider_drag(UiState *ui, double x, double y, bool commit) {
    if (ui->drag_slider == HIT_EQ_FADER || ui->drag_slider == HIT_EQ_PREAMP) {
        if (!ui->d.eq) return;
        double tv = (ui->drag_sh > 1.0) ? (1.0 - (y - ui->drag_sy) / ui->drag_sh) : 0.5;
        if (tv < 0.0) tv = 0.0;
        if (tv > 1.0) tv = 1.0;
        if (ui->drag_slider == HIT_EQ_PREAMP) {
            float db = (float)(-18.0 + tv * 36.0);
            if (fabsf(db) < 0.35f) db = 0.0f;
            eq_ctrl_set_preamp(ui->d.eq, db, commit);
        } else {
            float db = (float)(-15.0 + tv * 30.0);
            if (fabsf(db) < 0.35f) db = 0.0f;
            eq_ctrl_set_band_gain(ui->d.eq, ui->drag_slider_arg, db, commit);
        }
        return;
    }

    double t = (ui->drag_sw > 1.0) ? (x - ui->drag_sx) / ui->drag_sw : 0.0;
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;

    MangoCfg *mc = ui->d.mango;
    switch (ui->drag_slider) {
    case HIT_SLIDER_BRIGHT: {
        int pct = (int)lround(1.0 + t * 99.0);
        sys_sync_set_brightness(ui->d.sys, pct);
        break;
    }
    case HIT_SLIDER_MOUSE_SPEED: {
        double v = round((-1.0 + t * 2.0) * 20.0) / 20.0;
        if (fabs(v) < 0.04) v = 0.0;
        mc->mouse_accel_speed = v;
        if (commit) mango_cfg_save_and_reload(mc);
        break;
    }
    case HIT_SLIDER_TP_SPEED: {
        double v = round((-1.0 + t * 2.0) * 20.0) / 20.0;
        if (fabs(v) < 0.04) v = 0.0;
        mc->trackpad_accel_speed = v;
        if (commit) mango_cfg_save_and_reload(mc);
        break;
    }
    case HIT_SLIDER_TP_SCROLL: {
        double v = round((0.2 + t * 2.8) * 10.0) / 10.0;
        mc->trackpad_scroll_factor = v;
        if (commit) mango_cfg_save_and_reload(mc);
        break;
    }
    case HIT_SLIDER_REP_RATE: {
        mc->repeat_rate = (int)lround(10.0 + t * 70.0);
        if (commit) mango_cfg_save_and_reload(mc);
        break;
    }
    case HIT_SLIDER_REP_DELAY: {
        mc->repeat_delay = (int)(lround((100.0 + t * 900.0) / 10.0) * 10.0);
        if (commit) mango_cfg_save_and_reload(mc);
        break;
    }
    case HIT_SLIDER_WM_GAP_IN: {
        mc->gap_inner = (int)lround(t * 24.0);
        if (commit) mango_cfg_save_and_reload(mc);
        break;
    }
    case HIT_SLIDER_WM_GAP_OUT: {
        mc->gap_outer = (int)lround(t * 24.0);
        if (commit) mango_cfg_save_and_reload(mc);
        break;
    }
    case HIT_SLIDER_WM_ANIM_MOVE: {
        mc->anim_dur_move = (int)(lround((t * 300.0) / 10.0) * 10.0);
        if (commit) mango_cfg_save_and_reload(mc);
        break;
    }
    case HIT_SLIDER_WM_ANIM_TAG: {
        mc->anim_dur_tag = (int)(lround((t * 350.0) / 10.0) * 10.0);
        if (commit) mango_cfg_save_and_reload(mc);
        break;
    }
    case HIT_SLIDER_AUDIO_SINK: {
        int pct = (int)(lround(t * 30.0) * 5);
        audio_set_sink_vol(ui->d.audio, pct);
        break;
    }
    case HIT_SLIDER_AUDIO_SRC: {
        int pct = (int)(lround(t * 20.0) * 5);
        audio_set_src_vol(ui->d.audio, pct);
        break;
    }
    case HIT_SLIDER_AUDIO_STREAM: {
        int pct = (int)(lround(t * 30.0) * 5);
        audio_set_stream_vol(ui->d.audio, ui->drag_slider_arg, pct);
        break;
    }
    default: break;
    }
}

static void apply_picker_selection(UiState *ui, int idx) {
    MangoCfg *mc = ui->d.mango;
    DisplayState *ds = ui->d.disp;
    StyleRegistry *sr = ui->d.style;

    switch (ui->picker) {
    case PICK_DISP_RES:
        if (ds->n_outputs > 0) {
            DisplayOut *o = &ds->draft[ds->selected_idx];
            int ws[32], hs[32];
            int cnt = display_unique_resolutions(o, ws, hs, 32);
            if (idx >= 0 && idx < cnt) {
                int best = -1;
                double best_hz = -1.0;
                for (int i = 0; i < o->n_modes; i++) {
                    if (o->modes[i].width == ws[idx] && o->modes[i].height == hs[idx] &&
                        o->modes[i].refresh > best_hz) {
                        best_hz = o->modes[i].refresh;
                        best = i;
                    }
                }
                if (best >= 0) { o->cur_mode_idx = best; ds->dirty = true; }
            }
        }
        break;
    case PICK_DISP_HZ:
        if (ds->n_outputs > 0) {
            DisplayOut *o = &ds->draft[ds->selected_idx];
            int cw = o->modes[o->cur_mode_idx].width, ch = o->modes[o->cur_mode_idx].height;
            int idxs[32];
            int cnt = display_refresh_rates_for_res(o, cw, ch, idxs, 32);
            if (idx >= 0 && idx < cnt) { o->cur_mode_idx = idxs[idx]; ds->dirty = true; }
        }
        break;
    case PICK_CURSOR_THEME:
        if (idx >= 0 && idx < sr->n_cursor_themes) {
            style_reg_set_cursor(sr, sr->cursor_themes[idx], sr->cur_cursor_size);
            snprintf(mc->cursor_theme, sizeof(mc->cursor_theme), "%s", sr->cur_cursor_theme);
        }
        break;
    case PICK_ICON_THEME:
        if (idx >= 0 && idx < sr->n_icon_themes) style_reg_set_icon_theme(sr, sr->icon_themes[idx]);
        break;
    case PICK_GTK_THEME:
        if (idx >= 0 && idx < sr->n_gtk_themes) style_reg_set_gtk_theme(sr, sr->gtk_themes[idx]);
        break;
    case PICK_MOUSE_SCROLL:
        mc->mouse_scroll_method = idx;
        mango_cfg_save_and_reload(mc);
        break;
    case PICK_TP_CLICK:
        mc->trackpad_click_method = idx;
        mango_cfg_save_and_reload(mc);
        break;
    case PICK_TP_SCROLL:
        mc->trackpad_scroll_method = idx;
        mango_cfg_save_and_reload(mc);
        break;
    case PICK_KBD_MODEL: {
        static const char *models[] = { "abnt2", "pc105", "pc104", "pc101", "apple" };
        if (idx >= 0 && idx < 5) {
            snprintf(mc->xkb_model, sizeof(mc->xkb_model), "%s", models[idx]);
            mango_cfg_save_and_reload(mc);
        }
        break;
    }
    case PICK_KBD_GRP:
        if (idx >= 0 && idx < GRP_OPTS_N) {
            snprintf(mc->opt_grp, sizeof(mc->opt_grp), "%s", GRP_OPTS[idx].val);
            mango_cfg_save_and_reload(mc);
        }
        break;
    case PICK_KBD_CAPS:
        if (idx >= 0 && idx < CAPS_OPTS_N) {
            snprintf(mc->opt_caps, sizeof(mc->opt_caps), "%s", CAPS_OPTS[idx].val);
            mango_cfg_save_and_reload(mc);
        }
        break;
    case PICK_KBD_LV3:
        if (idx >= 0 && idx < LV3_OPTS_N) {
            snprintf(mc->opt_lv3, sizeof(mc->opt_lv3), "%s", LV3_OPTS[idx].val);
            mango_cfg_save_and_reload(mc);
        }
        break;
    case PICK_TZ:
        if (idx >= 0 && idx < COMMON_TZS_N) sys_sync_set_timezone(ui->d.sys, COMMON_TZS[idx]);
        break;
    case PICK_WM_LAYOUT:
        if (idx >= 0 && idx < WM_LAYOUTS_N) {
            snprintf(mc->default_layout, sizeof(mc->default_layout), "%s", WM_LAYOUTS[idx].val);
            mc->layout_override = true;
            mango_cfg_save_and_reload(mc);
        }
        break;
    case PICK_DEFAULT_APP:
        if (ui->d.apps) apps_set_default(ui->d.apps, ui->picker_cat_idx, idx);
        break;
    case PICK_AUDIO_CARD_PROF:
        if (ui->d.audio) audio_set_card_profile(ui->d.audio, ui->picker_cat_idx, idx);
        break;
    case PICK_AUDIO_STREAM_ROUTE:
        if (ui->d.audio) audio_set_stream_route(ui->d.audio, ui->picker_cat_idx, idx - 1);
        break;
    case PICK_EQ_PRESET:
        if (ui->d.eq) eq_ctrl_apply_preset(ui->d.eq, idx);
        break;
    case PICK_EQ_ADD_PROF:
        if (ui->d.eq) eq_ctrl_add_profile_for_sink(ui->d.eq, idx);
        break;
    default: break;
    }
    ui->picker = PICK_NONE;
}

static void submit_wifi_modal(UiState *ui) {
    if (!ui->d.net_bt) return;
    if (ui->modal_wifi_hidden) {
        if (ui->wifi_ssid_te.len == 0) return;
        const char *pass = ui->wifi_pass_te.len > 0 ? ui->wifi_pass_te.buf : NULL;
        net_wifi_connect_ssid(ui->d.net_bt, ui->wifi_ssid_te.buf, pass, true);
        close_wifi_modal(ui);
    } else if (ui->modal_wifi_pass) {
        if (ui->wifi_pass_te.len == 0 || !ui->modal_wifi_ssid[0]) return;
        net_wifi_connect_ssid(ui->d.net_bt, ui->modal_wifi_ssid, ui->wifi_pass_te.buf, false);
        close_wifi_modal(ui);
    }
}

void ui_on_motion(UiState *ui, double x, double y) {
    ui->ptr_x = x;
    ui->ptr_y = y;
    ui->ptr_inside = true;

    if (ui->drag_slider != HIT_NONE) {
        apply_slider_drag(ui, x, y, false);
        if (ui->d.win) wl_win_request_redraw(ui->d.win);
        return;
    }
    if (ui->drag_mon_idx >= 0 && ui->drag_mon_idx < ui->d.disp->n_outputs && ui->canvas_scale > 0.01) {
        double dx = (x - ui->drag_mon_ox) / ui->canvas_scale;
        double dy = (y - ui->drag_mon_oy) / ui->canvas_scale;
        DisplayOut *o = &ui->d.disp->draft[ui->drag_mon_idx];
        o->pos_x = ui->drag_mon_init_px + (int)lround(dx);
        o->pos_y = ui->drag_mon_init_py + (int)lround(dy);
        displays_snap_output(ui->d.disp->draft, ui->d.disp->n_outputs, ui->drag_mon_idx);
        ui->d.disp->dirty = true;
        if (ui->d.win) wl_win_request_redraw(ui->d.win);
        return;
    }

    int nh = hit_find(ui, x, y);
    HitKind nk = (nh >= 0) ? ui->hits[nh].kind : HIT_NONE;
    int na = (nh >= 0) ? ui->hits[nh].a : 0;
    int nb = (nh >= 0) ? ui->hits[nh].b : 0;
    if (nk != ui->hov_kind || na != ui->hov_a || nb != ui->hov_b) {
        ui->hov_kind = nk;
        ui->hov_a = na;
        ui->hov_b = nb;
        if (ui->d.win) {
            wl_win_set_cursor(ui->d.win, nh >= 0 ? ui->hits[nh].cursor : CURSOR_DEFAULT);
            wl_win_request_redraw(ui->d.win);
        }
    }
}

void ui_on_leave(UiState *ui) {
    ui->ptr_inside = false;
    if (ui->hov_kind != HIT_NONE) {
        ui->hov_kind = HIT_NONE;
        ui->hov_a = 0;
        ui->hov_b = 0;
        if (ui->d.win) wl_win_request_redraw(ui->d.win);
    }
}

void ui_on_button(UiState *ui, double x, double y, uint32_t button, bool pressed,
                  bool dblclick, bool ctrl, bool shift, bool alt) {
    (void)ctrl; (void)shift; (void)alt;
    if (button == BTN_RIGHT) {
        if (!pressed) return;
        int hi = hit_find(ui, x, y);
        if (hi >= 0 && ui->d.audio) {
            HitBox hb = ui->hits[hi];
            if (hb.kind == HIT_AUDIO_SINK_ROW) {
                audio_pin_default_sink(ui->d.audio, hb.a);
                if (ui->d.win) wl_win_request_redraw(ui->d.win);
            } else if (hb.kind == HIT_AUDIO_SRC_ROW) {
                audio_pin_default_src(ui->d.audio, hb.a);
                if (ui->d.win) wl_win_request_redraw(ui->d.win);
            }
        }
        return;
    }
    if (button != BTN_LEFT) return;

    if (!pressed) {
        if (ui->drag_slider != HIT_NONE) {
            HitKind was = ui->drag_slider;
            apply_slider_drag(ui, x, y, true);
            ui->drag_slider = HIT_NONE;
            if ((was == HIT_EQ_FADER || was == HIT_EQ_PREAMP) && ui->d.eq) {
                eq_ctrl_end_drag(ui->d.eq);
            }
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
        }
        if (ui->drag_mon_idx >= 0) {
            displays_normalize_origin(ui->d.disp->draft, ui->d.disp->n_outputs);
            ui->drag_mon_idx = -1;
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
        }
        return;
    }

    int hi = hit_find(ui, x, y);
    if (hi < 0) {
        ui->picker = PICK_NONE;
        ui->modal_add_kbd = false;
        ui->modal_add_phone = false;
        close_wifi_modal(ui);
        if (ui->bt_pair_active.kind == BT_PAIR_NONE) ui->focus = FOCUS_NONE;
        clear_all_confirms(ui);
        ui->sc_record_idx = -1;
        if (ui->d.win) wl_win_request_redraw(ui->d.win);
        return;
    }

    HitBox hb = ui->hits[hi];
    if (hb.kind != HIT_WALL_DEL) ui->wall_del_confirm_idx = -1;
    if (hb.kind != HIT_KBD_REMOVE) ui->kbd_del_confirm = -1;
    if (hb.kind != HIT_PHONE_REMOVE) ui->phone_del_confirm = -1;
    if (hb.kind != HIT_WIFI_FORGET) ui->wifi_forget_confirm = -1;
    if (hb.kind != HIT_VPN_REMOVE) ui->vpn_del_confirm = -1;
    if (hb.kind != HIT_BT_UNPAIR) ui->bt_unpair_confirm = -1;
    if (hb.kind != HIT_PHONE_UNPAIR) ui->phone_unpair_confirm = false;
    if (hb.kind != HIT_NOTIF_CLEAR) ui->notif_clear_confirm = false;
    if (hb.kind != HIT_SC_BIND_ROW) {
        ui->sc_record_idx = -1;
        if (ui->focus == FOCUS_SC_RECORD) ui->focus = FOCUS_NONE;
    }
    if (hb.kind != HIT_PICKER_ITEM && hb.kind != HIT_PICK_DISP_RES && hb.kind != HIT_PICK_DISP_HZ &&
        hb.kind != HIT_PICK_CURSOR_THEME && hb.kind != HIT_PICK_ICON_THEME && hb.kind != HIT_PICK_GTK_THEME &&
        hb.kind != HIT_PICK_MOUSE_SCROLL && hb.kind != HIT_PICK_TP_CLICK && hb.kind != HIT_PICK_TP_SCROLL &&
        hb.kind != HIT_PICK_KBD_MODEL && hb.kind != HIT_PICK_KBD_GRP && hb.kind != HIT_PICK_KBD_CAPS &&
        hb.kind != HIT_PICK_KBD_LV3 && hb.kind != HIT_PICK_TZ &&
        hb.kind != HIT_PICK_WM_LAYOUT && hb.kind != HIT_PICK_DEFAULT_APP &&
        hb.kind != HIT_PICK_AUDIO_CARD_PROF && hb.kind != HIT_PICK_AUDIO_STREAM_ROUTE &&
        hb.kind != HIT_PICK_EQ_PRESET && hb.kind != HIT_PICK_EQ_ADD_PROF) {
        ui->picker = PICK_NONE;
    }

    MangoCfg *mc = ui->d.mango;
    DisplayState *ds = ui->d.disp;
    StyleRegistry *sr = ui->d.style;
    const SysSnapshot *sn = sys_sync_snap(ui->d.sys);

    switch (hb.kind) {
    case HIT_BACK:
        navigate_history(ui, -1);
        return;
    case HIT_FWD:
        navigate_history(ui, 1);
        return;
    case HIT_SEARCH_BOX:
        ui->focus = FOCUS_SEARCH;
        break;
    case HIT_SEARCH_CLEAR:
        te_clear(&ui->search_te);
        ui->focus = FOCUS_NONE;
        break;
    case HIT_SEARCH_RESULT: {
        const SearchEntry *se = &SEARCH_INDEX[hb.a];
        ui_set_page(ui, se->page, se->subtab);
        return;
    }
    case HIT_NAV:
        ui_set_page(ui, (PageId)hb.a, 0);
        return;
    case HIT_SUBTAB:
        activate_page(ui, ui->page, hb.a, true);
        return;
    case HIT_JUMP_PAGE:
        ui_set_page(ui, (PageId)hb.a, hb.b);
        return;

    /* Horizontal Sliders */
    case HIT_SLIDER_BRIGHT:
    case HIT_SLIDER_MOUSE_SPEED:
    case HIT_SLIDER_TP_SPEED:
    case HIT_SLIDER_TP_SCROLL:
    case HIT_SLIDER_REP_RATE:
    case HIT_SLIDER_REP_DELAY:
    case HIT_SLIDER_WM_GAP_IN:
    case HIT_SLIDER_WM_GAP_OUT:
    case HIT_SLIDER_WM_ANIM_MOVE:
    case HIT_SLIDER_WM_ANIM_TAG:
    case HIT_SLIDER_AUDIO_SINK:
    case HIT_SLIDER_AUDIO_SRC:
    case HIT_SLIDER_AUDIO_STREAM:
        ui->drag_slider = hb.kind;
        ui->drag_slider_arg = hb.a;
        ui->drag_sx = hb.x + 6.0;
        ui->drag_sw = hb.w - 12.0;
        apply_slider_drag(ui, x, y, false);
        break;

    /* Vertical EQ Faders (drag + double-click reset to 0 dB) */
    case HIT_EQ_FADER:
    case HIT_EQ_PREAMP:
        if (ui->d.eq) {
            eq_ctrl_begin_drag(ui->d.eq);
            if (dblclick) {
                if (hb.kind == HIT_EQ_PREAMP) eq_ctrl_set_preamp(ui->d.eq, 0.0f, true);
                else eq_ctrl_set_band_gain(ui->d.eq, hb.a, 0.0f, true);
                eq_ctrl_end_drag(ui->d.eq);
            } else {
                ui->drag_slider = hb.kind;
                ui->drag_slider_arg = hb.a;
                ui->drag_sy = hb.y + 8.0;
                ui->drag_sh = hb.h - 16.0;
                apply_slider_drag(ui, x, y, false);
            }
        }
        break;

    /* Overview Quick Controls */
    case HIT_OPT_OV_SCALE: {
        const double v[] = { 1.0, 1.25, 1.5 };
        if (hb.a >= 0 && hb.a < 3) displays_set_primary_scale_now(ds, v[hb.a]);
        break;
    }
    case HIT_OPT_OV_DIM:
        sys_sync_set_idle_presets(ui->d.sys, hb.a, sn->lock_preset);
        break;
    case HIT_OPT_OV_LOCK:
        sys_sync_set_idle_presets(ui->d.sys, sn->dim_preset, hb.a);
        break;
    case HIT_OPT_OV_POWER:
        sys_sync_set_power_profile(ui->d.sys, (PowerProfSel)hb.a);
        break;
    case HIT_SW_KEEP_AWAKE:
        sys_sync_set_keep_awake(ui->d.sys, !sn->keep_awake);
        break;
    case HIT_OPT_OV_KBD:
        mango_cfg_switch_layout_index(mc, hb.a);
        break;
    case HIT_OPT_OV_ACCEL:
        mc->mouse_accel_profile = (hb.a == 0) ? 1 : 2;
        mango_cfg_save_and_reload(mc);
        break;
    case HIT_SW_OV_NATSCROLL:
        mc->trackpad_natural_scrolling = !mc->trackpad_natural_scrolling;
        mango_cfg_save_and_reload(mc);
        break;
    case HIT_SW_OV_TAP:
        mc->tap_to_click = !mc->tap_to_click;
        mango_cfg_save_and_reload(mc);
        break;
    case HIT_SW_WIFI:
        sys_sync_set_wifi_powered(ui->d.sys, !sn->wifi_powered);
        if (ui->d.net_bt) {
            ui->d.net_bt->wifi_powered = sn->wifi_powered;
            if (!sn->wifi_powered) ui->d.net_bt->wifi_connected = false;
        }
        break;
    case HIT_SW_VPN:
        sys_sync_toggle_vpn(ui->d.sys);
        if (ui->d.net_bt) ui->d.net_bt->vpn_connected = sn->vpn_connected;
        break;
    case HIT_SW_BT:
        sys_sync_set_bt_powered(ui->d.sys, !sn->bt_powered);
        if (ui->d.net_bt) ui->d.net_bt->bt_powered = sn->bt_powered;
        break;
    case HIT_SW_DND:
        sys_sync_set_dnd(ui->d.sys, !sn->dnd);
        break;

    /* Wallpaper */
    case HIT_WALL_THUMB:
        wall_store_apply(ui->d.walls, hb.a, WALL_FITS[ui->wall_fit_idx]);
        break;
    case HIT_WALL_DEL:
        if (ui->wall_del_confirm_idx == hb.a) {
            wall_store_delete(ui->d.walls, hb.a);
            ui->wall_del_confirm_idx = -1;
        } else {
            ui->wall_del_confirm_idx = hb.a;
        }
        break;
    case HIT_WALL_FIT:
        ui->wall_fit_idx = hb.a;
        if (wall_store_active_idx(ui->d.walls) >= 0) {
            wall_store_apply(ui->d.walls, wall_store_active_idx(ui->d.walls), WALL_FITS[ui->wall_fit_idx]);
        }
        break;

    /* Displays */
    case HIT_DISP_PRESET:
        if (hb.a == 0) displays_preset_extend(ds);
        else if (hb.a == 1) displays_preset_mirror(ds);
        else if (hb.a == 2) displays_preset_external_only(ds);
        else if (hb.a == 3) displays_preset_laptop_only(ds);
        break;
    case HIT_DISP_APPLY:
        if (ds->dirty && displays_apply_draft(ds)) {
            if (ui->d.on_confirm_timer) ui->d.on_confirm_timer(true, ui->d.timer_ud);
        }
        break;
    case HIT_DISP_DISCARD:
        displays_discard_draft(ds);
        break;
    case HIT_DISP_KEEP:
        displays_confirm_keep(ds);
        if (ui->d.on_confirm_timer) ui->d.on_confirm_timer(false, ui->d.timer_ud);
        break;
    case HIT_DISP_REVERT:
        displays_revert_backup(ds);
        if (ui->d.on_confirm_timer) ui->d.on_confirm_timer(false, ui->d.timer_ud);
        break;
    case HIT_DISP_MONITOR:
        ds->selected_idx = hb.a;
        ui->drag_mon_idx = hb.a;
        ui->drag_mon_ox = x;
        ui->drag_mon_oy = y;
        ui->drag_mon_init_px = ds->draft[hb.a].pos_x;
        ui->drag_mon_init_py = ds->draft[hb.a].pos_y;
        break;
    case HIT_DISP_KANSHI:
        displays_switch_kanshi_profile(ds, hb.a);
        break;
    case HIT_SW_DISP_ENABLED:
        if (ds->n_outputs > 0) {
            int enabled_cnt = 0;
            for (int i = 0; i < ds->n_outputs; i++) if (ds->draft[i].enabled) enabled_cnt++;
            DisplayOut *o = &ds->draft[ds->selected_idx];
            if (!o->enabled || enabled_cnt > 1) {
                o->enabled = !o->enabled;
                ds->dirty = true;
            }
        }
        break;
    case HIT_OPT_DISP_SCALE: {
        const double sc_v[] = { 1.0, 1.25, 1.5, 1.75, 2.0 };
        if (ds->n_outputs > 0 && hb.a >= 0 && hb.a < 5) {
            ds->draft[ds->selected_idx].scale = sc_v[hb.a];
            ds->dirty = true;
        }
        break;
    }
    case HIT_OPT_DISP_ORIENT:
        if (ds->n_outputs > 0 && hb.a >= 0 && hb.a < 4) {
            ds->draft[ds->selected_idx].transform = hb.a;
            ds->dirty = true;
        }
        break;
    case HIT_OPT_DISP_VRR:
        if (ds->n_outputs > 0) {
            ds->draft[ds->selected_idx].adaptive_sync = (hb.a == 1);
            ds->dirty = true;
        }
        break;
    case HIT_OPT_DISP_XWL:
        mc->xwayland_ignore_scale = (hb.a == 0);
        mango_cfg_save_and_reload(mc);
        break;

    /* Appearance */
    case HIT_THEME_PRESET:
        if (style_reg_apply_preset(sr, hb.a)) {
            renderer_reload_theme(ui->d.r);
            mango_cfg_load(mc);
            mango_cfg_query_live(mc, ui->d.xkb);
        }
        break;
    case HIT_ACCENT_SWATCH:
        if (style_reg_set_accent(sr, ACCENT_SWATCHES[hb.a])) {
            renderer_reload_theme(ui->d.r);
            mango_cfg_load(mc);
            mango_cfg_query_live(mc, ui->d.xkb);
        }
        break;
    case HIT_OPT_RADIUS: {
        const int rv[] = { 0, 6, 10, 12, 16 };
        if (hb.a >= 0 && hb.a < 5 && style_reg_set_radius(sr, rv[hb.a])) {
            renderer_reload_theme(ui->d.r);
            mango_cfg_load(mc);
            mango_cfg_query_live(mc, ui->d.xkb);
        }
        break;
    }
    case HIT_OPT_BORDER_W:
        if (style_reg_set_border_width(sr, hb.a == 1 ? 2 : 1)) renderer_reload_theme(ui->d.r);
        break;
    case HIT_SURF_VARIANT:
        style_reg_set_surface_variant(sr, hb.a, hb.b);
        break;
    case HIT_SURF_OPT:
        style_reg_set_surface_opt(sr, (hb.b >> 8) & 0xff, hb.b & 0xff, hb.a);
        break;
    case HIT_SURF_PREVIEW:
        if (hb.a >= 0 && hb.a < sr->n_surfaces && strcmp(sr->surfaces[hb.a].id, "lockwl") == 0) {
            wall_store_preview_lock();
        }
        break;
    case HIT_OPT_CURSOR_SIZE: {
        const int sv[] = { 16, 20, 24, 32 };
        if (hb.a >= 0 && hb.a < 4) {
            char cur_th[64];
            snprintf(cur_th, sizeof(cur_th), "%.63s",
                     sr->cur_cursor_theme[0] ? sr->cur_cursor_theme : mc->cursor_theme);
            if (style_reg_set_cursor(sr, cur_th, sv[hb.a])) {
                snprintf(mc->cursor_theme, sizeof(mc->cursor_theme), "%s", sr->cur_cursor_theme);
                mc->cursor_size = sr->cur_cursor_size;
            }
        }
        break;
    }

    /* Input */
    case HIT_INPUT_RESET:
        mango_cfg_reset_input_defaults(mc);
        if (mango_cfg_save_and_reload(mc)) {
            style_reg_set_cursor(sr, mc->cursor_theme, mc->cursor_size);
        }
        break;
    case HIT_OPT_MOUSE_ACCEL:    mc->mouse_accel_profile = hb.a; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_MOUSE_NATSCROLL: mc->mouse_natural_scrolling = !mc->mouse_natural_scrolling; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_MOUSE_LEFT:      mc->mouse_left_handed = !mc->mouse_left_handed; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_MOUSE_MID:       mc->mouse_middle_emulation = !mc->mouse_middle_emulation; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_CURSOR_HIDE_KEY: mc->cursor_hide_on_keypress = !mc->cursor_hide_on_keypress; mango_cfg_save_and_reload(mc); break;
    case HIT_OPT_CURSOR_AUTOHIDE: {
        const int tv[] = { 0, 3, 5, 10 };
        if (hb.a >= 0 && hb.a < 4) { mc->cursor_hide_timeout = tv[hb.a]; mango_cfg_save_and_reload(mc); }
        break;
    }
    case HIT_SW_TP_ENABLE:    mc->disable_trackpad = !mc->disable_trackpad; mango_cfg_save_and_reload(mc); break;
    case HIT_OPT_TP_ACCEL:    mc->trackpad_accel_profile = hb.a; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_TP_NATSCROLL: mc->trackpad_natural_scrolling = !mc->trackpad_natural_scrolling; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_TP_TAP:       mc->tap_to_click = !mc->tap_to_click; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_TP_TAPDRAG:   mc->tap_and_drag = !mc->tap_and_drag; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_TP_DRAGLOCK:  mc->drag_lock = !mc->drag_lock; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_TP_DWT:       mc->trackpad_disable_while_typing = !mc->trackpad_disable_while_typing; mango_cfg_save_and_reload(mc); break;

    /* Keyboard */
    case HIT_KBD_ADD_OPEN:
        ui->modal_add_kbd = true;
        te_clear(&ui->modal_xkb_search);
        ui->modal_xkb_scroll = 0.0;
        ui->focus = FOCUS_MODAL_XKB;
        break;
    case HIT_KBD_ROW:
        mango_cfg_switch_layout_index(mc, hb.a);
        break;
    case HIT_KBD_MOVE_UP:
        if (hb.a > 0 && hb.a < mc->n_layouts) {
            KbdLayoutEntry tmp = mc->layouts[hb.a - 1];
            mc->layouts[hb.a - 1] = mc->layouts[hb.a];
            mc->layouts[hb.a] = tmp;
            mango_cfg_save_and_reload(mc);
            mango_cfg_query_live(mc, ui->d.xkb);
        }
        break;
    case HIT_KBD_MOVE_DN:
        if (hb.a >= 0 && hb.a + 1 < mc->n_layouts) {
            KbdLayoutEntry tmp = mc->layouts[hb.a + 1];
            mc->layouts[hb.a + 1] = mc->layouts[hb.a];
            mc->layouts[hb.a] = tmp;
            mango_cfg_save_and_reload(mc);
            mango_cfg_query_live(mc, ui->d.xkb);
        }
        break;
    case HIT_KBD_REMOVE:
        if (mc->n_layouts > 1) {
            if (ui->kbd_del_confirm == hb.a) {
                for (int i = hb.a; i < mc->n_layouts - 1; i++) mc->layouts[i] = mc->layouts[i + 1];
                mc->n_layouts--;
                if (mc->active_kbd_idx >= mc->n_layouts) mc->active_kbd_idx = mc->n_layouts - 1;
                ui->kbd_del_confirm = -1;
                mango_cfg_save_and_reload(mc);
                mango_cfg_query_live(mc, ui->d.xkb);
            } else {
                ui->kbd_del_confirm = hb.a;
            }
        }
        break;
    case HIT_SW_NUMLOCK:
        mc->numlock_on = !mc->numlock_on;
        mango_cfg_save_and_reload(mc);
        break;
    case HIT_KBD_TEST_BOX:
        ui->focus = FOCUS_KBD_TEST;
        break;

    /* System */
    case HIT_SYS_COPY:
        if (ui->d.win) {
            char info[1024];
            sys_sync_format_about(ui->d.sys, info, sizeof(info));
            wl_win_set_clipboard_text(ui->d.win, info);
            ui->copied_flash = true;
        }
        break;
    case HIT_SW_NTP:
        sys_sync_set_ntp(ui->d.sys, !sn->ntp_enabled);
        break;

    /* Window Manager */
    case HIT_WM_RESET:
        mango_cfg_reset_wm_defaults(mc);
        mango_cfg_save_and_reload(mc);
        break;
    case HIT_SW_WM_SMART_GAPS:       mc->smart_gaps = !mc->smart_gaps; mango_cfg_save_and_reload(mc); break;
    case HIT_OPT_WM_BORDER_PX:       if (hb.a >= 0 && hb.a <= 4) { mc->border_px = hb.a; mango_cfg_save_and_reload(mc); } break;
    case HIT_SW_WM_NO_BORDER_SINGLE: mc->no_border_when_single = !mc->no_border_when_single; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_WM_NO_RADIUS_SINGLE: mc->no_radius_when_single = !mc->no_radius_when_single; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_WM_SLOPPY:           mc->sloppy_focus = !mc->sloppy_focus; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_WM_WARP:             mc->warp_cursor = !mc->warp_cursor; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_WM_CROSS_MON:        mc->focus_cross_monitor = !mc->focus_cross_monitor; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_WM_SNAP:             mc->enable_floating_snap = !mc->enable_floating_snap; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_WM_DRAG_TILE:        mc->drag_tile_to_tile = !mc->drag_tile_to_tile; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_WM_IDLE_FS:          mc->idle_inhibit_fullscreen = !mc->idle_inhibit_fullscreen; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_WM_ANIM:             mc->animations = !mc->animations; mango_cfg_save_and_reload(mc); break;
    case HIT_SW_WM_LAYER_ANIM:       mc->layer_animations = !mc->layer_animations; mango_cfg_save_and_reload(mc); break;
    case HIT_OPT_WM_ANIM_STYLE: {
        const char *st = (hb.a == 1) ? "slide" : "zoom";
        snprintf(mc->anim_type_open, sizeof(mc->anim_type_open), "%s", st);
        snprintf(mc->anim_type_close, sizeof(mc->anim_type_close), "%s", st);
        mango_cfg_save_and_reload(mc);
        break;
    }
    case HIT_OPT_WM_ANIM_SPEED:
        if (hb.a == 0) {
            mc->anim_dur_open = 0; mc->anim_dur_close = 0; mc->anim_dur_move = 0; mc->anim_dur_tag = 0;
        } else if (hb.a == 1) {
            mc->anim_dur_open = 130; mc->anim_dur_close = 130; mc->anim_dur_move = 140; mc->anim_dur_tag = 220;
        } else {
            mc->anim_dur_open = 240; mc->anim_dur_close = 240; mc->anim_dur_move = 220; mc->anim_dur_tag = 300;
        }
        mango_cfg_save_and_reload(mc);
        break;

    /* Shortcuts */
    case HIT_SC_FILTER_BOX:
        ui->focus = FOCUS_SC_FILTER;
        break;
    case HIT_SC_FILTER_CLEAR:
        te_clear(&ui->sc_filter_te);
        ui->sc_scroll = 0.0;
        ui->focus = FOCUS_NONE;
        break;
    case HIT_SC_BIND_ROW:
        ui->sc_conflict_msg[0] = '\0';
        if (ui->focus == FOCUS_SC_RECORD && ui->sc_record_idx == hb.a) {
            ui->sc_record_idx = -1;
            ui->focus = FOCUS_NONE;
        } else {
            ui->sc_record_idx = hb.a;
            ui->focus = FOCUS_SC_RECORD;
        }
        break;
    case HIT_PHONE_ADD_OPEN:
        ui->modal_add_phone = true;
        te_clear(&ui->phone_label_te);
        te_clear(&ui->phone_target_te);
        ui->focus = FOCUS_PHONE_LABEL;
        break;
    case HIT_PHONE_MOVE_UP:
        if (ui->d.shortcuts) shortcuts_phone_move(ui->d.shortcuts, hb.a, -1);
        break;
    case HIT_PHONE_MOVE_DN:
        if (ui->d.shortcuts) shortcuts_phone_move(ui->d.shortcuts, hb.a, 1);
        break;
    case HIT_PHONE_REMOVE:
        if (ui->d.shortcuts) {
            if (ui->phone_del_confirm == hb.a) {
                shortcuts_phone_remove(ui->d.shortcuts, hb.a);
                ui->phone_del_confirm = -1;
            } else {
                ui->phone_del_confirm = hb.a;
            }
        }
        break;
    case HIT_MODAL_PHONE_LABEL:  ui->focus = FOCUS_PHONE_LABEL; break;
    case HIT_MODAL_PHONE_TARGET: ui->focus = FOCUS_PHONE_TARGET; break;
    case HIT_MODAL_PHONE_SAVE:
        if (ui->d.shortcuts && ui->phone_label_te.len > 0 && ui->phone_target_te.len > 0) {
            shortcuts_phone_add(ui->d.shortcuts, ui->phone_label_te.buf, ui->phone_target_te.buf);
            ui->modal_add_phone = false;
            ui->focus = FOCUS_NONE;
        }
        break;

    /* Notifications */
    case HIT_NOTIF_TEST:
        sys_sync_notif_send_test();
        break;
    case HIT_NOTIF_CLEAR:
        if (ui->notif_clear_confirm) {
            sys_sync_notif_clear(ui->d.sys);
            ui->notif_clear_confirm = false;
        } else {
            ui->notif_clear_confirm = true;
        }
        break;
    case HIT_NOTIF_REFRESH:
        sys_sync_refresh_notif_history(ui->d.sys);
        break;
    case HIT_NOTIF_ITEM_DEL:
        sys_sync_notif_remove(ui->d.sys, (unsigned int)hb.a);
        break;

    /* Apps & Startup */
    case HIT_SW_AUTOSTART:
        if (ui->d.apps) apps_toggle_autostart(ui->d.apps, hb.a);
        break;
    case HIT_SW_USER_UNIT:
        if (ui->d.apps) apps_toggle_unit(ui->d.apps, hb.a);
        break;

    /* Network (Wi-Fi + VPN) */
    case HIT_WIFI_SCAN:
        if (ui->d.net_bt) net_wifi_scan(ui->d.net_bt);
        break;
    case HIT_WIFI_HIDDEN_OPEN:
        close_wifi_modal(ui);
        ui->modal_wifi_hidden = true;
        ui->wifi_pass_te.masked = true;
        ui->focus = FOCUS_WIFI_SSID;
        break;
    case HIT_WIFI_DISCONNECT:
        if (ui->d.net_bt) net_wifi_disconnect(ui->d.net_bt);
        break;
    case HIT_WIFI_ROW:
        if (ui->d.net_bt && hb.a >= 0 && hb.a < ui->d.net_bt->n_nets) {
            const WifiNet *w = &ui->d.net_bt->nets[hb.a];
            if (!w->connected) {
                if (w->known || !w->secured) {
                    net_wifi_connect_ssid(ui->d.net_bt, w->ssid, NULL, false);
                } else {
                    close_wifi_modal(ui);
                    ui->modal_wifi_pass = true;
                    snprintf(ui->modal_wifi_ssid, sizeof(ui->modal_wifi_ssid), "%.63s", w->ssid);
                    ui->wifi_pass_te.masked = true;
                    ui->focus = FOCUS_WIFI_PASS;
                }
            }
        }
        break;
    case HIT_WIFI_AUTOCONN:
        if (ui->d.net_bt) net_wifi_toggle_autoconnect(ui->d.net_bt, hb.a);
        break;
    case HIT_WIFI_FORGET:
        if (ui->d.net_bt) {
            if (ui->wifi_forget_confirm == hb.a) {
                net_wifi_forget(ui->d.net_bt, hb.a);
                ui->wifi_forget_confirm = -1;
            } else {
                ui->wifi_forget_confirm = hb.a;
            }
        }
        break;
    case HIT_VPN_DISCONNECT:
        if (ui->d.net_bt) net_vpn_down(ui->d.net_bt);
        break;
    case HIT_VPN_FASTEST:
        if (ui->d.net_bt) net_vpn_fastest(ui->d.net_bt);
        break;
    case HIT_VPN_AUTOCONN:
        if (ui->d.apps) apps_toggle_autostart(ui->d.apps, hb.a);
        break;
    case HIT_VPN_ROW:
        if (ui->d.net_bt && hb.a >= 0 && hb.a < ui->d.net_bt->n_vpns) {
            if (ui->d.net_bt->vpns[hb.a].active) net_vpn_down(ui->d.net_bt);
            else net_vpn_up(ui->d.net_bt, hb.a);
        }
        break;
    case HIT_VPN_REMOVE:
        if (ui->d.net_bt) {
            if (ui->vpn_del_confirm == hb.a) {
                net_vpn_remove(ui->d.net_bt, hb.a);
                ui->vpn_del_confirm = -1;
            } else {
                ui->vpn_del_confirm = hb.a;
            }
        }
        break;

    /* Bluetooth */
    case HIT_SW_BT_DISCOV:
        if (ui->d.net_bt) bt_set_discoverable(ui->d.net_bt, !ui->d.net_bt->bt_discoverable);
        break;
    case HIT_BT_SCAN:
        if (ui->d.net_bt) bt_set_scanning(ui->d.net_bt, !ui->d.net_bt->bt_discovering);
        break;
    case HIT_BT_ROW:
        if (ui->d.net_bt) bt_toggle_connect(ui->d.net_bt, hb.a);
        break;
    case HIT_BT_TRUST:
        if (ui->d.net_bt) bt_toggle_trust(ui->d.net_bt, hb.a);
        break;
    case HIT_BT_UNPAIR:
        if (ui->d.net_bt) {
            if (ui->bt_unpair_confirm == hb.a) {
                bt_unpair(ui->d.net_bt, hb.a);
                ui->bt_unpair_confirm = -1;
            } else {
                ui->bt_unpair_confirm = hb.a;
            }
        }
        break;
    case HIT_OPT_BT_LHDC:
        if (ui->d.net_bt && hb.a >= 0 && hb.a < 4) {
            bt_save_lhdc_conf(ui->d.net_bt, hb.a, ui->d.net_bt->avrcp_hw_vol);
        }
        break;
    case HIT_SW_BT_AVRCP:
        if (ui->d.net_bt) {
            bt_save_lhdc_conf(ui->d.net_bt, ui->d.net_bt->lhdc_quality, !ui->d.net_bt->avrcp_hw_vol);
        }
        break;

    /* Sound & Interactive Equalizer */
    case HIT_AUDIO_SINK_MUTE:
        if (ui->d.audio) audio_toggle_sink_mute(ui->d.audio);
        break;
    case HIT_AUDIO_SINK_ROW:
        if (ui->d.audio) audio_select_sink(ui->d.audio, hb.a);
        break;
    case HIT_AUDIO_SRC_MUTE:
        if (ui->d.audio) audio_toggle_src_mute(ui->d.audio);
        break;
    case HIT_AUDIO_SRC_ROW:
        if (ui->d.audio) audio_select_src(ui->d.audio, hb.a);
        break;
    case HIT_AUDIO_SAVED_ROUTE_DEL:
        if (ui->d.audio) audio_clear_saved_route(ui->d.audio, hb.a);
        break;
    case HIT_SW_EQ_ENABLE:
        if (ui->d.eq) eq_ctrl_toggle_bypass(ui->d.eq);
        break;
    case HIT_EQ_PROF_ROW:
        if (ui->d.eq) eq_ctrl_select_prof(ui->d.eq, hb.a);
        break;
    case HIT_EQ_AB:
        if (ui->d.eq) eq_ctrl_toggle_ab(ui->d.eq);
        break;
    case HIT_EQ_AUTO_PRE:
        if (ui->d.eq) eq_ctrl_auto_preamp(ui->d.eq);
        break;
    case HIT_EQ_FLAT:
        if (ui->d.eq) eq_ctrl_reset_flat(ui->d.eq);
        break;
    case HIT_EQ_UNDO:
        if (ui->d.eq) eq_ctrl_undo(ui->d.eq);
        break;

    /* Phone Link */
    case HIT_PHONE_PAIR:
        if (ui->d.phone) {
            phone_toggle_pair(ui->d.phone);
            sync_pair_timer(ui);
        }
        break;
    case HIT_PHONE_DISCONNECT:
        if (ui->d.phone) phone_disconnect(ui->d.phone);
        break;
    case HIT_PHONE_UNPAIR:
        if (ui->d.phone) {
            if (ui->phone_unpair_confirm) {
                phone_unpair(ui->d.phone);
                ui->phone_unpair_confirm = false;
            } else {
                ui->phone_unpair_confirm = true;
            }
        }
        break;
    case HIT_SW_PHONE_RELAY:
        if (ui->d.phone) phone_set_relay(ui->d.phone, !ui->d.phone->relay);
        break;
    case HIT_SW_PHONE_MIC:
        if (ui->d.phone) phone_set_mic(ui->d.phone, !ui->d.phone->mic);
        break;
    case HIT_SW_PHONE_CAM:
        if (ui->d.phone) {
            PhoneState *ps = ui->d.phone;
            phone_set_cam(ps, !ps->cam, ps->cam_w, ps->cam_h, ps->cam_fps, ps->cam_lens, ps->cam_torch);
        }
        break;
    case HIT_OPT_PHONE_RES:
        if (ui->d.phone) {
            PhoneState *ps = ui->d.phone;
            int w = (hb.a == 1) ? 1920 : 1280;
            int h = (hb.a == 1) ? 1080 : 720;
            ps->cam_w = w; ps->cam_h = h;
            if (ps->cam) phone_set_cam(ps, true, w, h, ps->cam_fps, ps->cam_lens, ps->cam_torch);
        }
        break;
    case HIT_OPT_PHONE_FPS:
        if (ui->d.phone) {
            PhoneState *ps = ui->d.phone;
            int fps = (hb.a == 1) ? 60 : 30;
            ps->cam_fps = fps;
            if (ps->cam) phone_set_cam(ps, true, ps->cam_w, ps->cam_h, fps, ps->cam_lens, ps->cam_torch);
        }
        break;
    case HIT_OPT_PHONE_LENS:
        if (ui->d.phone) {
            PhoneState *ps = ui->d.phone;
            int lens = (hb.a == 1) ? 1 : 0;
            ps->cam_lens = lens;
            if (ps->cam) phone_set_cam(ps, true, ps->cam_w, ps->cam_h, ps->cam_fps, lens, ps->cam_torch);
        }
        break;
    case HIT_SW_PHONE_TORCH:
        if (ui->d.phone) {
            PhoneState *ps = ui->d.phone;
            bool torch = !ps->cam_torch;
            ps->cam_torch = torch;
            if (ps->cam) phone_set_cam(ps, true, ps->cam_w, ps->cam_h, ps->cam_fps, ps->cam_lens, torch);
        }
        break;

    /* Pickers */
    case HIT_PICK_DISP_RES:
    case HIT_PICK_DISP_HZ:
    case HIT_PICK_CURSOR_THEME:
    case HIT_PICK_ICON_THEME:
    case HIT_PICK_GTK_THEME:
    case HIT_PICK_MOUSE_SCROLL:
    case HIT_PICK_TP_CLICK:
    case HIT_PICK_TP_SCROLL:
    case HIT_PICK_KBD_MODEL:
    case HIT_PICK_KBD_GRP:
    case HIT_PICK_KBD_CAPS:
    case HIT_PICK_KBD_LV3:
    case HIT_PICK_TZ:
    case HIT_PICK_WM_LAYOUT:
    case HIT_PICK_DEFAULT_APP:
    case HIT_PICK_AUDIO_CARD_PROF:
    case HIT_PICK_AUDIO_STREAM_ROUTE:
    case HIT_PICK_EQ_PRESET:
    case HIT_PICK_EQ_ADD_PROF: {
        bool keyed = (hb.a == PICK_DEFAULT_APP || hb.a == PICK_AUDIO_CARD_PROF || hb.a == PICK_AUDIO_STREAM_ROUTE);
        if (ui->picker == (PickerKind)hb.a && (!keyed || ui->picker_cat_idx == hb.b)) {
            ui->picker = PICK_NONE;
        } else {
            ui->picker = (PickerKind)hb.a;
            ui->picker_cat_idx = hb.b;
            ui->picker_anchor_rx = hb.x + hb.w;
            ui->picker_anchor_y = hb.y + hb.h * 0.5;
            ui->picker_scroll = 0.0;
        }
        break;
    }
    case HIT_PICKER_ITEM:
        apply_picker_selection(ui, hb.a);
        break;

    /* Modals */
    case HIT_MODAL_BG:
        break;
    case HIT_MODAL_CLOSE:
        ui->modal_add_kbd = false;
        ui->modal_add_phone = false;
        close_wifi_modal(ui);
        if (ui->bt_pair_active.kind == BT_PAIR_NONE) ui->focus = FOCUS_NONE;
        break;
    case HIT_MODAL_SEARCH:
        ui->focus = FOCUS_MODAL_XKB;
        break;
    case HIT_MODAL_XKB_ITEM:
        if (hb.a >= 0 && hb.a < ui->d.xkb->n_layouts && mc->n_layouts < MAX_KBD_LAYOUTS) {
            const XkbItem *it = &ui->d.xkb->layouts[hb.a];
            bool dup = false;
            for (int i = 0; i < mc->n_layouts; i++) {
                if (strcmp(mc->layouts[i].code, it->code) == 0) { dup = true; break; }
            }
            if (!dup) {
                KbdLayoutEntry *e = &mc->layouts[mc->n_layouts++];
                memset(e, 0, sizeof(*e));
                snprintf(e->code, sizeof(e->code), "%s", it->code);
                snprintf(e->label, sizeof(e->label), "%s", it->desc);
                mango_cfg_save_and_reload(mc);
            }
            ui->modal_add_kbd = false;
            ui->focus = FOCUS_NONE;
        }
        break;
    case HIT_MODAL_WIFI_SSID:
        ui->focus = FOCUS_WIFI_SSID;
        break;
    case HIT_MODAL_WIFI_PASS:
        ui->focus = FOCUS_WIFI_PASS;
        break;
    case HIT_MODAL_WIFI_EYE:
        ui->wifi_pass_te.masked = !ui->wifi_pass_te.masked;
        break;
    case HIT_MODAL_WIFI_CONNECT:
        submit_wifi_modal(ui);
        break;
    case HIT_MODAL_BT_PIN:
        ui->focus = FOCUS_BT_PIN;
        break;
    case HIT_MODAL_BT_ACCEPT:
        if (ui->d.net_bt && ui->bt_pair_active.kind != BT_PAIR_NONE) {
            if (ui->bt_pair_active.kind == BT_PAIR_INPUT && ui->bt_pin_te.len == 0) break;
            bt_pair_respond(ui->d.net_bt, true,
                            ui->bt_pair_active.kind == BT_PAIR_INPUT ? ui->bt_pin_te.buf : NULL);
            memset(&ui->bt_pair_active, 0, sizeof(ui->bt_pair_active));
            te_clear(&ui->bt_pin_te);
            if (ui->focus == FOCUS_BT_PIN) ui->focus = FOCUS_NONE;
        }
        break;
    case HIT_MODAL_BT_REJECT:
        if (ui->d.net_bt && ui->bt_pair_active.kind != BT_PAIR_NONE) {
            bt_pair_respond(ui->d.net_bt, false, NULL);
            memset(&ui->bt_pair_active, 0, sizeof(ui->bt_pair_active));
            te_clear(&ui->bt_pin_te);
            if (ui->focus == FOCUS_BT_PIN) ui->focus = FOCUS_NONE;
        }
        break;
    default: break;
    }

    if (ui->d.win) wl_win_request_redraw(ui->d.win);
}

void ui_on_scroll(UiState *ui, double x, double y, double dy) {
    if (ui->modal_add_kbd) {
        ui->modal_xkb_scroll += dy * 3.0;
    } else if (ui->picker != PICK_NONE) {
        ui->picker_scroll += dy * 2.5;
    } else if (ui->page == PAGE_SOUND && ui->subtab == 2 && !any_modal_open(ui) && ui->d.eq) {
        int hi = hit_find(ui, x, y);
        if (hi < 0) return;
        float step = (dy < 0.0) ? 0.5f : -0.5f;
        if (ui->hits[hi].kind == HIT_EQ_FADER) {
            eq_ctrl_nudge_band(ui->d.eq, ui->hits[hi].a, step);
        } else if (ui->hits[hi].kind == HIT_EQ_PREAMP) {
            eq_ctrl_nudge_preamp(ui->d.eq, step);
        } else {
            return;
        }
    } else if (ui->page == PAGE_WALLPAPER) {
        ui->wall_scroll += dy * 4.0;
    } else if (ui->page == PAGE_APPEARANCE && ui->subtab == 1) {
        ui->style_scroll += dy * 4.0;
    } else if (ui->page == PAGE_SHORTCUTS && ui->subtab == 0) {
        ui->sc_scroll += dy * 4.0;
    } else if (ui->page == PAGE_NETWORK) {
        ui->net_scroll += dy * 4.0;
    } else if (ui->page == PAGE_BLUETOOTH) {
        ui->bt_scroll += dy * 4.0;
    } else if (ui->page == PAGE_NOTIFICATIONS) {
        ui->notif_scroll += dy * 4.0;
    } else if (ui->page == PAGE_APPS && ui->subtab == 1) {
        ui->apps_scroll += dy * 4.0;
    } else {
        return;
    }
    if (ui->d.win) wl_win_request_redraw(ui->d.win);
}

static bool is_modifier_keysym(xkb_keysym_t sym) {
    return sym == XKB_KEY_Shift_L || sym == XKB_KEY_Shift_R ||
           sym == XKB_KEY_Control_L || sym == XKB_KEY_Control_R ||
           sym == XKB_KEY_Alt_L || sym == XKB_KEY_Alt_R ||
           sym == XKB_KEY_Super_L || sym == XKB_KEY_Super_R ||
           sym == XKB_KEY_Meta_L || sym == XKB_KEY_Meta_R ||
           sym == XKB_KEY_Hyper_L || sym == XKB_KEY_Hyper_R ||
           sym == XKB_KEY_ISO_Level3_Shift || sym == XKB_KEY_Caps_Lock ||
           sym == XKB_KEY_Num_Lock;
}

void ui_on_key(UiState *ui, xkb_keysym_t sym, const char *utf8,
               bool ctrl, bool shift, bool alt) {
    if (ui->focus == FOCUS_SC_RECORD && ui->sc_record_idx >= 0) {
        if (sym == XKB_KEY_Escape) {
            ui->sc_record_idx = -1;
            ui->focus = FOCUS_NONE;
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
            return;
        }
        if (is_modifier_keysym(sym)) return;

        bool super = ui->d.win ? wl_win_mod_super(ui->d.win) : false;
        char mods[64] = {0};
        if (super) strcat(mods, "SUPER");
        if (ctrl)  { if (mods[0]) strcat(mods, "+"); strcat(mods, "CTRL"); }
        if (alt)   { if (mods[0]) strcat(mods, "+"); strcat(mods, "ALT"); }
        if (shift) { if (mods[0]) strcat(mods, "+"); strcat(mods, "SHIFT"); }
        if (!mods[0]) snprintf(mods, sizeof(mods), "NONE");

        xkb_keysym_t norm = sym;
        if (norm >= XKB_KEY_A && norm <= XKB_KEY_Z) norm = (xkb_keysym_t)(norm + 32);
        char kname[64] = {0};
        if (xkb_keysym_get_name(norm, kname, sizeof(kname)) > 0 && ui->d.shortcuts) {
            int conf = shortcuts_find_conflict(ui->d.shortcuts, ui->sc_record_idx, mods, kname);
            if (conf >= 0) {
                snprintf(ui->sc_conflict_msg, sizeof(ui->sc_conflict_msg),
                         "Already bound to %.64s", ui->d.shortcuts->binds[conf].label);
            } else if (!shortcuts_update_mango_bind(ui->d.shortcuts, ui->sc_record_idx, mods, kname)) {
                snprintf(ui->sc_conflict_msg, sizeof(ui->sc_conflict_msg), "Rejected by MangoWM");
            } else {
                ui->sc_conflict_msg[0] = '\0';
            }
        }
        ui->sc_record_idx = -1;
        ui->focus = FOCUS_NONE;
        if (ui->d.win) wl_win_request_redraw(ui->d.win);
        return;
    }

    if (sym == XKB_KEY_Escape) {
        if (ui->d.disp && ui->d.disp->confirm_pending) {
            displays_revert_backup(ui->d.disp);
            if (ui->d.on_confirm_timer) ui->d.on_confirm_timer(false, ui->d.timer_ud);
        } else if (ui->bt_pair_active.kind != BT_PAIR_NONE) {
            if (ui->d.net_bt) bt_pair_respond(ui->d.net_bt, false, NULL);
            memset(&ui->bt_pair_active, 0, sizeof(ui->bt_pair_active));
            te_clear(&ui->bt_pin_te);
            if (ui->focus == FOCUS_BT_PIN) ui->focus = FOCUS_NONE;
        } else if (ui->modal_add_kbd || ui->modal_add_phone || ui->modal_wifi_pass || ui->modal_wifi_hidden) {
            ui->modal_add_kbd = false;
            ui->modal_add_phone = false;
            close_wifi_modal(ui);
            ui->focus = FOCUS_NONE;
        } else if (ui->picker != PICK_NONE) {
            ui->picker = PICK_NONE;
        } else if (ui->focus == FOCUS_SEARCH) {
            te_clear(&ui->search_te);
            ui->focus = FOCUS_NONE;
        } else if (ui->focus != FOCUS_NONE) {
            ui->focus = FOCUS_NONE;
        } else if (has_any_confirm(ui)) {
            clear_all_confirms(ui);
        } else if (ui->d.win) {
            wl_win_close(ui->d.win);
        }
        if (ui->d.win) wl_win_request_redraw(ui->d.win);
        return;
    }

    /* Enter confirms BT passkey match modal even when no text field is focused */
    if (ui->bt_pair_active.kind == BT_PAIR_CONFIRM && (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter)) {
        if (ui->d.net_bt) bt_pair_respond(ui->d.net_bt, true, NULL);
        memset(&ui->bt_pair_active, 0, sizeof(ui->bt_pair_active));
        if (ui->d.win) wl_win_request_redraw(ui->d.win);
        return;
    }

    if (!any_modal_open(ui) &&
        ((ctrl && (sym == XKB_KEY_f || sym == XKB_KEY_F)) ||
         (ui->focus == FOCUS_NONE && !ctrl && !alt && sym == XKB_KEY_slash))) {
        ui->focus = FOCUS_SEARCH;
        te_select_all(&ui->search_te);
        if (ui->d.win) wl_win_request_redraw(ui->d.win);
        return;
    }

    if (ui->focus == FOCUS_SEARCH) {
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            for (int i = 0; i < (int)(sizeof(SEARCH_INDEX) / sizeof(SEARCH_INDEX[0])); i++) {
                if (strcasestr(SEARCH_INDEX[i].title, ui->search_te.buf) ||
                    strcasestr(SEARCH_INDEX[i].keywords, ui->search_te.buf)) {
                    ui_set_page(ui, SEARCH_INDEX[i].page, SEARCH_INDEX[i].subtab);
                    return;
                }
            }
            return;
        }
        if (te_handle_key(&ui->search_te, ui->d.win, sym, utf8, ctrl, shift, alt)) {
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
        }
        return;
    }

    if (ui->focus == FOCUS_MODAL_XKB) {
        if (te_handle_key(&ui->modal_xkb_search, ui->d.win, sym, utf8, ctrl, shift, alt)) {
            ui->modal_xkb_scroll = 0.0;
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
        }
        return;
    }

    if (ui->focus == FOCUS_SC_FILTER) {
        if (te_handle_key(&ui->sc_filter_te, ui->d.win, sym, utf8, ctrl, shift, alt)) {
            ui->sc_scroll = 0.0;
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
        }
        return;
    }

    if (ui->focus == FOCUS_PHONE_LABEL || ui->focus == FOCUS_PHONE_TARGET) {
        if (sym == XKB_KEY_Tab) {
            ui->focus = (ui->focus == FOCUS_PHONE_LABEL) ? FOCUS_PHONE_TARGET : FOCUS_PHONE_LABEL;
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
            return;
        }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (ui->d.shortcuts && ui->phone_label_te.len > 0 && ui->phone_target_te.len > 0) {
                shortcuts_phone_add(ui->d.shortcuts, ui->phone_label_te.buf, ui->phone_target_te.buf);
                ui->modal_add_phone = false;
                ui->focus = FOCUS_NONE;
                if (ui->d.win) wl_win_request_redraw(ui->d.win);
            }
            return;
        }
        TextEdit *te = (ui->focus == FOCUS_PHONE_LABEL) ? &ui->phone_label_te : &ui->phone_target_te;
        if (te_handle_key(te, ui->d.win, sym, utf8, ctrl, shift, alt)) {
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
        }
        return;
    }

    if (ui->focus == FOCUS_WIFI_SSID || ui->focus == FOCUS_WIFI_PASS) {
        if (ui->modal_wifi_hidden && sym == XKB_KEY_Tab) {
            ui->focus = (ui->focus == FOCUS_WIFI_SSID) ? FOCUS_WIFI_PASS : FOCUS_WIFI_SSID;
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
            return;
        }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            submit_wifi_modal(ui);
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
            return;
        }
        TextEdit *te = (ui->focus == FOCUS_WIFI_SSID) ? &ui->wifi_ssid_te : &ui->wifi_pass_te;
        if (te_handle_key(te, ui->d.win, sym, utf8, ctrl, shift, alt)) {
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
        }
        return;
    }

    if (ui->focus == FOCUS_BT_PIN) {
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (ui->d.net_bt && ui->bt_pair_active.kind == BT_PAIR_INPUT && ui->bt_pin_te.len > 0) {
                bt_pair_respond(ui->d.net_bt, true, ui->bt_pin_te.buf);
                memset(&ui->bt_pair_active, 0, sizeof(ui->bt_pair_active));
                te_clear(&ui->bt_pin_te);
                ui->focus = FOCUS_NONE;
                if (ui->d.win) wl_win_request_redraw(ui->d.win);
            }
            return;
        }
        if (te_handle_key(&ui->bt_pin_te, ui->d.win, sym, utf8, ctrl, shift, alt)) {
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
        }
        return;
    }

    if (ui->focus == FOCUS_KBD_TEST) {
        if (te_handle_key(&ui->kbd_test_te, ui->d.win, sym, utf8, ctrl, shift, alt)) {
            if (ui->d.win) wl_win_request_redraw(ui->d.win);
        }
        return;
    }

    if (!any_modal_open(ui)) {
        if (alt && sym == XKB_KEY_Left) navigate_history(ui, -1);
        else if (alt && sym == XKB_KEY_Right) navigate_history(ui, 1);
    }
}
