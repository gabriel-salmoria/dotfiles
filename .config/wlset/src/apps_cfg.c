#define _GNU_SOURCE
#include "apps_cfg.h"
#include "mango_cfg.h"
#include "util.h"
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool mime_list_contains(const char *mimes, const char *needle) {
    size_t nlen = strlen(needle);
    const char *p = mimes;
    while (*p) {
        const char *semi = strchr(p, ';');
        size_t tlen = semi ? (size_t)(semi - p) : strlen(p);
        if (tlen == nlen && memcmp(p, needle, nlen) == 0) return true;
        if (!semi) break;
        p = semi + 1;
    }
    return false;
}

typedef struct {
    const char *label;
    const char *mimes[8];
} CatDef;

static const CatDef CAT_DEFS[MAX_DEFAULT_CATS] = {
    { "Web Browser",  { "x-scheme-handler/http", "x-scheme-handler/https", "text/html", NULL } },
    { "File Manager", { "inode/directory", NULL } },
    { "Terminal",     { NULL } },
    { "Text Editor",  { "text/plain", "text/markdown", NULL } },
    { "Image Viewer", { "image/png", "image/jpeg", "image/webp", "image/gif", "image/avif", NULL } },
    { "Video Player", { "video/mp4", "video/x-matroska", "video/webm", "video/quicktime", NULL } },
    { "PDF Viewer",   { "application/pdf", NULL } },
    { "Archives",     { "application/zip", "application/x-tar", "application/x-7z-compressed", "application/vnd.rar", NULL } },
};

static bool cat_has_cand(const DefaultAppCat *c, const char *id) {
    for (int i = 0; i < c->n_cands; i++) {
        if (strcmp(c->cands[i].desktop_id, id) == 0) return true;
    }
    return false;
}

static void add_cand(DefaultAppCat *c, const char *id, const char *name) {
    if (c->n_cands >= MAX_CAT_CANDIDATES || cat_has_cand(c, id)) return;
    AppCandidate *ac = &c->cands[c->n_cands++];
    snprintf(ac->desktop_id, sizeof(ac->desktop_id), "%.95s", id);
    snprintf(ac->name, sizeof(ac->name), "%.63s", (name && *name) ? name : id);
}

static void scan_desktop_dir(AppsState *as, const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t nl = strlen(de->d_name);
        if (nl <= 8 || strcmp(de->d_name + nl - 8, ".desktop") != 0) continue;
        char fp[PATH_MAX];
        snprintf(fp, sizeof(fp), "%.3800s/%.255s", dir, de->d_name);
        FILE *f = fopen(fp, "r");
        if (!f) continue;

        bool in_entry = false, nodisp = false;
        char name[64] = {0}, mimes[2048] = {0}, cats[512] = {0};
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            char *p = line;
            while (*p && isspace((unsigned char)*p)) p++;
            if (*p == '[') {
                in_entry = (strncmp(p, "[Desktop Entry]", 15) == 0);
                continue;
            }
            if (!in_entry) continue;
            if (strncmp(p, "Name=", 5) == 0 && !name[0]) {
                snprintf(name, sizeof(name), "%.63s", p + 5);
                util_trim_ws(name);
            } else if (strncmp(p, "MimeType=", 9) == 0) {
                snprintf(mimes, sizeof(mimes), "%.2047s", p + 9);
                util_trim_ws(mimes);
            } else if (strncmp(p, "Categories=", 11) == 0) {
                snprintf(cats, sizeof(cats), "%.511s", p + 11);
                util_trim_ws(cats);
            } else if (strncmp(p, "NoDisplay=true", 14) == 0) {
                nodisp = true;
            }
        }
        fclose(f);
        if (!name[0]) continue;
        if (nodisp && strcmp(de->d_name, "wlfm-archive.desktop") != 0 &&
            strcmp(de->d_name, "nvim.desktop") != 0 &&
            strcmp(de->d_name, "org.neovim.nvim.desktop") != 0) continue;

        for (int c = 0; c < as->n_cats; c++) {
            if (CAT_DEFS[c].mimes[0] == NULL) {
                if (strstr(cats, "TerminalEmulator") != NULL) add_cand(&as->cats[c], de->d_name, name);
                continue;
            }
            for (int m = 0; CAT_DEFS[c].mimes[m]; m++) {
                if (mime_list_contains(mimes, CAT_DEFS[c].mimes[m])) {
                    add_cand(&as->cats[c], de->d_name, name);
                    break;
                }
            }
        }
    }
    closedir(d);
}

