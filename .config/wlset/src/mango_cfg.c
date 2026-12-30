#define _GNU_SOURCE
#include "mango_cfg.h"
#include "util.h"
#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <yyjson.h>

static void mango_dir(char *out, size_t sz) {
    util_cfg_path(out, sz, "mango");
}

void xkb_catalog_load(XkbCatalog *cat) {
    memset(cat, 0, sizeof(*cat));
    FILE *f = fopen("/usr/share/X11/xkb/rules/evdev.lst", "r");
    if (!f) {
        /* Fallback minimal set */
        snprintf(cat->layouts[0].code, 32, "br"); snprintf(cat->layouts[0].desc, 96, "Portuguese (Brazil)");
        snprintf(cat->layouts[1].code, 32, "us"); snprintf(cat->layouts[1].desc, 96, "English (US)");
        cat->n_layouts = 2;
        snprintf(cat->models[0].code, 32, "abnt2"); snprintf(cat->models[0].desc, 96, "Brazilian ABNT2");
        snprintf(cat->models[1].code, 32, "pc105"); snprintf(cat->models[1].desc, 96, "Generic 105-key PC");
        cat->n_models = 2;
        return;
    }

    int sec = 0; /* 1=model, 2=layout */
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '!') {
            if (strstr(line, "! model")) sec = 1;
            else if (strstr(line, "! layout")) sec = 2;
            else sec = 0;
            continue;
        }
        if (sec == 0) continue;
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) continue;
        char *sp = p;
        while (*sp && !isspace((unsigned char)*sp)) sp++;
        if (!*sp) continue;
        *sp = '\0';
        char *desc = sp + 1;
        util_trim_ws(desc);
        if (!*desc) continue;

        if (sec == 1 && cat->n_models < 128) {
            snprintf(cat->models[cat->n_models].code, 32, "%.31s", p);
            snprintf(cat->models[cat->n_models].desc, 96, "%.95s", desc);
            cat->n_models++;
        } else if (sec == 2 && cat->n_layouts < MAX_XKB_ENTRIES) {
            snprintf(cat->layouts[cat->n_layouts].code, 32, "%.31s", p);
            snprintf(cat->layouts[cat->n_layouts].desc, 96, "%.95s", desc);
            cat->n_layouts++;
        }
    }
    fclose(f);
}

const char *xkb_catalog_lookup_layout(const XkbCatalog *cat, const char *code) {
    if (!code || !*code) return "";
    if (cat) {
        for (int i = 0; i < cat->n_layouts; i++) {
            if (strcmp(cat->layouts[i].code, code) == 0) return cat->layouts[i].desc;
        }
    }
    if (strcmp(code, "br") == 0) return "Portuguese (Brazil)";
    if (strcmp(code, "us") == 0) return "English (US)";
    return code;
}

