#define _GNU_SOURCE
#include "style_reg.h"
#include "mango_cfg.h"
#include "util.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void config_root(char *out, size_t sz) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) snprintf(out, sz, "%s", xdg);
    else snprintf(out, sz, "%s/.config", home ? home : "/tmp");
}

static bool write_atomic(const char *path, const char *data, size_t len) {
    return util_write_atomic(path, data, len);
}

static void trim_inplace(char *s) { util_trim_ws(s); }

static void init_default_void_rose(ThemeTokens *t) {
    memset(t, 0, sizeof(*t));
    snprintf(t->id, sizeof(t->id), "void-rose");
    snprintf(t->name, sizeof(t->name), "Void Rose");
    snprintf(t->bg, sizeof(t->bg), "#09090b");
    snprintf(t->surface, sizeof(t->surface), "#141417");
    snprintf(t->surface_hover, sizeof(t->surface_hover), "#1c1c22");
    snprintf(t->border, sizeof(t->border), "#27272a");
    snprintf(t->border_hover, sizeof(t->border_hover), "#e4e4e7");
    snprintf(t->fg, sizeof(t->fg), "#e4e4e7");
    snprintf(t->fg_bright, sizeof(t->fg_bright), "#fafafa");
    snprintf(t->muted, sizeof(t->muted), "#71717a");
    snprintf(t->accent, sizeof(t->accent), "#f472b6");
    snprintf(t->accent_fg, sizeof(t->accent_fg), "#09090b");
    snprintf(t->warn, sizeof(t->warn), "#fde68a");
    t->radius = 12;
    t->popover_radius = 10;
    t->inner_radius = 6;
    t->border_width = 1;
}

static bool load_theme_file(const char *path, ThemeTokens *t) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '#' || *p == '\0') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = p, *v = eq + 1;
        trim_inplace(k);
        trim_inplace(v);
        if (strcmp(k, "name") == 0) snprintf(t->name, sizeof(t->name), "%s", v);
        else if (strcmp(k, "bg") == 0) snprintf(t->bg, sizeof(t->bg), "%s", v);
        else if (strcmp(k, "surface") == 0) snprintf(t->surface, sizeof(t->surface), "%s", v);
        else if (strcmp(k, "surface_hover") == 0) snprintf(t->surface_hover, sizeof(t->surface_hover), "%s", v);
        else if (strcmp(k, "border") == 0) snprintf(t->border, sizeof(t->border), "%s", v);
        else if (strcmp(k, "border_hover") == 0) snprintf(t->border_hover, sizeof(t->border_hover), "%s", v);
        else if (strcmp(k, "fg") == 0) snprintf(t->fg, sizeof(t->fg), "%s", v);
        else if (strcmp(k, "fg_bright") == 0) snprintf(t->fg_bright, sizeof(t->fg_bright), "%s", v);
        else if (strcmp(k, "muted") == 0) snprintf(t->muted, sizeof(t->muted), "%s", v);
        else if (strcmp(k, "accent") == 0) snprintf(t->accent, sizeof(t->accent), "%s", v);
        else if (strcmp(k, "accent_fg") == 0) snprintf(t->accent_fg, sizeof(t->accent_fg), "%s", v);
        else if (strcmp(k, "warn") == 0) snprintf(t->warn, sizeof(t->warn), "%s", v);
        else if (strcmp(k, "radius") == 0) t->radius = atoi(v);
        else if (strcmp(k, "popover_radius") == 0) t->popover_radius = atoi(v);
        else if (strcmp(k, "inner_radius") == 0) t->inner_radius = atoi(v);
        else if (strcmp(k, "border_width") == 0) t->border_width = atoi(v);
    }
    fclose(f);
    return true;
}

