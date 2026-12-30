#define _GNU_SOURCE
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
#include "ui.h"
#include "wallpaper.h"
#include "wl_win.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>

typedef struct {
    Renderer r;
    SysSync *sys;
    StyleRegistry style;
    XkbCatalog xkb;
    MangoCfg mango;
    DisplayState disp;
    WallStore *walls;
    ShortcutStore shortcuts;
    AppsState apps;
    NetBtState net_bt;
    AudioCfgState audio;
    EqCtrl *eq;
    PhoneState phone;
    WlWin *win;
    UiState *ui;
    int confirm_tfd;
    int pair_tfd;
} App;

static void arm_1s_timer(int fd, bool active) {
    if (fd < 0) return;
    struct itimerspec its = {0};
    if (active) {
        its.it_value.tv_sec = 1;
        its.it_interval.tv_sec = 1;
    }
    timerfd_settime(fd, 0, &its, NULL);
}

static void arm_confirm_timer(bool active, void *ud) {
    App *app = ud;
    arm_1s_timer(app->confirm_tfd, active);
}

static void arm_pair_timer(bool active, void *ud) {
    App *app = ud;
    arm_1s_timer(app->pair_tfd, active);
}

static void cb_draw(WlWin *win, cairo_t *cr, int lw, int lh, double scale, void *ud) {
    (void)win; (void)scale;
    App *app = ud;
    ui_draw(app->ui, cr, lw, lh);
}

static void cb_motion(WlWin *win, double x, double y, bool ctrl, bool shift, void *ud) {
    (void)win; (void)ctrl; (void)shift;
    ui_on_motion(((App *)ud)->ui, x, y);
}

static void cb_leave(WlWin *win, void *ud) {
    (void)win;
    ui_on_leave(((App *)ud)->ui);
}

static void cb_button(WlWin *win, double x, double y, uint32_t btn, bool pressed,
                      bool dbl, bool ctrl, bool shift, bool alt, void *ud) {
    (void)win;
    ui_on_button(((App *)ud)->ui, x, y, btn, pressed, dbl, ctrl, shift, alt);
}

static void cb_scroll(WlWin *win, double x, double y, double dy, bool tp, bool ctrl, void *ud) {
    (void)win; (void)tp; (void)ctrl;
    ui_on_scroll(((App *)ud)->ui, x, y, dy);
}

static void cb_key(WlWin *win, xkb_keysym_t sym, const char *utf8,
                   bool ctrl, bool shift, bool alt, void *ud) {
    (void)win;
    ui_on_key(((App *)ud)->ui, sym, utf8, ctrl, shift, alt);
}

static void cb_kbd_layout(WlWin *win, uint32_t group, const char *name, void *ud) {
    (void)win;
    ui_on_kbd_layout(((App *)ud)->ui, group, name);
}

static void cb_outputs(WlWin *win, void *ud) {
    (void)win;
    ui_on_outputs_changed(((App *)ud)->ui);
}

static void sync_style_and_mango(StyleRegistry *sr, const MangoCfg *mc) {
    if (mc->cursor_theme[0]) {
        snprintf(sr->cur_cursor_theme, sizeof(sr->cur_cursor_theme), "%.63s", mc->cursor_theme);
    }
    if (mc->cursor_size >= 16 && mc->cursor_size <= 48) {
        sr->cur_cursor_size = mc->cursor_size;
    }
}

static bool copy_file_raw(const char *src, const char *dst) {
    FILE *fi = fopen(src, "rb");
    if (!fi) return false;
    FILE *fo = fopen(dst, "wb");
    if (!fo) { fclose(fi); return false; }
    char buf[8192];
    size_t nr;
    bool ok = true;
    while ((nr = fread(buf, 1, sizeof(buf), fi)) > 0) {
        if (fwrite(buf, 1, nr, fo) != nr) { ok = false; break; }
    }
    fclose(fi);
    if (fclose(fo) != 0) ok = false;
    return ok;
}

static bool file_contains(const char *path, const char *needle) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > 2 * 1024 * 1024) { fclose(f); return false; }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return false; }
    size_t nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nr] = '\0';
    bool found = (strstr(buf, needle) != NULL);
    free(buf);
    return found;
}