void mango_cfg_defaults(MangoCfg *c) {
    memset(c, 0, sizeof(*c));
    c->mouse_accel_speed = 0.0;
    c->mouse_accel_profile = 2; /* Adaptive */
    c->mouse_natural_scrolling = false;
    c->mouse_left_handed = false;
    c->mouse_middle_emulation = false;
    c->mouse_scroll_method = 0;

    c->disable_trackpad = false;
    c->trackpad_accel_speed = 0.0;
    c->trackpad_accel_profile = 2; /* Adaptive */
    c->trackpad_scroll_factor = 1.0;
    c->trackpad_natural_scrolling = true;
    c->tap_to_click = true;
    c->tap_and_drag = true;
    c->drag_lock = false;
    c->trackpad_disable_while_typing = true;
    c->trackpad_left_handed = false;
    c->trackpad_click_method = 2; /* Clickfinger */
    c->trackpad_scroll_method = 1; /* Two-Finger */

    snprintf(c->cursor_theme, sizeof(c->cursor_theme), "Bibata-Modern-Ice");
    c->cursor_size = 24;
    c->cursor_hide_on_keypress = false;
    c->cursor_hide_timeout = 0;

    c->repeat_rate = 33;
    c->repeat_delay = 250;
    c->numlock_on = false;
    snprintf(c->xkb_model, sizeof(c->xkb_model), "abnt2");
    c->n_layouts = 2;
    snprintf(c->layouts[0].code, 24, "br");
    snprintf(c->layouts[0].label, 96, "Portuguese (Brazil)");
    snprintf(c->layouts[1].code, 24, "us");
    snprintf(c->layouts[1].label, 96, "English (US)");
    snprintf(c->opt_grp, sizeof(c->opt_grp), "grp:menu_toggle");
    c->opt_caps[0] = '\0';
    c->opt_lv3[0] = '\0';
    c->opt_extra[0] = '\0';

    c->xwayland_ignore_scale = true;

    snprintf(c->default_layout, sizeof(c->default_layout), "dwindle");
    c->layout_override = false;
    c->gap_inner = 6;
    c->gap_outer = 6;
    c->smart_gaps = false;
    c->border_px = 2;
    c->no_border_when_single = false;
    c->no_radius_when_single = false;
    c->sloppy_focus = true;
    c->warp_cursor = false;
    c->focus_cross_monitor = false;
    c->focus_on_activate = true;
    c->enable_floating_snap = false;
    c->drag_tile_to_tile = true;
    c->idle_inhibit_fullscreen = true;
    c->animations = true;
    c->layer_animations = true;
    snprintf(c->anim_type_open, sizeof(c->anim_type_open), "zoom");
    snprintf(c->anim_type_close, sizeof(c->anim_type_close), "zoom");
    c->anim_dur_open = 130;
    c->anim_dur_close = 130;
    c->anim_dur_move = 140;
    c->anim_dur_tag = 220;

    snprintf(c->root_color, sizeof(c->root_color), "0x09090bff");
    snprintf(c->border_color, sizeof(c->border_color), "0x27272aff");
    snprintf(c->focus_color, sizeof(c->focus_color), "0xe4e4e7ff");
    snprintf(c->urgent_color, sizeof(c->urgent_color), "0xf472b6ff");
    c->border_radius = 10;
}

static void parse_layouts(MangoCfg *c, const char *val) {
    c->n_layouts = 0;
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", val);
    char *save = NULL;
    for (char *tok = strtok_r(tmp, ",", &save); tok && c->n_layouts < MAX_KBD_LAYOUTS; tok = strtok_r(NULL, ",", &save)) {
        util_trim_ws(tok);
        if (!*tok) continue;
        snprintf(c->layouts[c->n_layouts].code, 24, "%s", tok);
        c->layouts[c->n_layouts].variant[0] = '\0';
        snprintf(c->layouts[c->n_layouts].label, 96, "%s", xkb_catalog_lookup_layout(NULL, tok));
        c->n_layouts++;
    }
    if (c->n_layouts == 0) {
        c->n_layouts = 1;
        snprintf(c->layouts[0].code, 24, "us");
        snprintf(c->layouts[0].label, 96, "English (US)");
    }
}

static void parse_variants(MangoCfg *c, const char *val) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", val);
    int idx = 0;
    char *p = tmp;
    while (p && idx < c->n_layouts) {
        char *comma = strchr(p, ',');
        if (comma) *comma = '\0';
        util_trim_ws(p);
        snprintf(c->layouts[idx].variant, 48, "%.47s", p);
        idx++;
        p = comma ? comma + 1 : NULL;
    }
}