static void init_builtin_presets(StyleRegistry *sr) {
    sr->n_presets = 0;

    /* Preset 0: Void Rose (canonical default) */
    ThemeTokens *p0 = &sr->presets[sr->n_presets++];
    init_default_void_rose(p0);

    /* Preset 1: Void Ice */
    ThemeTokens *p1 = &sr->presets[sr->n_presets++];
    init_default_void_rose(p1);
    snprintf(p1->id, sizeof(p1->id), "void-ice");
    snprintf(p1->name, sizeof(p1->name), "Void Ice");
    snprintf(p1->accent, sizeof(p1->accent), "#93c5fd");

    /* Preset 2: Void Sage */
    ThemeTokens *p2 = &sr->presets[sr->n_presets++];
    init_default_void_rose(p2);
    snprintf(p2->id, sizeof(p2->id), "void-sage");
    snprintf(p2->name, sizeof(p2->name), "Void Sage");
    snprintf(p2->accent, sizeof(p2->accent), "#86efac");

    /* Preset 3: Void Mono */
    ThemeTokens *p3 = &sr->presets[sr->n_presets++];
    init_default_void_rose(p3);
    snprintf(p3->id, sizeof(p3->id), "void-mono");
    snprintf(p3->name, sizeof(p3->name), "Void Mono");
    snprintf(p3->accent, sizeof(p3->accent), "#e4e4e7");

    /* Preset 4: Void Amber */
    ThemeTokens *p4 = &sr->presets[sr->n_presets++];
    init_default_void_rose(p4);
    snprintf(p4->id, sizeof(p4->id), "void-amber");
    snprintf(p4->name, sizeof(p4->name), "Void Amber");
    snprintf(p4->accent, sizeof(p4->accent), "#fbbf24");

    /* Discover additional user theme files in ~/.config/wlset/themes/ */
    char cfg[PATH_MAX], tdir[PATH_MAX];
    config_root(cfg, sizeof(cfg));
    snprintf(tdir, sizeof(tdir), "%.3900s/wlset/themes", cfg);
    DIR *d = opendir(tdir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && sr->n_presets < MAX_THEME_PRESETS) {
        size_t nl = strlen(de->d_name);
        if (nl <= 5 || strcmp(de->d_name + nl - 5, ".conf") != 0) continue;
        ThemeTokens *pt = &sr->presets[sr->n_presets];
        init_default_void_rose(pt);
        snprintf(pt->id, sizeof(pt->id), "%.*s", (int)(nl - 5), de->d_name);
        snprintf(pt->name, sizeof(pt->name), "%.*s", (int)(nl - 5), de->d_name);
        char fp[PATH_MAX];
        snprintf(fp, sizeof(fp), "%.3800s/%.255s", tdir, de->d_name);
        if (load_theme_file(fp, pt)) sr->n_presets++;
    }
    closedir(d);
}

static int cmp_str64(const void *a, const void *b) {
    return strcasecmp((const char *)a, (const char *)b);
}

static bool has_str64(char arr[][64], int n, const char *s) {
    for (int i = 0; i < n; i++) if (strcmp(arr[i], s) == 0) return true;
    return false;
}

static void scan_icon_dir(StyleRegistry *sr, const char *base) {
    DIR *d = opendir(base);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' || strcmp(de->d_name, "default") == 0 ||
            strcmp(de->d_name, "hicolor") == 0) continue;
        char p_cur[PATH_MAX], p_idx[PATH_MAX];
        struct stat st;
        snprintf(p_cur, sizeof(p_cur), "%s/%s/cursors", base, de->d_name);
        if (stat(p_cur, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (sr->n_cursor_themes < MAX_CURSOR_THEMES &&
                !has_str64(sr->cursor_themes, sr->n_cursor_themes, de->d_name)) {
                snprintf(sr->cursor_themes[sr->n_cursor_themes++], 64, "%.63s", de->d_name);
            }
            continue;
        }
        snprintf(p_idx, sizeof(p_idx), "%s/%s/index.theme", base, de->d_name);
        if (stat(p_idx, &st) == 0 && S_ISREG(st.st_mode)) {
            if (sr->n_icon_themes < MAX_ICON_THEMES &&
                !has_str64(sr->icon_themes, sr->n_icon_themes, de->d_name)) {
                snprintf(sr->icon_themes[sr->n_icon_themes++], 64, "%.63s", de->d_name);
            }
        }
    }
    closedir(d);
}

static void scan_gtk_dir(StyleRegistry *sr, const char *base) {
    DIR *d = opendir(base);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' || strcmp(de->d_name, "Default") == 0 ||
            strcmp(de->d_name, "Emacs") == 0) continue;
        char p_gtk[PATH_MAX];
        struct stat st;
        snprintf(p_gtk, sizeof(p_gtk), "%s/%s/gtk-3.0", base, de->d_name);
        if (stat(p_gtk, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (sr->n_gtk_themes < MAX_GTK_THEMES &&
                !has_str64(sr->gtk_themes, sr->n_gtk_themes, de->d_name)) {
                snprintf(sr->gtk_themes[sr->n_gtk_themes++], 64, "%.63s", de->d_name);
            }
        }
    }
    closedir(d);
}