static void load_default_apps(AppsState *as) {
    as->n_cats = MAX_DEFAULT_CATS;
    for (int i = 0; i < MAX_DEFAULT_CATS; i++) {
        memset(&as->cats[i], 0, sizeof(as->cats[i]));
        as->cats[i].label = CAT_DEFS[i].label;
        as->cats[i].primary_mime = CAT_DEFS[i].mimes[0];
    }

    const char *home = getenv("HOME");
    char uapps[PATH_MAX];
    snprintf(uapps, sizeof(uapps), "%.3900s/.local/share/applications", home ? home : "/tmp");
    scan_desktop_dir(as, uapps);
    scan_desktop_dir(as, "/usr/share/applications");

    char path[PATH_MAX];
    util_cfg_path(path, sizeof(path), "mimeapps.list");
    FILE *f = fopen(path, "r");
    if (f) {
        bool in_def = false;
        char line[512];
        while (fgets(line, sizeof(line), f)) {
            char *p = line;
            while (*p && isspace((unsigned char)*p)) p++;
            if (*p == '[') { in_def = (strncmp(p, "[Default Applications]", 22) == 0); continue; }
            if (!in_def || *p == '#' || !*p) continue;
            char *eq = strchr(p, '=');
            if (!eq) continue;
            *eq = '\0';
            char *k = p, *v = eq + 1;
            util_trim_ws(k); util_trim_ws(v);
            char *semi = strchr(v, ';');
            if (semi) *semi = '\0';
            for (int c = 0; c < as->n_cats; c++) {
                if (as->cats[c].primary_mime && strcmp(k, as->cats[c].primary_mime) == 0 && v[0]) {
                    snprintf(as->cats[c].cur_desktop, sizeof(as->cats[c].cur_desktop), "%.95s", v);
                }
            }
        }
        fclose(f);
    }

    util_cfg_path(path, sizeof(path), "xdg-terminals.list");
    f = fopen(path, "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char *p = line;
            while (*p && isspace((unsigned char)*p)) p++;
            if (*p == '#' || !*p) continue;
            util_trim_ws(p);
            snprintf(as->cats[2].cur_desktop, sizeof(as->cats[2].cur_desktop), "%.95s", p);
            break;
        }
        fclose(f);
    }

    for (int c = 0; c < as->n_cats; c++) {
        DefaultAppCat *cat = &as->cats[c];
        if (!cat->cur_desktop[0]) {
            snprintf(cat->cur_name, sizeof(cat->cur_name), "Not set");
            continue;
        }
        bool found = false;
        for (int j = 0; j < cat->n_cands; j++) {
            if (strcmp(cat->cands[j].desktop_id, cat->cur_desktop) == 0) {
                memcpy(cat->cur_name, cat->cands[j].name, sizeof(cat->cur_name));
                cat->cur_name[sizeof(cat->cur_name) - 1] = '\0';
                found = true;
                break;
            }
        }
        if (!found) {
            memcpy(cat->cur_name, cat->cur_desktop, sizeof(cat->cur_name) - 1);
            cat->cur_name[sizeof(cat->cur_name) - 1] = '\0';
            char *dot = strstr(cat->cur_name, ".desktop");
            if (dot) *dot = '\0';
            add_cand(cat, cat->cur_desktop, cat->cur_name);
        }
    }
}

/* Filter core session plumbing & systemd-managed services shown under Background Services */
static bool is_hidden_autostart_cmd(const char *cmd) {
    if (strstr(cmd, "dbus-update-activation-environment")) return true;
    if (strstr(cmd, "polkit-wl")) return true;
    if (strstr(cmd, "wlnotify.service")) return true;
    if (strstr(cmd, "wllink.service")) return true;
    if (strstr(cmd, "battery-notify")) return true;
    return false;
}

static void humanize_exec(const char *cmd, char *out, size_t sz) {
    if (strstr(cmd, "wlbar")) snprintf(out, sz, "Status Bar (wlbar)");
    else if (strstr(cmd, "kanshi")) snprintf(out, sz, "Display Hotplug (kanshi)");
    else if (strstr(cmd, "swaybg")) snprintf(out, sz, "Wallpaper Renderer (swaybg)");
    else if (strstr(cmd, "swayidle")) snprintf(out, sz, "Idle Daemon (swayidle)");
    else if (strstr(cmd, "cliphist")) snprintf(out, sz, "Clipboard History (cliphist)");
    else if (strstr(cmd, "wl-clip-persist")) snprintf(out, sz, "Clipboard Persistence");
    else if (strstr(cmd, "bt-notify")) snprintf(out, sz, "Bluetooth Notifications");
    else if (strstr(cmd, "wg-autoconnect")) snprintf(out, sz, "WireGuard Auto-Connect");
    else snprintf(out, sz, "%.56s", cmd);
}