static void parse_options(MangoCfg *c, const char *val) {
    c->opt_grp[0] = '\0';
    c->opt_caps[0] = '\0';
    c->opt_lv3[0] = '\0';
    c->opt_extra[0] = '\0';
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", val);
    char *save = NULL;
    for (char *tok = strtok_r(tmp, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        util_trim_ws(tok);
        if (!*tok) continue;
        if (strncmp(tok, "grp:", 4) == 0) snprintf(c->opt_grp, sizeof(c->opt_grp), "%s", tok);
        else if (strncmp(tok, "caps:", 5) == 0) snprintf(c->opt_caps, sizeof(c->opt_caps), "%s", tok);
        else if (strncmp(tok, "lv3:", 4) == 0) snprintf(c->opt_lv3, sizeof(c->opt_lv3), "%s", tok);
        else {
            size_t cur = strlen(c->opt_extra);
            snprintf(c->opt_extra + cur, sizeof(c->opt_extra) - cur, "%s%s", cur ? "," : "", tok);
        }
    }
}

static int parse_accel_profile(const char *v) {
    if (strcmp(v, "0") == 0 || strcasecmp(v, "none") == 0) return 0;
    if (strcmp(v, "1") == 0 || strcasecmp(v, "flat") == 0) return 1;
    return 2;
}

static void apply_conf_file(MangoCfg *c, const char *path, bool is_override) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '#' || !*p) continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = p, *v = eq + 1;
        util_trim_ws(k);
        util_trim_ws(v);

        if (strcmp(k, "mouse_accel_speed") == 0) c->mouse_accel_speed = atof(v);
        else if (strcmp(k, "mouse_accel_profile") == 0) c->mouse_accel_profile = parse_accel_profile(v);
        else if (strcmp(k, "mouse_natural_scrolling") == 0) c->mouse_natural_scrolling = atoi(v) != 0;
        else if (strcmp(k, "mouse_left_handed") == 0) c->mouse_left_handed = atoi(v) != 0;
        else if (strcmp(k, "mouse_middle_button_emulation") == 0) c->mouse_middle_emulation = atoi(v) != 0;
        else if (strcmp(k, "mouse_scroll_method") == 0) c->mouse_scroll_method = atoi(v);
        else if (strcmp(k, "disable_trackpad") == 0) c->disable_trackpad = atoi(v) != 0;
        else if (strcmp(k, "trackpad_accel_speed") == 0) c->trackpad_accel_speed = atof(v);
        else if (strcmp(k, "trackpad_accel_profile") == 0) c->trackpad_accel_profile = parse_accel_profile(v);
        else if (strcmp(k, "trackpad_scroll_factor") == 0) { double sf = atof(v); if (sf > 0.05) c->trackpad_scroll_factor = sf; }
        else if (strcmp(k, "trackpad_natural_scrolling") == 0) c->trackpad_natural_scrolling = atoi(v) != 0;
        else if (strcmp(k, "tap_to_click") == 0) c->tap_to_click = atoi(v) != 0;
        else if (strcmp(k, "tap_and_drag") == 0) c->tap_and_drag = atoi(v) != 0;
        else if (strcmp(k, "drag_lock") == 0) c->drag_lock = atoi(v) != 0;
        else if (strcmp(k, "trackpad_disable_while_typing") == 0) c->trackpad_disable_while_typing = atoi(v) != 0;
        else if (strcmp(k, "trackpad_left_handed") == 0) c->trackpad_left_handed = atoi(v) != 0;
        else if (strcmp(k, "trackpad_click_method") == 0) c->trackpad_click_method = atoi(v);
        else if (strcmp(k, "trackpad_scroll_method") == 0) c->trackpad_scroll_method = atoi(v);
        else if (strcmp(k, "cursor_theme") == 0) { if (v[0]) snprintf(c->cursor_theme, sizeof(c->cursor_theme), "%s", v); }
        else if (strcmp(k, "cursor_size") == 0) { int cs = atoi(v); if (cs >= 12 && cs <= 64) c->cursor_size = cs; }
        else if (strcmp(k, "cursor_hide_on_keypress") == 0) c->cursor_hide_on_keypress = atoi(v) != 0;
        else if (strcmp(k, "cursor_hide_timeout") == 0) c->cursor_hide_timeout = atoi(v);
        else if (strcmp(k, "repeat_rate") == 0) { int rr = atoi(v); if (rr >= 5 && rr <= 120) c->repeat_rate = rr; }
        else if (strcmp(k, "repeat_delay") == 0) { int rd = atoi(v); if (rd >= 50 && rd <= 2000) c->repeat_delay = rd; }
        else if (strcmp(k, "numlock_on") == 0) c->numlock_on = atoi(v) != 0;
        else if (strcmp(k, "xkb_rules_model") == 0) snprintf(c->xkb_model, sizeof(c->xkb_model), "%s", v);
        else if (strcmp(k, "xkb_rules_layout") == 0) parse_layouts(c, v);
        else if (strcmp(k, "xkb_rules_variant") == 0) parse_variants(c, v);
        else if (strcmp(k, "xkb_rules_options") == 0) parse_options(c, v);
        else if (strcmp(k, "xwayland_ignore_scale") == 0) c->xwayland_ignore_scale = atoi(v) != 0;
        else if (strcmp(k, "gap_inner_horizontal") == 0) c->gap_inner = atoi(v);
        else if (strcmp(k, "gap_outer_horizontal") == 0) c->gap_outer = atoi(v);
        else if (strcmp(k, "smart_gaps") == 0) c->smart_gaps = atoi(v) != 0;
        else if (strcmp(k, "border_px") == 0) c->border_px = atoi(v);
        else if (strcmp(k, "no_border_when_single") == 0) c->no_border_when_single = atoi(v) != 0;
        else if (strcmp(k, "no_radius_when_single") == 0) c->no_radius_when_single = atoi(v) != 0;
        else if (strcmp(k, "sloppy_focus") == 0) c->sloppy_focus = atoi(v) != 0;
        else if (strcmp(k, "warp_cursor") == 0) c->warp_cursor = atoi(v) != 0;
        else if (strcmp(k, "focus_cross_monitor") == 0) c->focus_cross_monitor = atoi(v) != 0;
        else if (strcmp(k, "focus_on_activate") == 0) c->focus_on_activate = atoi(v) != 0;
        else if (strcmp(k, "enable_floating_snap") == 0) c->enable_floating_snap = atoi(v) != 0;
        else if (strcmp(k, "drag_tile_to_tile") == 0) c->drag_tile_to_tile = atoi(v) != 0;
        else if (strcmp(k, "idle_inhibit_when_fullscreen") == 0) c->idle_inhibit_fullscreen = atoi(v) != 0;
        else if (strcmp(k, "animations") == 0) c->animations = atoi(v) != 0;
        else if (strcmp(k, "layer_animations") == 0) c->layer_animations = atoi(v) != 0;
        else if (strcmp(k, "animation_type_open") == 0) snprintf(c->anim_type_open, sizeof(c->anim_type_open), "%.15s", v);
        else if (strcmp(k, "animation_type_close") == 0) snprintf(c->anim_type_close, sizeof(c->anim_type_close), "%.15s", v);
        else if (strcmp(k, "animation_duration_open") == 0) c->anim_dur_open = atoi(v);
        else if (strcmp(k, "animation_duration_close") == 0) c->anim_dur_close = atoi(v);
        else if (strcmp(k, "animation_duration_move") == 0) c->anim_dur_move = atoi(v);
        else if (strcmp(k, "animation_duration_tag") == 0) c->anim_dur_tag = atoi(v);
        else if (strcmp(k, "tag_rule") == 0) {
            const char *ln = strstr(v, "layout_name:");
            if (ln) {
                ln += 12;
                char tmp[32];
                size_t j = 0;
                while (ln[j] && ln[j] != ',' && !isspace((unsigned char)ln[j]) && j < 31) {
                    tmp[j] = ln[j];
                    j++;
                }
                tmp[j] = '\0';
                if (tmp[0]) {
                    snprintf(c->default_layout, sizeof(c->default_layout), "%s", tmp);
                    if (is_override) c->layout_override = true;
                }
            }
        }
        else if (strcmp(k, "root_color") == 0) { snprintf(c->root_color, sizeof(c->root_color), "%.15s", v); if (is_override) c->has_theme_override = true; }
        else if (strcmp(k, "border_color") == 0) { snprintf(c->border_color, sizeof(c->border_color), "%s", v); if (is_override) c->has_theme_override = true; }
        else if (strcmp(k, "focus_color") == 0) { snprintf(c->focus_color, sizeof(c->focus_color), "%s", v); if (is_override) c->has_theme_override = true; }
        else if (strcmp(k, "urgent_color") == 0) { snprintf(c->urgent_color, sizeof(c->urgent_color), "%s", v); if (is_override) c->has_theme_override = true; }
        else if (strcmp(k, "border_radius") == 0) { c->border_radius = atoi(v); if (is_override) c->has_theme_override = true; }
    }
    fclose(f);
}