static void load_lock_conf(StyleRegistry *sr) {
    sr->lock_style = 2;
    sr->lock_solid_bg = false;
    char cfg[PATH_MAX], path[PATH_MAX];
    config_root(cfg, sizeof(cfg));
    snprintf(path, sizeof(path), "%.3900s/wl-widgets/lock.conf", cfg);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '#' || !*p) continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = p, *v = eq + 1;
        trim_inplace(k);
        trim_inplace(v);
        if (strcmp(k, "style") == 0) {
            int st = atoi(v);
            if (st >= 1 && st <= 3) sr->lock_style = st;
        } else if (strcmp(k, "background") == 0) {
            sr->lock_solid_bg = (strcmp(v, "solid") == 0);
        }
    }
    fclose(f);
}

static void load_gtk_settings(StyleRegistry *sr) {
    snprintf(sr->cur_cursor_theme, sizeof(sr->cur_cursor_theme), "Bibata-Modern-Ice");
    sr->cur_cursor_size = 24;
    snprintf(sr->cur_icon_theme, sizeof(sr->cur_icon_theme), "Tela-circle-pink-dark");
    snprintf(sr->gtk_theme, sizeof(sr->gtk_theme), "adw-gtk3-dark");
    snprintf(sr->ui_font, sizeof(sr->ui_font), "Cantarell 10");
    snprintf(sr->mono_font, sizeof(sr->mono_font), "JetBrainsMono Nerd Font");

    char cfg[PATH_MAX], path[PATH_MAX];
    config_root(cfg, sizeof(cfg));
    snprintf(path, sizeof(path), "%.3900s/gtk-3.0/settings.ini", cfg);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '#' || *p == '[' || !*p) continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = p, *v = eq + 1;
        trim_inplace(k);
        trim_inplace(v);
        if (strcmp(k, "gtk-cursor-theme-name") == 0) { if (v[0]) snprintf(sr->cur_cursor_theme, sizeof(sr->cur_cursor_theme), "%s", v); }
        else if (strcmp(k, "gtk-cursor-theme-size") == 0) { int sz = atoi(v); if (sz >= 12 && sz <= 64) sr->cur_cursor_size = sz; }
        else if (strcmp(k, "gtk-icon-theme-name") == 0) { if (v[0]) snprintf(sr->cur_icon_theme, sizeof(sr->cur_icon_theme), "%s", v); }
        else if (strcmp(k, "gtk-theme-name") == 0) { if (v[0]) snprintf(sr->gtk_theme, sizeof(sr->gtk_theme), "%s", v); }
        else if (strcmp(k, "gtk-font-name") == 0) { if (v[0]) snprintf(sr->ui_font, sizeof(sr->ui_font), "%s", v); }
    }
    fclose(f);
}

static void init_surfaces(StyleRegistry *sr) {
    sr->n_surfaces = 0;

    /* Surface 0: Lock Screen (lockwl) — additional surfaces (wlbar, apppick, wlnotify) register identically */
    StyleSurface *s0 = &sr->surfaces[sr->n_surfaces++];
    memset(s0, 0, sizeof(*s0));
    s0->id = "lockwl";
    s0->name = "Lock Screen";
    s0->rel_conf_path = "wl-widgets/lock.conf";
    s0->variant_key = "style";
    s0->variants[0] = (StyleVariant){ "1", "Center Minimal", SCHEM_LOCK_CENTER };
    s0->variants[1] = (StyleVariant){ "2", "Swiss Left",     SCHEM_LOCK_SWISS };
    s0->variants[2] = (StyleVariant){ "3", "Obsidian Card",  SCHEM_LOCK_OBSIDIAN };
    s0->n_variants = 3;
    s0->active_variant = (sr->lock_style >= 1 && sr->lock_style <= 3) ? (sr->lock_style - 1) : 1;

    s0->opts[0].label = "Background Surface";
    s0->opts[0].key = "background";
    s0->opts[0].opt_vals[0] = "wallpaper"; s0->opts[0].opt_labels[0] = "Dimmed Wallpaper";
    s0->opts[0].opt_vals[1] = "solid";     s0->opts[0].opt_labels[1] = "Solid Black";
    s0->opts[0].n_opts = 2;
    s0->opts[0].active_opt = sr->lock_solid_bg ? 1 : 0;
    s0->n_opts = 1;
    s0->preview_label = "Preview Lock Screen";
}