/* End-to-end mutator & config-sync test inside an isolated temp XDG_CONFIG_HOME (never touches live configs) */
static bool run_e2e_config_tests(void) {
    const char *home = getenv("HOME");
    if (!home) return false;
    const char *orig_xdg = getenv("XDG_CONFIG_HOME");
    char saved_xdg[PATH_MAX] = {0};
    if (orig_xdg) snprintf(saved_xdg, sizeof(saved_xdg), "%s", orig_xdg);

    char root[64], target_root[96], src[PATH_MAX], dst[PATH_MAX];
    snprintf(root, sizeof(root), "/tmp/wlset-e2e-%d", (int)getpid());
    snprintf(target_root, sizeof(target_root), "%s/real", root);
    mkdir(root, 0700);
    mkdir(target_root, 0700);

    const char *dirs[] = { "mango", "wl-widgets", "foot", "fuzzel", "gtk-3.0", "gtk-4.0", "qt6ct", "wllink", "swayidle" };
    for (int i = 0; i < 9; i++) {
        snprintf(dst, sizeof(dst), "%s/%s", root, dirs[i]);
        mkdir(dst, 0700);
    }

    const char *files[] = {
        "mango/config.conf", "wl-widgets/theme.conf", "wl-widgets/lock.conf",
        "foot/foot.ini", "fuzzel/fuzzel.ini", "gtk-3.0/settings.ini", "gtk-4.0/settings.ini",
        "qt6ct/qt6ct.conf", "wllink/shortcuts.conf", "swayidle/config",
    };
    for (int i = 0; i < 10; i++) {
        snprintf(src, sizeof(src), "%s/.config/%s", home, files[i]);
        snprintf(dst, sizeof(dst), "%s/%s", root, files[i]);
        if (access(src, R_OK) == 0 && !copy_file_raw(src, dst)) goto fail;
    }

    snprintf(src, sizeof(src), "%s/.config/mimeapps.list", home);
    snprintf(dst, sizeof(dst), "%s/mimeapps.list", target_root);
    if (access(src, R_OK) == 0) {
        if (!copy_file_raw(src, dst)) goto fail;
        char linkp[PATH_MAX];
        snprintf(linkp, sizeof(linkp), "%s/mimeapps.list", root);
        if (symlink(dst, linkp) != 0) goto fail;
    }
    snprintf(src, sizeof(src), "%s/.config/xdg-terminals.list", home);
    snprintf(dst, sizeof(dst), "%s/xdg-terminals.list", target_root);
    if (access(src, R_OK) == 0) {
        if (!copy_file_raw(src, dst)) goto fail;
        char linkp[PATH_MAX];
        snprintf(linkp, sizeof(linkp), "%s/xdg-terminals.list", root);
        if (symlink(dst, linkp) != 0) goto fail;
    }

    setenv("XDG_CONFIG_HOME", root, 1);
    setenv("WLSET_NO_RELOAD", "1", 1);

    /* 1. Cursor size change + GTK theme sync */
    StyleRegistry sr;
    style_reg_init(&sr);
    if (!style_reg_set_cursor(&sr, sr.cur_cursor_theme, 32)) { fprintf(stderr, "e2e FAIL: set_cursor(32)\n"); goto fail; }
    if (!sr.cur_cursor_theme[0] || sr.cur_cursor_size != 32) { fprintf(stderr, "e2e FAIL: cursor state wiped\n"); goto fail; }
    snprintf(dst, sizeof(dst), "%s/mango/wlset.conf", root);
    if (!mango_cfg_validate_file(dst) || !file_contains(dst, "cursor_theme=Bibata-Modern-Ice") || !file_contains(dst, "cursor_size=32")) {
        fprintf(stderr, "e2e FAIL: wlset.conf cursor mismatch\n"); goto fail;
    }
    if (!style_reg_set_gtk_theme(&sr, "adw-gtk3-dark")) { fprintf(stderr, "e2e FAIL: set_gtk_theme\n"); goto fail; }
    snprintf(dst, sizeof(dst), "%s/gtk-3.0/settings.ini", root);
    if (!file_contains(dst, "gtk-theme-name=adw-gtk3-dark") || !file_contains(dst, "gtk-cursor-theme-size=32")) {
        fprintf(stderr, "e2e FAIL: gtk-3.0 sync mismatch\n"); goto fail;
    }
    snprintf(dst, sizeof(dst), "%s/gtk-4.0/settings.ini", root);
    if (!file_contains(dst, "gtk-theme-name=adw-gtk3-dark")) {
        fprintf(stderr, "e2e FAIL: gtk-4.0 sync mismatch\n"); goto fail;
    }

    /* 2. Theme switch + Accent + Radius + Border Width + fuzzel [main] preservation */
    if (!style_reg_apply_preset(&sr, 1)) { fprintf(stderr, "e2e FAIL: preset Void Ice\n"); goto fail; }
    if (!style_reg_set_radius(&sr, 16))  { fprintf(stderr, "e2e FAIL: set_radius 16\n"); goto fail; }
    if (!style_reg_set_border_width(&sr, 2)) { fprintf(stderr, "e2e FAIL: set_border_width 2\n"); goto fail; }
    snprintf(dst, sizeof(dst), "%s/fuzzel/fuzzel.ini", root);
    if (!file_contains(dst, "prompt=\"❯  \"") || !file_contains(dst, "placeholder=\"Search...\"") || !file_contains(dst, "radius=16")) {
        fprintf(stderr, "e2e FAIL: fuzzel.ini [main] corrupted or radius missing\n"); goto fail;
    }
    snprintf(dst, sizeof(dst), "%s/mango/wlset.conf", root);
    if (!mango_cfg_validate_file(dst) || !file_contains(dst, "urgent_color=0x93c5fdff") || !file_contains(dst, "border_radius=16")) {
        fprintf(stderr, "e2e FAIL: mango theme/radius sync\n"); goto fail;
    }
    MangoCfg mc;
    mango_cfg_load(&mc);
    mc.border_radius = 6;
    if (!mango_cfg_save_and_reload(&mc)) { fprintf(stderr, "e2e FAIL: wm custom radius\n"); goto fail; }
    if (!style_reg_apply_preset(&sr, 0)) { fprintf(stderr, "e2e FAIL: preset Void Rose\n"); goto fail; }
    mango_cfg_load(&mc);
    if (mc.border_radius != 6) { fprintf(stderr, "e2e FAIL: preset switch clobbered WM border_radius (%d)\n", mc.border_radius); goto fail; }

    /* 3. Empty XKB options & empty cursor_theme guard */
    mc.opt_grp[0] = '\0'; mc.opt_caps[0] = '\0'; mc.opt_lv3[0] = '\0'; mc.opt_extra[0] = '\0';
    mc.cursor_theme[0] = '\0';
    mc.layout_override = true;
    snprintf(mc.default_layout, sizeof(mc.default_layout), "tile");
    if (!mango_cfg_save_and_reload(&mc)) { fprintf(stderr, "e2e FAIL: empty xkb opts rejected by mango -p\n"); goto fail; }
    mango_cfg_load(&mc);
    if (mc.opt_grp[0] != '\0' || !mc.cursor_theme[0] || strcmp(mc.default_layout, "tile") != 0) {
        fprintf(stderr, "e2e FAIL: empty xkb/cursor roundtrip\n"); goto fail;
    }

    /* 4. Shortcuts */
    ShortcutStore ss;
    shortcuts_load(&ss);
    if (ss.n_binds < 5) { fprintf(stderr, "e2e FAIL: binds not loaded\n"); goto fail; }
    if (shortcuts_find_conflict(&ss, -1, ss.binds[0].mods, ss.binds[0].key) != 0) { fprintf(stderr, "e2e FAIL: conflict miss\n"); goto fail; }
    if (!shortcuts_update_mango_bind(&ss, 0, "SUPER+ALT", "F12")) { fprintf(stderr, "e2e FAIL: bind update\n"); goto fail; }
    if (!shortcuts_phone_add(&ss, "Test|Pipe", "SUPER+x\n")) { fprintf(stderr, "e2e FAIL: phone add\n"); goto fail; }
    if (!shortcuts_phone_move(&ss, ss.n_phone - 1, -1)) { fprintf(stderr, "e2e FAIL: phone move\n"); goto fail; }
    if (!shortcuts_phone_remove(&ss, ss.n_phone - 2)) { fprintf(stderr, "e2e FAIL: phone remove\n"); goto fail; }

    /* 5. Default Apps symlink preservation & Autostart deduplication */
    AppsState as;
    apps_state_load(&as);
    for (int i = 0; i < as.n_autostart; i++) {
        if (strstr(as.autostart[i].cmd, "dbus-update-activation") ||
            strstr(as.autostart[i].cmd, "polkit-wl") ||
            strstr(as.autostart[i].cmd, "wlnotify.service")) {
            fprintf(stderr, "e2e FAIL: plumbing/duplicate leaked into autostart: %s\n", as.autostart[i].cmd);
            goto fail;
        }
    }
    for (int i = 0; i < as.n_units; i++) {
        if (strcmp(as.units[i].unit, "pipewire-pulse.service") == 0) {
            fprintf(stderr, "e2e FAIL: pipewire-pulse.service should not be exposed in Background Services\n");
            goto fail;
        }
    }
    if (as.n_cats >= 3 && as.cats[0].n_cands > 0 && as.cats[2].n_cands > 0) {
        if (!apps_set_default(&as, 0, 0) || !apps_set_default(&as, 2, 0)) { fprintf(stderr, "e2e FAIL: apps_set_default\n"); goto fail; }
        struct stat lst;
        snprintf(dst, sizeof(dst), "%s/mimeapps.list", root);
        if (lstat(dst, &lst) != 0 || !S_ISLNK(lst.st_mode)) { fprintf(stderr, "e2e FAIL: mimeapps.list symlink broken!\n"); goto fail; }
        snprintf(dst, sizeof(dst), "%s/xdg-terminals.list", root);
        if (lstat(dst, &lst) != 0 || !S_ISLNK(lst.st_mode)) { fprintf(stderr, "e2e FAIL: xdg-terminals.list symlink broken!\n"); goto fail; }
    }
    if (as.n_autostart > 0) {
        bool was = as.autostart[0].enabled;
        if (!apps_toggle_autostart(&as, 0) || as.autostart[0].enabled == was) { fprintf(stderr, "e2e FAIL: autostart toggle\n"); goto fail; }
        apps_reload_autostart(&as);
        if (as.autostart[0].enabled == was) { fprintf(stderr, "e2e FAIL: autostart reload mismatch\n"); goto fail; }
    }

    /* 6. swayidle preset pipeline */
    SysSync *ssy = sys_sync_create();
    sys_sync_set_idle_presets(ssy, 1, 1);
    sys_sync_destroy(ssy);
    snprintf(dst, sizeof(dst), "%s/swayidle/config", root);
    if (!file_contains(dst, "wlopm --off") || !file_contains(dst, "systemctl suspend")) {
        fprintf(stderr, "e2e FAIL: swayidle pipeline incomplete\n"); goto fail;
    }

    /* 7. WirePlumber LHDC/AVRCP config write & roundtrip */
    {
        char wp_dir[PATH_MAX];
        snprintf(wp_dir, sizeof(wp_dir), "%s/wireplumber", root);
        mkdir(wp_dir, 0700);
        snprintf(wp_dir, sizeof(wp_dir), "%s/wireplumber/wireplumber.conf.d", root);
        mkdir(wp_dir, 0700);
        NetBtState nb;
        net_bt_init(&nb);
        if (!bt_save_lhdc_conf(&nb, 1, false)) { net_bt_destroy(&nb); fprintf(stderr, "e2e FAIL: bt_save_lhdc_conf\n"); goto fail; }
        net_bt_load_lhdc_conf(&nb);
        if (nb.lhdc_quality != 1 || nb.avrcp_hw_vol != false) { net_bt_destroy(&nb); fprintf(stderr, "e2e FAIL: lhdc roundtrip\n"); goto fail; }
        if (!bt_save_lhdc_conf(&nb, 0, true)) { net_bt_destroy(&nb); fprintf(stderr, "e2e FAIL: bt_save_lhdc_conf 2\n"); goto fail; }
        net_bt_load_lhdc_conf(&nb);
        if (nb.lhdc_quality != 0 || nb.avrcp_hw_vol != true) { net_bt_destroy(&nb); fprintf(stderr, "e2e FAIL: avrcp roundtrip\n"); goto fail; }
        net_bt_destroy(&nb);
    }

    if (saved_xdg[0]) setenv("XDG_CONFIG_HOME", saved_xdg, 1);
    else unsetenv("XDG_CONFIG_HOME");
    unsetenv("WLSET_NO_RELOAD");
    {
        char rmcmd[PATH_MAX + 32];
        snprintf(rmcmd, sizeof(rmcmd), "rm -rf '%s'", root);
        if (system(rmcmd) != 0) {}
    }
    return true;

fail:
    if (saved_xdg[0]) setenv("XDG_CONFIG_HOME", saved_xdg, 1);
    else unsetenv("XDG_CONFIG_HOME");
    unsetenv("WLSET_NO_RELOAD");
    {
        char rmcmd[PATH_MAX + 32];
        snprintf(rmcmd, sizeof(rmcmd), "rm -rf '%s'", root);
        if (system(rmcmd) != 0) {}
    }
    return false;
}