void mango_cfg_load(MangoCfg *c) {
    mango_cfg_defaults(c);
    char dir[PATH_MAX], p1[PATH_MAX], p2[PATH_MAX];
    mango_dir(dir, sizeof(dir));
    snprintf(p1, sizeof(p1), "%.3900s/config.conf", dir);
    snprintf(p2, sizeof(p2), "%.3900s/wlset.conf", dir);
    apply_conf_file(c, p1, false);
    apply_conf_file(c, p2, true);
}

void mango_cfg_query_live(MangoCfg *c, const XkbCatalog *cat) {
    if (!c) return;
    for (int i = 0; i < c->n_layouts; i++) {
        snprintf(c->layouts[i].label, 96, "%s", xkb_catalog_lookup_layout(cat, c->layouts[i].code));
    }

    char *av_kl[] = { "mmsg", "get", "keyboardlayout", NULL };
    char *kl = util_run_capture_argv(av_kl);
    if (kl) {
        yyjson_doc *doc = yyjson_read(kl, strlen(kl), 0);
        if (doc) {
            yyjson_val *root = yyjson_doc_get_root(doc);
            yyjson_val *lv = yyjson_obj_get(root, "layout");
            const char *ls = yyjson_get_str(lv);
            if (ls && *ls) {
                snprintf(c->active_kbd_name, sizeof(c->active_kbd_name), "%s", ls);
                c->active_kbd_idx = 0;
                for (int i = 0; i < c->n_layouts; i++) {
                    if (strcasecmp(c->layouts[i].label, ls) == 0 ||
                        strcasestr(ls, c->layouts[i].label) != NULL ||
                        strcasestr(c->layouts[i].label, ls) != NULL) {
                        c->active_kbd_idx = i;
                        break;
                    }
                }
            }
            yyjson_doc_free(doc);
        }
        free(kl);
    }

    c->n_devices = 0;
    char *av_dv[] = { "mmsg", "get", "all-devices", NULL };
    char *dv = util_run_capture_argv(av_dv);
    if (dv) {
        yyjson_doc *doc = yyjson_read(dv, strlen(dv), 0);
        if (doc) {
            yyjson_val *root = yyjson_doc_get_root(doc);
            yyjson_val *arr = yyjson_obj_get(root, "devices");
            if (yyjson_is_arr(arr)) {
                size_t idx, max;
                yyjson_val *item;
                yyjson_arr_foreach(arr, idx, max, item) {
                    if (c->n_devices >= MAX_INPUT_DEVICES) break;
                    const char *name = yyjson_get_str(yyjson_obj_get(item, "name"));
                    yyjson_val *types = yyjson_obj_get(item, "types");
                    if (!name || !yyjson_is_arr(types)) continue;
                    bool ptr = false, tp = false, kbd = false;
                    size_t ti, tmax;
                    yyjson_val *tv;
                    yyjson_arr_foreach(types, ti, tmax, tv) {
                        const char *ts = yyjson_get_str(tv);
                        if (!ts) continue;
                        if (strcmp(ts, "pointer") == 0) ptr = true;
                        else if (strcmp(ts, "trackpad") == 0) tp = true;
                        else if (strcmp(ts, "keyboard") == 0) kbd = true;
                    }
                    if (!ptr && !tp) continue;
                    InputDeviceInfo *di = &c->devices[c->n_devices++];
                    snprintf(di->name, sizeof(di->name), "%s", name);
                    di->is_pointer = ptr;
                    di->is_trackpad = tp;
                    di->is_keyboard = kbd;
                }
            }
            yyjson_doc_free(doc);
        }
        free(dv);
    }
}