static void load_autostart(AppsState *as) {
    as->n_autostart = 0;
    char path[PATH_MAX];
    util_cfg_path(path, sizeof(path), "mango/config.conf");
    FILE *f = fopen(path, "r");
    if (!f) return;

    char line[1024];
    int lno = 0;
    while (fgets(line, sizeof(line), f)) {
        lno++;
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        bool enabled = false;
        const char *cmd = NULL;
        if (strncmp(p, "exec_once=", 10) == 0) {
            enabled = true;
            cmd = p + 10;
        } else if (strncmp(p, "# [wlset-off] exec_once=", 24) == 0) {
            enabled = false;
            cmd = p + 24;
        } else {
            continue;
        }
        char trimmed[256];
        snprintf(trimmed, sizeof(trimmed), "%.255s", cmd);
        util_trim_ws(trimmed);
        if (!trimmed[0] || is_hidden_autostart_cmd(trimmed)) continue;

        if (as->n_autostart >= MAX_AUTOSTART_ITEMS) break;
        AutostartEntry *ae = &as->autostart[as->n_autostart++];
        memset(ae, 0, sizeof(*ae));
        ae->line_no = lno;
        ae->enabled = enabled;
        memcpy(ae->cmd, trimmed, sizeof(ae->cmd));
        humanize_exec(trimmed, ae->label, sizeof(ae->label));
    }
    fclose(f);
}

static void load_user_units(AppsState *as) {
    static const struct { const char *unit; const char *label; } WATCHED[] = {
        { "wllink.service",       "Phone Link Daemon" },
        { "wlnotify.service",     "Notification Daemon" },
        { "battery-notify.timer", "Battery Monitor Timer" },
    };
    as->n_units = 0;
    for (int i = 0; i < (int)(sizeof(WATCHED) / sizeof(WATCHED[0])) && as->n_units < MAX_USER_UNITS; i++) {
        UserUnitEntry *u = &as->units[as->n_units++];
        snprintf(u->unit, sizeof(u->unit), "%.63s", WATCHED[i].unit);
        snprintf(u->label, sizeof(u->label), "%.63s", WATCHED[i].label);
        char *av_a[] = { "systemctl", "--user", "is-active", "--quiet", (char *)WATCHED[i].unit, NULL };
        char *av_e[] = { "systemctl", "--user", "is-enabled", "--quiet", (char *)WATCHED[i].unit, NULL };
        u->active = (util_run_wait_rc(av_a) == 0);
        u->enabled = (util_run_wait_rc(av_e) == 0);
    }
}

void apps_state_load(AppsState *as) {
    if (!as) return;
    memset(as, 0, sizeof(*as));
    load_default_apps(as);
    load_autostart(as);
    load_user_units(as);
    as->loaded = true;
}

void apps_reload_autostart(AppsState *as) {
    if (!as) return;
    load_autostart(as);
}