static void match_current_preset_name(StyleRegistry *sr) {
    for (int i = 0; i < sr->n_presets; i++) {
        if (strcasecmp(sr->cur.bg, sr->presets[i].bg) == 0 &&
            strcasecmp(sr->cur.accent, sr->presets[i].accent) == 0) {
            memcpy(sr->cur.id, sr->presets[i].id, sizeof(sr->cur.id));
            memcpy(sr->cur.name, sr->presets[i].name, sizeof(sr->cur.name));
            return;
        }
    }
    snprintf(sr->cur.id, sizeof(sr->cur.id), "custom");
    snprintf(sr->cur.name, sizeof(sr->cur.name), "Custom");
}

void style_reg_reload(StyleRegistry *sr) {
    if (!sr) return;
    init_default_void_rose(&sr->cur);
    char cfg[PATH_MAX], path[PATH_MAX];
    config_root(cfg, sizeof(cfg));
    snprintf(path, sizeof(path), "%.3900s/wl-widgets/theme.conf", cfg);
    load_theme_file(path, &sr->cur);
    match_current_preset_name(sr);
    load_lock_conf(sr);
    load_gtk_settings(sr);
    init_surfaces(sr);
}

void style_reg_init(StyleRegistry *sr) {
    memset(sr, 0, sizeof(*sr));
    init_builtin_presets(sr);
    scan_icon_dir(sr, "/usr/share/icons");
    scan_gtk_dir(sr, "/usr/share/themes");
    const char *home = getenv("HOME");
    if (home) {
        char udir[PATH_MAX];
        snprintf(udir, sizeof(udir), "%s/.local/share/icons", home);
        scan_icon_dir(sr, udir);
        snprintf(udir, sizeof(udir), "%s/.local/share/themes", home);
        scan_gtk_dir(sr, udir);
    }
    qsort(sr->cursor_themes, (size_t)sr->n_cursor_themes, 64, cmp_str64);
    qsort(sr->icon_themes, (size_t)sr->n_icon_themes, 64, cmp_str64);
    qsort(sr->gtk_themes, (size_t)sr->n_gtk_themes, 64, cmp_str64);
    style_reg_reload(sr);
}