bool mango_cfg_ensure_source_line(void) {
    char dir[PATH_MAX], cfg[PATH_MAX];
    mango_dir(dir, sizeof(dir));
    snprintf(cfg, sizeof(cfg), "%.3900s/config.conf", dir);
    FILE *f = fopen(cfg, "r");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > 1024 * 1024) { fclose(f); return false; }
    char *buf = malloc((size_t)sz + 128);
    if (!buf) { fclose(f); return false; }
    size_t nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nr] = '\0';

    if (strstr(buf, "source_optional=~/.config/mango/wlset.conf") != NULL) {
        free(buf);
        return true;
    }

    const char *add = "\n# Machine-managed overrides written by wlset\nsource_optional=~/.config/mango/wlset.conf\n";
    memcpy(buf + nr, add, strlen(add) + 1);
    bool ok = util_write_atomic(cfg, buf, nr + strlen(add));
    free(buf);
    return ok;
}

static void run_mmsg_wait(const char *arg1, const char *arg2) {
    char *av[] = { "mmsg", (char *)arg1, (char *)arg2, NULL };
    util_run_wait_rc(av);
}

bool mango_cfg_save_and_reload(const MangoCfg *c) {
    if (!c) return false;
    char dir[PATH_MAX], path[PATH_MAX];
    mango_dir(dir, sizeof(dir));
    mkdir(dir, 0755);
    mango_cfg_ensure_source_line();
    snprintf(path, sizeof(path), "%.3900s/wlset.conf", dir);

    char lay_s[256] = {0}, var_s[256] = {0}, opt_s[256] = {0};
    bool any_var = false;
    for (int i = 0; i < c->n_layouts; i++) {
        if (i > 0) strncat(lay_s, ",", sizeof(lay_s) - strlen(lay_s) - 1);
        strncat(lay_s, c->layouts[i].code, sizeof(lay_s) - strlen(lay_s) - 1);
        if (c->layouts[i].variant[0]) any_var = true;
    }
    if (any_var) {
        for (int i = 0; i < c->n_layouts; i++) {
            if (i > 0) strncat(var_s, ",", sizeof(var_s) - strlen(var_s) - 1);
            strncat(var_s, c->layouts[i].variant, sizeof(var_s) - strlen(var_s) - 1);
        }
    }
    const char *opts[4] = { c->opt_grp, c->opt_caps, c->opt_lv3, c->opt_extra };
    for (int i = 0; i < 4; i++) {
        if (!opts[i][0]) continue;
        if (opt_s[0]) strncat(opt_s, ",", sizeof(opt_s) - strlen(opt_s) - 1);
        strncat(opt_s, opts[i], sizeof(opt_s) - strlen(opt_s) - 1);
    }

    const char *ctheme = c->cursor_theme[0] ? c->cursor_theme : "Bibata-Modern-Ice";
    const char *xmodel = c->xkb_model[0] ? c->xkb_model : "pc105";
    const char *xlay   = lay_s[0] ? lay_s : "us";
    const char *xopt   = opt_s[0] ? opt_s : " ";
    const char *aopen  = c->anim_type_open[0] ? c->anim_type_open : "zoom";
    const char *aclose = c->anim_type_close[0] ? c->anim_type_close : "zoom";

    char buf[6144];
    int n = snprintf(buf, sizeof(buf),
        "# Managed by wlset (sourced from ~/.config/mango/config.conf)\n"
        "mouse_accel_speed=%.2f\n"
        "mouse_accel_profile=%d\n"
        "mouse_natural_scrolling=%d\n"
        "mouse_left_handed=%d\n"
        "mouse_middle_button_emulation=%d\n"
        "mouse_scroll_method=%d\n"
        "disable_trackpad=%d\n"
        "trackpad_accel_speed=%.2f\n"
        "trackpad_accel_profile=%d\n"
        "trackpad_scroll_factor=%.2f\n"
        "trackpad_natural_scrolling=%d\n"
        "tap_to_click=%d\n"
        "tap_and_drag=%d\n"
        "drag_lock=%d\n"
        "trackpad_disable_while_typing=%d\n"
        "trackpad_left_handed=%d\n"
        "trackpad_click_method=%d\n"
        "trackpad_scroll_method=%d\n"
        "cursor_theme=%s\n"
        "cursor_size=%d\n"
        "cursor_hide_on_keypress=%d\n"
        "cursor_hide_timeout=%d\n"
        "repeat_rate=%d\n"
        "repeat_delay=%d\n"
        "numlock_on=%d\n"
        "xkb_rules_model=%s\n"
        "xkb_rules_layout=%s\n"
        "%s%s%s"
        "xkb_rules_options=%s\n"
        "xwayland_ignore_scale=%d\n"
        "gap_inner_horizontal=%d\n"
        "gap_inner_vertical=%d\n"
        "gap_outer_horizontal=%d\n"
        "gap_outer_vertical=%d\n"
        "smart_gaps=%d\n"
        "border_px=%d\n"
        "border_radius=%d\n"
        "no_border_when_single=%d\n"
        "no_radius_when_single=%d\n"
        "sloppy_focus=%d\n"
        "warp_cursor=%d\n"
        "focus_cross_monitor=%d\n"
        "focus_on_activate=%d\n"
        "enable_floating_snap=%d\n"
        "drag_tile_to_tile=%d\n"
        "idle_inhibit_when_fullscreen=%d\n"
        "animations=%d\n"
        "layer_animations=%d\n"
        "animation_type_open=%s\n"
        "animation_type_close=%s\n"
        "animation_duration_open=%d\n"
        "animation_duration_close=%d\n"
        "animation_duration_move=%d\n"
        "animation_duration_tag=%d\n",
        c->mouse_accel_speed, c->mouse_accel_profile,
        c->mouse_natural_scrolling ? 1 : 0, c->mouse_left_handed ? 1 : 0,
        c->mouse_middle_emulation ? 1 : 0, c->mouse_scroll_method,
        c->disable_trackpad ? 1 : 0, c->trackpad_accel_speed, c->trackpad_accel_profile,
        c->trackpad_scroll_factor, c->trackpad_natural_scrolling ? 1 : 0,
        c->tap_to_click ? 1 : 0, c->tap_and_drag ? 1 : 0, c->drag_lock ? 1 : 0,
        c->trackpad_disable_while_typing ? 1 : 0, c->trackpad_left_handed ? 1 : 0,
        c->trackpad_click_method, c->trackpad_scroll_method,
        ctheme, c->cursor_size >= 12 ? c->cursor_size : 24,
        c->cursor_hide_on_keypress ? 1 : 0, c->cursor_hide_timeout,
        c->repeat_rate >= 5 ? c->repeat_rate : 33,
        c->repeat_delay >= 50 ? c->repeat_delay : 250,
        c->numlock_on ? 1 : 0,
        xmodel, xlay,
        any_var ? "xkb_rules_variant=" : "", any_var ? var_s : "", any_var ? "\n" : "",
        xopt,
        c->xwayland_ignore_scale ? 1 : 0,
        c->gap_inner, c->gap_inner, c->gap_outer, c->gap_outer,
        c->smart_gaps ? 1 : 0, c->border_px, c->border_radius,
        c->no_border_when_single ? 1 : 0, c->no_radius_when_single ? 1 : 0,
        c->sloppy_focus ? 1 : 0, c->warp_cursor ? 1 : 0,
        c->focus_cross_monitor ? 1 : 0, c->focus_on_activate ? 1 : 0,
        c->enable_floating_snap ? 1 : 0, c->drag_tile_to_tile ? 1 : 0,
        c->idle_inhibit_fullscreen ? 1 : 0,
        c->animations ? 1 : 0, c->layer_animations ? 1 : 0,
        aopen, aclose,
        c->anim_dur_open, c->anim_dur_close, c->anim_dur_move, c->anim_dur_tag);

    if (c->layout_override && c->default_layout[0] && n > 0 && (size_t)n < sizeof(buf) - 512) {
        for (int t = 1; t <= 10; t++) {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n,
                          "tag_rule=id:%d,layout_name:%s\n", t, c->default_layout);
        }
    }

    if (c->has_theme_override && n > 0 && (size_t)n < sizeof(buf) - 256) {
        n += snprintf(buf + n, sizeof(buf) - (size_t)n,
            "root_color=%s\n"
            "border_color=%s\n"
            "focus_color=%s\n"
            "urgent_color=%s\n",
            c->root_color[0] ? c->root_color : "0x09090bff",
            c->border_color[0] ? c->border_color : "0x27272aff",
            c->focus_color[0] ? c->focus_color : "0xe4e4e7ff",
            c->urgent_color[0] ? c->urgent_color : "0xf472b6ff");
    }

    if (n <= 0 || (size_t)n >= sizeof(buf)) return false;

    /* Validate generated wlset.conf with mango -p BEFORE touching live config */
    char test_p[PATH_MAX];
    bool valid = util_write_temp_file("wlset-validate", buf, (size_t)n, test_p, sizeof(test_p)) &&
                 mango_cfg_validate_file(test_p);
    if (test_p[0]) unlink(test_p);
    if (!valid) return false;

    if (!util_write_atomic(path, buf, (size_t)n)) return false;
    if (!getenv("WLSET_NO_RELOAD")) run_mmsg_wait("dispatch", "reload_config");
    return true;
}