bool apps_set_default(AppsState *as, int cat_idx, int cand_idx) {
    if (!as || cat_idx < 0 || cat_idx >= as->n_cats) return false;
    DefaultAppCat *cat = &as->cats[cat_idx];
    if (cand_idx < 0 || cand_idx >= cat->n_cands) return false;
    const char *desk = cat->cands[cand_idx].desktop_id;

    char path[PATH_MAX];
    if (CAT_DEFS[cat_idx].mimes[0] == NULL) {
        util_cfg_path(path, sizeof(path), "xdg-terminals.list");
        char buf[512];
        int n = snprintf(buf, sizeof(buf), "# Default terminal preference for xdg-terminal-exec\n%s\n", desk);
        if (n <= 0 || !util_write_atomic(path, buf, (size_t)n)) return false;
    } else {
        util_cfg_path(path, sizeof(path), "mimeapps.list");
        FILE *f = fopen(path, "r");
        size_t cap = 16384, len = 0;
        char *out = malloc(cap);
        if (!out) { if (f) fclose(f); return false; }

        bool seen[8] = {0};
        bool had_def_sec = false, in_def = false;
        if (f) {
            char line[1024];
            while (fgets(line, sizeof(line), f)) {
                char work[1024];
                snprintf(work, sizeof(work), "%s", line);
                char *p = work;
                while (*p && isspace((unsigned char)*p)) p++;
                if (*p == '[') {
                    if (in_def) {
                        for (int m = 0; CAT_DEFS[cat_idx].mimes[m]; m++) {
                            if (seen[m]) continue;
                            char nl[256];
                            int wn = snprintf(nl, sizeof(nl), "%s=%s\n", CAT_DEFS[cat_idx].mimes[m], desk);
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
                            seen[m] = true;
                        }
                    }
                    in_def = (strncmp(p, "[Default Applications]", 22) == 0);
                    if (in_def) had_def_sec = true;
                }
                const char *src = line;
                char repl[256];
                if (in_def && *p && *p != '#' && *p != '[') {
                    char *eq = strchr(p, '=');
                    if (eq) {
                        *eq = '\0';
                        util_trim_ws(p);
                        for (int m = 0; CAT_DEFS[cat_idx].mimes[m]; m++) {
                            if (strcmp(p, CAT_DEFS[cat_idx].mimes[m]) == 0) {
                                snprintf(repl, sizeof(repl), "%s=%s\n", CAT_DEFS[cat_idx].mimes[m], desk);
                                src = repl;
                                seen[m] = true;
                                break;
                            }
                        }
                    }
                }
                size_t ll = strlen(src);
                if (len + ll + 1 >= cap) {
                    cap = (cap + ll) * 2;
                    char *nb = realloc(out, cap);
                    if (!nb) { free(out); fclose(f); return false; }
                    out = nb;
                }
                memcpy(out + len, src, ll);
                len += ll;
            }
            fclose(f);
        }
        if (!had_def_sec) {
            const char *hdr = "\n[Default Applications]\n";
            size_t hl = strlen(hdr);
            if (len + hl + 512 >= cap) {
                cap += 1024;
                char *nb = realloc(out, cap);
                if (!nb) { free(out); return false; }
                out = nb;
            }
            memcpy(out + len, hdr, hl);
            len += hl;
        }
        for (int m = 0; CAT_DEFS[cat_idx].mimes[m]; m++) {
            if (seen[m]) continue;
            char nl[256];
            int wn = snprintf(nl, sizeof(nl), "%s=%s\n", CAT_DEFS[cat_idx].mimes[m], desk);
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
        out[len] = '\0';
        bool ok = util_write_atomic(path, out, len);
        free(out);
        if (!ok) return false;
    }

    memcpy(cat->cur_desktop, cat->cands[cand_idx].desktop_id, sizeof(cat->cur_desktop));
    cat->cur_desktop[sizeof(cat->cur_desktop) - 1] = '\0';
    memcpy(cat->cur_name, cat->cands[cand_idx].name, sizeof(cat->cur_name));
    cat->cur_name[sizeof(cat->cur_name) - 1] = '\0';
    return true;
}

bool apps_toggle_autostart(AppsState *as, int idx) {
    if (!as || idx < 0 || idx >= as->n_autostart) return false;
    AutostartEntry *ae = &as->autostart[idx];
    char path[PATH_MAX];
    util_cfg_path(path, sizeof(path), "mango/config.conf");
    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t cap = 32768, len = 0;
    char *out = malloc(cap);
    if (!out) { fclose(f); return false; }

    char line[1024];
    int lno = 0;
    bool next_en = !ae->enabled;
    while (fgets(line, sizeof(line), f)) {
        lno++;
        const char *src = line;
        char repl[512];
        if (lno == ae->line_no) {
            if (next_en) snprintf(repl, sizeof(repl), "exec_once=%s\n", ae->cmd);
            else snprintf(repl, sizeof(repl), "# [wlset-off] exec_once=%s\n", ae->cmd);
            src = repl;
        }
        size_t ll = strlen(src);
        if (len + ll + 1 >= cap) {
            cap = (cap + ll) * 2;
            char *nb = realloc(out, cap);
            if (!nb) { free(out); fclose(f); return false; }
            out = nb;
        }
        memcpy(out + len, src, ll);
        len += ll;
    }
    fclose(f);
    out[len] = '\0';

    char test_p[PATH_MAX];
    bool ok = util_write_temp_file("wlset-autostart", out, len, test_p, sizeof(test_p)) &&
              mango_cfg_validate_file(test_p);
    if (test_p[0]) unlink(test_p);
    if (ok) ok = util_write_atomic(path, out, len);
    free(out);
    if (ok) ae->enabled = next_en;
    return ok;
}

bool apps_toggle_unit(AppsState *as, int idx) {
    if (!as || idx < 0 || idx >= as->n_units) return false;
    UserUnitEntry *u = &as->units[idx];
    const char *act = u->active ? "disable" : "enable";
    char *av[] = { "systemctl", "--user", (char *)act, "--now", u->unit, NULL };
    util_spawn_bg(av);
    u->active = !u->active;
    u->enabled = u->active;
    return true;
}