/* Update key=value lines inside target INI section (preserving comments; inserts missing keys) */
static bool patch_ini_keys(const char *path, const char *section,
                           const char *const *keys, const char *const *vals, int n) {
    FILE *f = fopen(path, "r");
    if (!f) {
        char buf[2048];
        int pos = 0;
        if (section && section[0]) pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "%s\n", section);
        for (int i = 0; i < n && i < 16 && pos < (int)sizeof(buf) - 128; i++) {
            pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "%s=%s\n", keys[i], vals[i]);
        }
        return pos > 0 && write_atomic(path, buf, (size_t)pos);
    }
    size_t cap = 16384, len = 0;
    char *out = malloc(cap);
    if (!out) { fclose(f); return false; }

    bool seen[16] = {0};
    bool has_sec = (section != NULL && section[0] != '\0');
    bool in_sec = !has_sec;
    bool had_sec = !has_sec;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        char work[1024];
        snprintf(work, sizeof(work), "%s", line);
        char *p = work;
        while (*p && isspace((unsigned char)*p)) p++;
        bool replaced = false;
        if (*p == '[') {
            if (in_sec && has_sec) {
                for (int i = 0; i < n && i < 16; i++) {
                    if (seen[i]) continue;
                    char nl[512];
                    int wn = snprintf(nl, sizeof(nl), "%s=%s\n", keys[i], vals[i]);
                    if (wn > 0) {
                        if (len + (size_t)wn + 1 >= cap) {
                            cap = (cap + (size_t)wn) * 2;
                            char *nb = realloc(out, cap);
                            if (!nb) { free(out); fclose(f); return false; }
                            out = nb;
                        }
                        memcpy(out + len, nl, (size_t)wn);
                        len += (size_t)wn;
                    }
                    seen[i] = true;
                }
            }
            trim_inplace(p);
            in_sec = (!has_sec || strcmp(p, section) == 0);
            if (in_sec) had_sec = true;
        } else if (in_sec && *p && *p != '#' && *p != ';') {
            char *eq = strchr(p, '=');
            if (eq) {
                *eq = '\0';
                trim_inplace(p);
                for (int i = 0; i < n && i < 16; i++) {
                    if (strcmp(p, keys[i]) == 0) {
                        char nl[512];
                        int wn = snprintf(nl, sizeof(nl), "%s=%s\n", keys[i], vals[i]);
                        if (wn > 0) {
                            if (len + (size_t)wn + 1 >= cap) {
                                cap = (cap + (size_t)wn) * 2;
                                char *nb = realloc(out, cap);
                                if (!nb) { free(out); fclose(f); return false; }
                                out = nb;
                            }
                            memcpy(out + len, nl, (size_t)wn);
                            len += (size_t)wn;
                        }
                        seen[i] = true;
                        replaced = true;
                        break;
                    }
                }
            }
        }
        if (!replaced) {
            size_t ll = strlen(line);
            if (len + ll + 1 >= cap) {
                cap = (cap + ll) * 2;
                char *nb = realloc(out, cap);
                if (!nb) { free(out); fclose(f); return false; }
                out = nb;
            }
            memcpy(out + len, line, ll);
            len += ll;
        }
    }
    fclose(f);

    bool any_missing = false;
    for (int i = 0; i < n && i < 16; i++) if (!seen[i]) any_missing = true;
    if (any_missing) {
        if (has_sec && !had_sec) {
            char sh[128];
            int wn = snprintf(sh, sizeof(sh), "\n%s\n", section);
            if (wn > 0) {
                if (len + (size_t)wn + 1 >= cap) {
                    cap = (cap + (size_t)wn) * 2;
                    char *nb = realloc(out, cap);
                    if (!nb) { free(out); return false; }
                    out = nb;
                }
                memcpy(out + len, sh, (size_t)wn);
                len += (size_t)wn;
            }
        }
        for (int i = 0; i < n && i < 16; i++) {
            if (seen[i]) continue;
            char nl[512];
            int wn = snprintf(nl, sizeof(nl), "%s=%s\n", keys[i], vals[i]);
            if (wn > 0) {
                if (len + (size_t)wn + 1 >= cap) {
                    cap = (cap + (size_t)wn) * 2;
                    char *nb = realloc(out, cap);
                    if (!nb) { free(out); return false; }
                    out = nb;
                }
                memcpy(out + len, nl, (size_t)wn);
                len += (size_t)wn;
            }
        }
    }
    out[len] = '\0';
    bool ok = write_atomic(path, out, len);
    free(out);
    return ok;
}

static void strip_hash(const char *hex, char out[8]) {
    if (hex && hex[0] == '#') snprintf(out, 8, "%.6s", hex + 1);
    else if (hex) snprintf(out, 8, "%.6s", hex);
    else snprintf(out, 8, "09090b");
}