bool mango_cfg_validate_file(const char *path) {
    if (!path || !*path) return false;
    int pipefd[2];
    if (pipe(pipefd) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[1]);
        freopen("/dev/null", "r", stdin);
        execlp("mango", "mango", "-c", path, "-p", (char *)NULL);
        _exit(127);
    }
    close(pipefd[1]);
    char out[4096];
    size_t len = 0;
    ssize_t nr;
    while (len + 1 < sizeof(out) && (nr = read(pipefd[0], out + len, sizeof(out) - 1 - len)) > 0) {
        len += (size_t)nr;
    }
    close(pipefd[0]);
    out[len] = '\0';
    int st = 0;
    waitpid(pid, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) return false;
    if (strstr(out, "[ERROR]") != NULL) return false;
    return true;
}

void mango_cfg_reset_wm_defaults(MangoCfg *c) {
    if (!c) return;
    snprintf(c->default_layout, sizeof(c->default_layout), "dwindle");
    c->layout_override = false;
    c->gap_inner = 6;
    c->gap_outer = 6;
    c->smart_gaps = false;
    c->border_px = 2;
    c->border_radius = 10;
    c->no_border_when_single = false;
    c->no_radius_when_single = false;
    c->sloppy_focus = true;
    c->warp_cursor = false;
    c->focus_cross_monitor = false;
    c->focus_on_activate = true;
    c->enable_floating_snap = false;
    c->drag_tile_to_tile = true;
    c->idle_inhibit_fullscreen = true;
    c->animations = true;
    c->layer_animations = true;
    snprintf(c->anim_type_open, sizeof(c->anim_type_open), "zoom");
    snprintf(c->anim_type_close, sizeof(c->anim_type_close), "zoom");
    c->anim_dur_open = 130;
    c->anim_dur_close = 130;
    c->anim_dur_move = 140;
    c->anim_dur_tag = 220;
}