static int run_selftest(void) {
    App app;
    memset(&app, 0, sizeof(app));
    if (!renderer_init(&app.r)) return 1;
    app.sys = sys_sync_create();
    style_reg_init(&app.style);
    xkb_catalog_load(&app.xkb);
    mango_cfg_load(&app.mango);
    mango_cfg_query_live(&app.mango, &app.xkb);
    sync_style_and_mango(&app.style, &app.mango);
    displays_init(&app.disp);
    app.walls = wall_store_create();
    net_bt_init(&app.net_bt);
    app.eq = eq_ctrl_create();

    UiDeps deps = {
        .r = &app.r, .sys = app.sys, .style = &app.style,
        .mango = &app.mango, .xkb = &app.xkb, .disp = &app.disp,
        .walls = app.walls, .shortcuts = &app.shortcuts, .apps = &app.apps,
        .net_bt = &app.net_bt, .audio = &app.audio, .eq = app.eq, .phone = &app.phone,
        .win = NULL,
    };
    app.ui = ui_create(&deps, PAGE_OVERVIEW);

    /* Render every page & subtab offscreen — exercises lazy loading, EQ, and layout under ASan/UBSan */
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1180, 740);
    cairo_t *cr = cairo_create(s);
    for (int p = 0; p < PAGE_COUNT; p++) {
        ui_set_page(app.ui, (PageId)p, 0);
        ui_draw(app.ui, cr, 1180, 740);
        if (p == PAGE_APPEARANCE || p == PAGE_SHORTCUTS || p == PAGE_NETWORK || p == PAGE_APPS) {
            ui_set_page(app.ui, (PageId)p, 1);
            ui_draw(app.ui, cr, 1180, 740);
        }
        if (p == PAGE_SOUND) {
            ui_set_page(app.ui, PAGE_SOUND, 1);
            ui_draw(app.ui, cr, 1180, 740);
            ui_set_page(app.ui, PAGE_SOUND, 2);
            ui_draw(app.ui, cr, 1180, 740);
        }
    }
    ui_on_motion(app.ui, 100.0, 100.0);
    ui_on_key(app.ui, XKB_KEY_slash, "/", false, false, false);
    ui_on_key(app.ui, XKB_KEY_w, "w", false, false, false);
    ui_draw(app.ui, cr, 1180, 740);
    ui_on_key(app.ui, XKB_KEY_Escape, "", false, false, false);

    cairo_destroy(cr);
    cairo_surface_destroy(s);

    bool e2e_ok = run_e2e_config_tests();
    if (!e2e_ok) {
        fprintf(stderr, "wlset selftest FAIL: end-to-end config/sync verification failed\n");
        ui_destroy(app.ui);
        eq_ctrl_destroy(app.eq);
        net_bt_destroy(&app.net_bt);
        wall_store_destroy(app.walls);
        sys_sync_destroy(app.sys);
        renderer_destroy(&app.r);
        return 2;
    }

    printf("wlset selftest OK (e2e=PASS, layouts=%d, xkb=%d, outputs=%d, walls=%d, presets=%d, gtk=%d, binds=%d, phone=%d, autostart=%d, units=%d, eq_profs=%d)\n",
           app.mango.n_layouts, app.xkb.n_layouts, app.disp.n_outputs,
           wall_store_count(app.walls), app.style.n_presets, app.style.n_gtk_themes,
           app.shortcuts.n_binds, app.shortcuts.n_phone,
           app.apps.n_autostart, app.apps.n_units, eq_ctrl_prof_count(app.eq));

    ui_destroy(app.ui);
    eq_ctrl_destroy(app.eq);
    net_bt_destroy(&app.net_bt);
    wall_store_destroy(app.walls);
    sys_sync_destroy(app.sys);
    renderer_destroy(&app.r);
    return 0;
}