static bool apply_theme_internal(StyleRegistry *sr, const ThemeTokens *t, bool sync_mango_radius) {
    if (!sr || !t) return false;
    ThemeTokens next = *t; /* copy first in case t aliases &sr->cur */
    sr->cur = next;
    match_current_preset_name(sr);

    char cfg[PATH_MAX], path[PATH_MAX];
    config_root(cfg, sizeof(cfg));

    /* 1. Sync secondary terminal & launcher configs first so everything flips together */
    char bg6[8], fg6[8], ac6[8], sf6[8], bd6[8], mt6[8], fgb6[8];
    strip_hash(next.bg, bg6);
    strip_hash(next.fg, fg6);
    strip_hash(next.accent, ac6);
    strip_hash(next.surface_hover, sf6);
    strip_hash(next.border, bd6);
    strip_hash(next.muted, mt6);
    strip_hash(next.fg_bright, fgb6);

    snprintf(path, sizeof(path), "%.3900s/foot/foot.ini", cfg);
    {
        const char *k[] = { "background", "foreground", "regular1" };
        const char *v[] = { bg6, fg6, ac6 };
        patch_ini_keys(path, "[colors-dark]", k, v, 3);
    }

    snprintf(path, sizeof(path), "%.3900s/fuzzel/fuzzel.ini", cfg);
    {
        char bg8[12], fg8[12], ac8[12], sf8[12], bd8[12], mt8[12], fgb8[12], rad_s[16], bw_s[16];
        snprintf(bg8, sizeof(bg8), "%sff", bg6);
        snprintf(fg8, sizeof(fg8), "%sff", fg6);
        snprintf(ac8, sizeof(ac8), "%sff", ac6);
        snprintf(sf8, sizeof(sf8), "%sff", sf6);
        snprintf(bd8, sizeof(bd8), "%sff", bd6);
        snprintf(mt8, sizeof(mt8), "%sff", mt6);
        snprintf(fgb8, sizeof(fgb8), "%sff", fgb6);
        snprintf(rad_s, sizeof(rad_s), "%d", next.radius);
        snprintf(bw_s, sizeof(bw_s), "%d", next.border_width);
        const char *kc[] = { "background", "text", "prompt", "match", "selection",
                             "selection-text", "selection-match", "border", "placeholder",
                             "counter", "input" };
        const char *vc[] = { bg8, fg8, ac8, ac8, sf8, fgb8, ac8, bd8, mt8, mt8, fgb8 };
        patch_ini_keys(path, "[colors]", kc, vc, 11);
        const char *kb[] = { "radius", "width" };
        const char *vb[] = { rad_s, bw_s };
        patch_ini_keys(path, "[border]", kb, vb, 2);
    }

    /* 2. Sync MangoWM compositor theme overrides (preserve custom WM radius unless radius itself changed) */
    MangoCfg mc;
    mango_cfg_load(&mc);
    snprintf(mc.root_color, sizeof(mc.root_color), "0x%sff", bg6);
    snprintf(mc.border_color, sizeof(mc.border_color), "0x%sff", bd6);
    snprintf(mc.focus_color, sizeof(mc.focus_color), "0x%sff", fg6);
    snprintf(mc.urgent_color, sizeof(mc.urgent_color), "0x%sff", ac6);
    if (sync_mango_radius) mc.border_radius = next.popover_radius;
    mc.has_theme_override = true;
    mango_cfg_save_and_reload(&mc);

    /* 3. Atomically write ~/.config/wl-widgets/theme.conf -> wakes wlbar + wlnotify + wlset simultaneously */
    snprintf(path, sizeof(path), "%.3900s/wl-widgets/theme.conf", cfg);
    char buf[2048];
    int n = snprintf(buf, sizeof(buf),
        "# Semantic theme tokens shared by all pure-Wayland widgets (wl_card.h, wlbar, wlnotify, wl*).\n"
        "# Managed live by wlset.\n\n"
        "bg=%s\n"
        "surface=%s\n"
        "surface_hover=%s\n"
        "border=%s\n"
        "border_hover=%s\n"
        "fg=%s\n"
        "fg_bright=%s\n"
        "muted=%s\n"
        "accent=%s\n"
        "accent_fg=%s\n"
        "warn=%s\n"
        "backdrop=#00000000\n\n"
        "radius=%d\n"
        "popover_radius=%d\n"
        "inner_radius=%d\n"
        "border_width=%d\n\n"
        "font_regular=/usr/share/fonts/TTF/JetBrainsMonoNerdFont-Medium.ttf\n"
        "font_bold=/usr/share/fonts/TTF/JetBrainsMonoNerdFont-SemiBold.ttf\n",
        next.bg, next.surface, next.surface_hover, next.border, next.border_hover,
        next.fg, next.fg_bright, next.muted, next.accent, next.accent_fg, next.warn,
        next.radius, next.popover_radius, next.inner_radius, next.border_width);

    if (n <= 0 || (size_t)n >= sizeof(buf)) return false;
    return write_atomic(path, buf, (size_t)n);
}

bool style_reg_apply_theme(StyleRegistry *sr, const ThemeTokens *t) {
    return apply_theme_internal(sr, t, true);
}

bool style_reg_apply_preset(StyleRegistry *sr, int idx) {
    if (!sr || idx < 0 || idx >= sr->n_presets) return false;
    ThemeTokens next = sr->presets[idx];
    next.radius = sr->cur.radius;
    next.popover_radius = sr->cur.popover_radius;
    next.inner_radius = sr->cur.inner_radius;
    next.border_width = sr->cur.border_width;
    return apply_theme_internal(sr, &next, false);
}

bool style_reg_set_accent(StyleRegistry *sr, const char *hex_accent) {
    if (!sr || !hex_accent || hex_accent[0] != '#') return false;
    ThemeTokens next = sr->cur;
    snprintf(next.accent, sizeof(next.accent), "%.7s", hex_accent);
    return apply_theme_internal(sr, &next, false);
}