bool mango_cfg_switch_layout_index(MangoCfg *c, int target_idx) {
    if (!c || c->n_layouts <= 1 || target_idx < 0 || target_idx >= c->n_layouts) return false;
    int steps = (target_idx - c->active_kbd_idx + c->n_layouts) % c->n_layouts;
    for (int i = 0; i < steps; i++) {
        run_mmsg_wait("dispatch", "switch_keyboard_layout");
    }
    c->active_kbd_idx = target_idx;
    snprintf(c->active_kbd_name, sizeof(c->active_kbd_name), "%s", c->layouts[target_idx].label);
    return true;
}

void mango_cfg_reset_input_defaults(MangoCfg *c) {
    if (!c) return;
    c->mouse_accel_speed = 0.0;
    c->mouse_accel_profile = 2;
    c->mouse_natural_scrolling = false;
    c->mouse_left_handed = false;
    c->mouse_middle_emulation = false;
    c->mouse_scroll_method = 0;

    c->disable_trackpad = false;
    c->trackpad_accel_speed = 0.0;
    c->trackpad_accel_profile = 2;
    c->trackpad_scroll_factor = 1.0;
    c->trackpad_natural_scrolling = true;
    c->tap_to_click = true;
    c->tap_and_drag = true;
    c->drag_lock = false;
    c->trackpad_disable_while_typing = true;
    c->trackpad_left_handed = false;
    c->trackpad_click_method = 2;
    c->trackpad_scroll_method = 1;

    c->cursor_size = 24;
    c->cursor_hide_on_keypress = false;
    c->cursor_hide_timeout = 0;
}