static int run_render_audit(const char *dir) {
    App app;
    memset(&app, 0, sizeof(app));
    if (!renderer_init(&app.r)) return 1;
    app.sys = sys_sync_create();
    style_reg_init(&app.style);
    xkb_catalog_load(&app.xkb);
    mango_cfg_load(&app.mango);
    mango_cfg_query_live(&app.mango, &app.xkb);
    sync_style_and_mango(&app.style, &app.mango);
    displays_init(&app.disp);
    app.walls = wall_store_create();
    net_bt_init(&app.net_bt);
    app.eq = eq_ctrl_create();

    int n_warm = wall_store_count(app.walls) < 16 ? wall_store_count(app.walls) : 16;
    for (int i = 0; i < n_warm; i++) wall_store_get_thumb(app.walls, i);
    struct pollfd pf = { .fd = wall_store_get_fd(app.walls), .events = POLLIN };
    for (int tries = 0; tries < 25; tries++) {
        if (poll(&pf, 1, 80) > 0) wall_store_drain_ready(app.walls);
        int loaded = 0;
        for (int i = 0; i < n_warm; i++) {
            const WallItem *it = wall_store_item(app.walls, i);
            if (it && (it->surf || it->thumb_failed)) loaded++;
        }
        if (loaded >= n_warm) break;
    }

    UiDeps deps = {
        .r = &app.r, .sys = app.sys, .style = &app.style,
        .mango = &app.mango, .xkb = &app.xkb, .disp = &app.disp,
        .walls = app.walls, .shortcuts = &app.shortcuts, .apps = &app.apps,
        .net_bt = &app.net_bt, .audio = &app.audio, .eq = app.eq, .phone = &app.phone,
        .win = NULL,
    };
    app.ui = ui_create(&deps, PAGE_OVERVIEW);

    const struct { PageId p; int sub; const char *name; } shots[] = {
        { PAGE_OVERVIEW,      0, "audit_wlset_01_overview.png" },
        { PAGE_DISPLAYS,      0, "audit_wlset_02_displays.png" },
        { PAGE_WALLPAPER,     0, "audit_wlset_03_wallpaper.png" },
        { PAGE_APPEARANCE,    0, "audit_wlset_04_appearance_theme.png" },
        { PAGE_APPEARANCE,    1, "audit_wlset_05_appearance_style.png" },
        { PAGE_WM,            0, "audit_wlset_06_wm.png" },
        { PAGE_INPUT,         0, "audit_wlset_07_input.png" },
        { PAGE_KEYBOARD,      0, "audit_wlset_08_keyboard.png" },
        { PAGE_SHORTCUTS,     0, "audit_wlset_09_shortcuts.png" },
        { PAGE_SHORTCUTS,     1, "audit_wlset_10_shortcuts_phone.png" },
        { PAGE_NETWORK,       0, "audit_wlset_11_network_wifi.png" },
        { PAGE_NETWORK,       1, "audit_wlset_12_network_vpn.png" },
        { PAGE_BLUETOOTH,     0, "audit_wlset_13_bluetooth.png" },
        { PAGE_SOUND,         0, "audit_wlset_14_sound_devices.png" },
        { PAGE_SOUND,         1, "audit_wlset_15_sound_routing.png" },
        { PAGE_SOUND,         2, "audit_wlset_16_sound_eq.png" },
        { PAGE_PHONE,         0, "audit_wlset_17_phone.png" },
        { PAGE_POWER,         0, "audit_wlset_18_power.png" },
        { PAGE_NOTIFICATIONS, 0, "audit_wlset_19_notifications.png" },
        { PAGE_APPS,          0, "audit_wlset_20_apps_default.png" },
        { PAGE_APPS,          1, "audit_wlset_21_apps_autostart.png" },
        { PAGE_SYSTEM,        0, "audit_wlset_22_system.png" },
    };

    double sc = 2.0;
    int lw = 1180, lh = 740;
    for (int i = 0; i < (int)(sizeof(shots) / sizeof(shots[0])); i++) {
        cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)(lw * sc), (int)(lh * sc));
        cairo_t *cr = cairo_create(s);
        cairo_scale(cr, sc, sc);
        ui_set_page(app.ui, shots[i].p, shots[i].sub);
        ui_draw(app.ui, cr, lw, lh);
        char out[PATH_MAX];
        snprintf(out, sizeof(out), "%s/%s", dir, shots[i].name);
        cairo_surface_write_to_png(s, out);
        printf("Rendered %s\n", out);
        cairo_destroy(cr);
        cairo_surface_destroy(s);
    }

    ui_destroy(app.ui);
    eq_ctrl_destroy(app.eq);
    net_bt_destroy(&app.net_bt);
    wall_store_destroy(app.walls);
    sys_sync_destroy(app.sys);
    renderer_destroy(&app.r);
    return 0;
}