bool style_reg_set_radius(StyleRegistry *sr, int radius) {
    if (!sr) return false;
    if (radius < 0) radius = 0;
    if (radius > 16) radius = 16;
    ThemeTokens next = sr->cur;
    next.radius = radius;
    next.popover_radius = (radius == 12) ? 10 : radius;
    next.inner_radius = radius >= 6 ? 6 : radius;
    return apply_theme_internal(sr, &next, true);
}

bool style_reg_set_border_width(StyleRegistry *sr, int width) {
    if (!sr) return false;
    if (width < 1) width = 1;
    if (width > 3) width = 3;
    ThemeTokens next = sr->cur;
    next.border_width = width;
    return apply_theme_internal(sr, &next, false);
}

bool style_reg_set_lock(StyleRegistry *sr, int style_1_to_3, bool solid_bg) {
    if (!sr) return false;
    if (style_1_to_3 < 1) style_1_to_3 = 1;
    if (style_1_to_3 > 3) style_1_to_3 = 3;
    sr->lock_style = style_1_to_3;
    sr->lock_solid_bg = solid_bg;
    if (sr->n_surfaces >= 1 && strcmp(sr->surfaces[0].id, "lockwl") == 0) {
        sr->surfaces[0].active_variant = style_1_to_3 - 1;
        if (sr->surfaces[0].n_opts >= 1) sr->surfaces[0].opts[0].active_opt = solid_bg ? 1 : 0;
    }
    char cfg[PATH_MAX], path[PATH_MAX], buf[256];
    config_root(cfg, sizeof(cfg));
    snprintf(path, sizeof(path), "%.3900s/wl-widgets/lock.conf", cfg);
    int n = snprintf(buf, sizeof(buf),
        "# Void Rose lockwl defaults (style: 1=Center Minimal, 2=Swiss Left, 3=Obsidian Card)\n"
        "style = %d\n"
        "background = %s\n",
        style_1_to_3, solid_bg ? "solid" : "wallpaper");
    return n > 0 && write_atomic(path, buf, (size_t)n);
}

bool style_reg_set_surface_variant(StyleRegistry *sr, int surf_idx, int var_idx) {
    if (!sr || surf_idx < 0 || surf_idx >= sr->n_surfaces) return false;
    StyleSurface *s = &sr->surfaces[surf_idx];
    if (var_idx < 0 || var_idx >= s->n_variants) return false;
    s->active_variant = var_idx;
    if (strcmp(s->id, "lockwl") == 0) {
        return style_reg_set_lock(sr, var_idx + 1, sr->lock_solid_bg);
    }
    char cfg[PATH_MAX], path[PATH_MAX];
    config_root(cfg, sizeof(cfg));
    snprintf(path, sizeof(path), "%.3800s/%.255s", cfg, s->rel_conf_path);
    const char *k[] = { s->variant_key };
    const char *v[] = { s->variants[var_idx].value };
    return patch_ini_keys(path, NULL, k, v, 1);
}

bool style_reg_set_surface_opt(StyleRegistry *sr, int surf_idx, int opt_idx, int val_idx) {
    if (!sr || surf_idx < 0 || surf_idx >= sr->n_surfaces) return false;
    StyleSurface *s = &sr->surfaces[surf_idx];
    if (opt_idx < 0 || opt_idx >= s->n_opts) return false;
    SurfaceOption *o = &s->opts[opt_idx];
    if (val_idx < 0 || val_idx >= o->n_opts) return false;
    o->active_opt = val_idx;
    if (strcmp(s->id, "lockwl") == 0 && strcmp(o->key, "background") == 0) {
        return style_reg_set_lock(sr, sr->lock_style, val_idx == 1);
    }
    char cfg[PATH_MAX], path[PATH_MAX];
    config_root(cfg, sizeof(cfg));
    snprintf(path, sizeof(path), "%.3800s/%.255s", cfg, s->rel_conf_path);
    const char *k[] = { o->key };
    const char *v[] = { o->opt_vals[val_idx] };
    return patch_ini_keys(path, NULL, k, v, 1);
}