int main(int argc, char **argv) {
    PageId init_page = PAGE_OVERVIEW;
    int init_sub = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--selftest") == 0) return run_selftest();
        if (strcmp(argv[i], "--render-audit") == 0 && i + 1 < argc) return run_render_audit(argv[i + 1]);
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: wlset [overview|displays|wallpaper|appearance|lock|wm|input|keyboard|shortcuts|network|vpn|bluetooth|sound|eq|phone|power|notifications|apps|autostart|system]\n");
            return 0;
        }
        init_page = ui_parse_page_arg(argv[i]);
        if (strcasecmp(argv[i], "lock") == 0 || strcasecmp(argv[i], "style") == 0 ||
            strcasecmp(argv[i], "vpn") == 0 || strcasecmp(argv[i], "autostart") == 0) init_sub = 1;
        else if (strcasecmp(argv[i], "eq") == 0 || strcasecmp(argv[i], "equalizer") == 0) init_sub = 2;
    }

    App app;
    memset(&app, 0, sizeof(app));
    app.confirm_tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    app.pair_tfd    = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);

    if (!renderer_init(&app.r)) return 1;
    app.sys = sys_sync_create();
    style_reg_init(&app.style);
    xkb_catalog_load(&app.xkb);
    mango_cfg_load(&app.mango);
    mango_cfg_query_live(&app.mango, &app.xkb);
    sync_style_and_mango(&app.style, &app.mango);
    displays_init(&app.disp);
    app.walls = wall_store_create();
    net_bt_init(&app.net_bt);
    app.eq = eq_ctrl_create();

    /* Heavy pages (shortcuts, apps, net_bt, audio, eq, phone) lazy-load on first visit for instant startup */
    WlWinCallbacks wcb = {
        .on_draw            = cb_draw,
        .on_motion          = cb_motion,
        .on_leave           = cb_leave,
        .on_button          = cb_button,
        .on_scroll          = cb_scroll,
        .on_key             = cb_key,
        .on_kbd_layout      = cb_kbd_layout,
        .on_outputs_changed = cb_outputs,
    };
    app.win = wl_win_create("wlset", "Settings", 1180, 740, &wcb, &app);
    if (!app.win) {
        fprintf(stderr, "wlset: failed to connect to Wayland display\n");
        eq_ctrl_destroy(app.eq);
        net_bt_destroy(&app.net_bt);
        wall_store_destroy(app.walls);
        sys_sync_destroy(app.sys);
        renderer_destroy(&app.r);
        if (app.confirm_tfd >= 0) close(app.confirm_tfd);
        if (app.pair_tfd >= 0) close(app.pair_tfd);
        return 1;
    }

    UiDeps deps = {
        .r = &app.r, .sys = app.sys, .style = &app.style,
        .mango = &app.mango, .xkb = &app.xkb, .disp = &app.disp,
        .walls = app.walls, .shortcuts = &app.shortcuts, .apps = &app.apps,
        .net_bt = &app.net_bt, .audio = &app.audio, .eq = app.eq, .phone = &app.phone,
        .win = app.win,
        .on_confirm_timer = arm_confirm_timer,
        .on_pair_timer    = arm_pair_timer,
        .timer_ud         = &app,
    };
    app.ui = ui_create(&deps, init_page);
    if (init_sub > 0) ui_set_page(app.ui, init_page, init_sub);

    /* Zero-polling poll(-1) event loop across Wayland, udev, D-Bus, inotify, async net/bt & timers */
    while (wl_win_is_open(app.win)) {
        wl_win_maybe_render(app.win);
        wl_win_flush(app.win);

        enum { FD_WL, FD_REP, FD_WALL, FD_UDEV, FD_SBUS, FD_UBUS, FD_INO, FD_SIG, FD_CONF, FD_PAIR, FD_NETBT, FD_N };
        struct pollfd fds[FD_N] = {
            [FD_WL]    = { .fd = wl_win_get_fd(app.win),         .events = POLLIN },
            [FD_REP]   = { .fd = wl_win_get_repeat_fd(app.win),  .events = POLLIN },
            [FD_WALL]  = { .fd = wall_store_get_fd(app.walls),   .events = POLLIN },
            [FD_UDEV]  = { .fd = sys_sync_udev_fd(app.sys),      .events = POLLIN },
            [FD_SBUS]  = { .fd = sys_sync_sysbus_fd(app.sys),    .events = POLLIN },
            [FD_UBUS]  = { .fd = sys_sync_sessbus_fd(app.sys),   .events = POLLIN },
            [FD_INO]   = { .fd = sys_sync_inotify_fd(app.sys),   .events = POLLIN },
            [FD_SIG]   = { .fd = sys_sync_sig_fd(app.sys),       .events = POLLIN },
            [FD_CONF]  = { .fd = app.confirm_tfd,                .events = POLLIN },
            [FD_PAIR]  = { .fd = app.pair_tfd,                   .events = POLLIN },
            [FD_NETBT] = { .fd = net_bt_get_fd(&app.net_bt),     .events = POLLIN },
        };

        int pr = poll(fds, FD_N, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        unsigned ev = SYS_EV_NONE;
        if (fds[FD_WL].revents & POLLIN) {
            if (!wl_win_dispatch(app.win)) break;
        }
        if (fds[FD_WL].revents & (POLLERR | POLLHUP)) break;

        if (fds[FD_REP].revents & POLLIN) wl_win_handle_repeat(app.win);
        if (fds[FD_WALL].revents & POLLIN) {
            if (wall_store_drain_ready(app.walls)) wl_win_request_redraw(app.win);
        }
        if (fds[FD_UDEV].revents & POLLIN) ev |= sys_sync_on_udev(app.sys);
        if (fds[FD_SBUS].revents & POLLIN) ev |= sys_sync_on_sysbus(app.sys);
        if (fds[FD_UBUS].revents & POLLIN) ev |= sys_sync_on_sessbus(app.sys);
        if (fds[FD_INO].revents & POLLIN)  ev |= sys_sync_on_inotify(app.sys);
        if (fds[FD_SIG].revents & POLLIN)  ev |= sys_sync_on_sig(app.sys);
        if (fds[FD_CONF].revents & POLLIN) {
            uint64_t exp = 0;
            if (read(app.confirm_tfd, &exp, sizeof(exp)) > 0) ui_on_confirm_tick(app.ui);
        }
        if (fds[FD_PAIR].revents & POLLIN) {
            uint64_t exp = 0;
            if (read(app.pair_tfd, &exp, sizeof(exp)) > 0) ui_on_phone_tick(app.ui);
        }
        if (fds[FD_NETBT].revents & POLLIN) {
            bool audio_dirty = false;
            if (net_bt_drain_done(&app.net_bt, &audio_dirty)) {
                PageId cur = ui_current_page(app.ui);
                if (cur == PAGE_NETWORK) {
                    if (ui_current_subtab(app.ui) == 0) net_bt_refresh_wifi(&app.net_bt);
                    else net_bt_refresh_vpn(&app.net_bt);
                } else if (cur == PAGE_BLUETOOTH) {
                    net_bt_refresh_bt(&app.net_bt);
                }
                if (audio_dirty && (cur == PAGE_BLUETOOTH || cur == PAGE_SOUND)) {
                    audio_cfg_refresh(&app.audio);
                }
            }
            ui_on_net_bt_event(app.ui);
        }

        if (ev & SYS_EV_QUIT) break;
        if (ev & SYS_EV_THEME) ui_on_theme_reloaded(app.ui);
        if (ev & SYS_EV_LOCK) { style_reg_reload(&app.style); wl_win_request_redraw(app.win); }
        if (ev & SYS_EV_WALLPAPER) { wall_store_refresh_active(app.walls); wl_win_request_redraw(app.win); }
        if (ev & SYS_EV_WLSET_CFG) {
            mango_cfg_load(&app.mango);
            mango_cfg_query_live(&app.mango, &app.xkb);
            sync_style_and_mango(&app.style, &app.mango);
            wl_win_request_redraw(app.win);
        }
        if (ev & SYS_EV_MANGO_MAIN) {
            mango_cfg_load(&app.mango);
            mango_cfg_query_live(&app.mango, &app.xkb);
            sync_style_and_mango(&app.style, &app.mango);
            if (app.shortcuts.loaded) shortcuts_load(&app.shortcuts);
            if (app.apps.loaded) apps_reload_autostart(&app.apps);
            wl_win_request_redraw(app.win);
        }
        if (ev & SYS_EV_PHONE_CFG) {
            if (app.shortcuts.loaded) shortcuts_load(&app.shortcuts);
            wl_win_request_redraw(app.win);
        }
        if (ev & SYS_EV_NET) {
            if (app.net_bt.loaded && ui_current_page(app.ui) == PAGE_NETWORK) {
                if (ui_current_subtab(app.ui) == 0) net_bt_refresh_wifi(&app.net_bt);
                else net_bt_refresh_vpn(&app.net_bt);
            }
            wl_win_request_redraw(app.win);
        }
        if (ev & SYS_EV_BT) {
            if (app.net_bt.loaded && ui_current_page(app.ui) == PAGE_BLUETOOTH) {
                net_bt_refresh_bt(&app.net_bt);
            }
            wl_win_request_redraw(app.win);
        }
        if (ev & SYS_EV_NOTIF) {
            if (ui_current_page(app.ui) == PAGE_NOTIFICATIONS) {
                sys_sync_refresh_notif_history(app.sys);
            }
            wl_win_request_redraw(app.win);
        }
        if (ev & (SYS_EV_POWER | SYS_EV_SWAYIDLE)) {
            wl_win_request_redraw(app.win);
        }
    }

    ui_destroy(app.ui);
    wl_win_destroy(app.win);
    eq_ctrl_destroy(app.eq);
    net_bt_destroy(&app.net_bt);
    wall_store_destroy(app.walls);
    sys_sync_destroy(app.sys);
    renderer_destroy(&app.r);
    if (app.confirm_tfd >= 0) close(app.confirm_tfd);
    if (app.pair_tfd >= 0) close(app.pair_tfd);
    return 0;
}