bool style_reg_set_cursor(StyleRegistry *sr, const char *theme, int size) {
    if (!sr) return false;
    /* Copy into local buffer first: caller may pass sr->cur_cursor_theme directly (avoid snprintf restrict UB) */
    char safe_theme[64];
    if (theme && theme[0]) snprintf(safe_theme, sizeof(safe_theme), "%.63s", theme);
    else if (sr->cur_cursor_theme[0]) snprintf(safe_theme, sizeof(safe_theme), "%.63s", sr->cur_cursor_theme);
    else snprintf(safe_theme, sizeof(safe_theme), "Bibata-Modern-Ice");
    trim_inplace(safe_theme);
    if (!safe_theme[0]) snprintf(safe_theme, sizeof(safe_theme), "Bibata-Modern-Ice");

    if (size < 16) size = 16;
    if (size > 48) size = 48;
    memcpy(sr->cur_cursor_theme, safe_theme, sizeof(sr->cur_cursor_theme));
    sr->cur_cursor_size = size;

    char cfg[PATH_MAX], path[PATH_MAX], sz_s[16];
    config_root(cfg, sizeof(cfg));
    snprintf(sz_s, sizeof(sz_s), "%d", size);

    /* Sync GTK 3 & 4 */
    const char *k[] = { "gtk-cursor-theme-name", "gtk-cursor-theme-size" };
    const char *v[] = { safe_theme, sz_s };
    snprintf(path, sizeof(path), "%.3900s/gtk-3.0/settings.ini", cfg);
    patch_ini_keys(path, "[Settings]", k, v, 2);
    snprintf(path, sizeof(path), "%.3900s/gtk-4.0/settings.ini", cfg);
    patch_ini_keys(path, "[Settings]", k, v, 2);

    /* Sync MangoWM */
    MangoCfg mc;
    mango_cfg_load(&mc);
    memcpy(mc.cursor_theme, safe_theme, sizeof(mc.cursor_theme));
    mc.cursor_size = size;
    return mango_cfg_save_and_reload(&mc);
}

bool style_reg_set_icon_theme(StyleRegistry *sr, const char *theme) {
    if (!sr || !theme || !*theme) return false;
    char safe_icon[64];
    snprintf(safe_icon, sizeof(safe_icon), "%.63s", theme);
    trim_inplace(safe_icon);
    if (!safe_icon[0]) return false;
    memcpy(sr->cur_icon_theme, safe_icon, sizeof(sr->cur_icon_theme));
    char cfg[PATH_MAX], path[PATH_MAX];
    config_root(cfg, sizeof(cfg));

    const char *kg[] = { "gtk-icon-theme-name" };
    const char *vg[] = { safe_icon };
    snprintf(path, sizeof(path), "%.3900s/gtk-3.0/settings.ini", cfg);
    patch_ini_keys(path, "[Settings]", kg, vg, 1);
    snprintf(path, sizeof(path), "%.3900s/gtk-4.0/settings.ini", cfg);
    patch_ini_keys(path, "[Settings]", kg, vg, 1);

    const char *kq[] = { "icon_theme" };
    snprintf(path, sizeof(path), "%.3900s/qt6ct/qt6ct.conf", cfg);
    patch_ini_keys(path, "[Appearance]", kq, vg, 1);

    const char *kf[] = { "icon-theme" };
    snprintf(path, sizeof(path), "%.3900s/fuzzel/fuzzel.ini", cfg);
    patch_ini_keys(path, "[main]", kf, vg, 1);
    return true;
}

bool style_reg_set_gtk_theme(StyleRegistry *sr, const char *theme) {
    if (!sr || !theme || !*theme) return false;
    char safe_th[64];
    snprintf(safe_th, sizeof(safe_th), "%.63s", theme);
    trim_inplace(safe_th);
    if (!safe_th[0]) return false;
    memcpy(sr->gtk_theme, safe_th, sizeof(sr->gtk_theme));
    char cfg[PATH_MAX], path[PATH_MAX];
    config_root(cfg, sizeof(cfg));
    const char *k[] = { "gtk-theme-name" };
    const char *v[] = { safe_th };
    snprintf(path, sizeof(path), "%.3900s/gtk-3.0/settings.ini", cfg);
    patch_ini_keys(path, "[Settings]", k, v, 1);
    snprintf(path, sizeof(path), "%.3900s/gtk-4.0/settings.ini", cfg);
    patch_ini_keys(path, "[Settings]", k, v, 1);
    return true;
}
