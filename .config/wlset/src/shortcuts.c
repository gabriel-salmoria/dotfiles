#define _GNU_SOURCE
#include "shortcuts.h"
#include "mango_cfg.h"
#include "util.h"
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void humanize_bind(MangoBind *b) {
    char a[64], r[256];
    memcpy(a, b->action, sizeof(a));
    memcpy(r, b->args, sizeof(r));
    a[sizeof(a) - 1] = '\0';
    r[sizeof(r) - 1] = '\0';
    if (strcmp(a, "spawn") == 0 || strcmp(a, "spawn_shell") == 0) {
        if (strstr(r, "wlfm")) snprintf(b->label, sizeof(b->label), "File Manager (wlfm)");
        else if (strstr(r, "wlspot")) snprintf(b->label, sizeof(b->label), "Music (wlspot)");
        else if (strstr(r, "wlplay")) snprintf(b->label, sizeof(b->label), "Games (wlplay)");
        else if (strstr(r, "wlset")) snprintf(b->label, sizeof(b->label), "System Settings (wlset)");
        else if (strstr(r, "delta-app")) snprintf(b->label, sizeof(b->label), "Delta");
        else if (strstr(r, "apppick")) snprintf(b->label, sizeof(b->label), "App Launcher");
        else if (strstr(r, "clippick")) snprintf(b->label, sizeof(b->label), "Clipboard History");
        else if (strstr(r, "lockwl")) snprintf(b->label, sizeof(b->label), "Lock Screen");
        else if (strstr(r, "wallpick --prev")) snprintf(b->label, sizeof(b->label), "Previous Wallpaper");
        else if (strstr(r, "wallpick --next")) snprintf(b->label, sizeof(b->label), "Next Wallpaper");
        else if (strstr(r, "wallpick")) snprintf(b->label, sizeof(b->label), "Wallpaper Picker");
        else if (strstr(r, "wlnotifypick")) snprintf(b->label, sizeof(b->label), "Notification Center");
        else if (strstr(r, "wlnotifyctl dnd")) snprintf(b->label, sizeof(b->label), "Toggle Do Not Disturb");
        else if (strstr(r, "syspick --toggle-awake")) snprintf(b->label, sizeof(b->label), "Toggle Keep Awake");
        else if (strstr(r, "syspick --displays")) snprintf(b->label, sizeof(b->label), "Display Mode Picker");
        else if (strstr(r, "syspick --center")) snprintf(b->label, sizeof(b->label), "System Menu");
        else if (strstr(r, "shotpick --draw")) snprintf(b->label, sizeof(b->label), "Screenshot & Annotate");
        else if (strstr(r, "shotpick --record")) snprintf(b->label, sizeof(b->label), "Screen Recording");
        else if (strstr(r, "shotpick --save-full")) snprintf(b->label, sizeof(b->label), "Full Screenshot");
        else if (strstr(r, "shotpick")) snprintf(b->label, sizeof(b->label), "Screenshot Region");
        else if (strstr(r, "wlbar")) snprintf(b->label, sizeof(b->label), "Toggle Status Bar");
        else if (strstr(r, "btop")) snprintf(b->label, sizeof(b->label), "System Monitor (btop)");
        else if (strstr(r, "helium-browser")) snprintf(b->label, sizeof(b->label), "Browser (Helium)");
        else if (strstr(r, "zeditor")) snprintf(b->label, sizeof(b->label), "Code Editor (Zed)");
        else if (strcmp(r, "foot") == 0) snprintf(b->label, sizeof(b->label), "Terminal (foot)");
        else if (strstr(r, "brightnessctl set +")) snprintf(b->label, sizeof(b->label), "Brightness Up");
        else if (strstr(r, "brightnessctl set 5%-")) snprintf(b->label, sizeof(b->label), "Brightness Down");
        else if (strstr(r, "DEFAULT_AUDIO_SINK@ 5%+")) snprintf(b->label, sizeof(b->label), "Volume Up");
        else if (strstr(r, "DEFAULT_AUDIO_SINK@ 5%-")) snprintf(b->label, sizeof(b->label), "Volume Down");
        else if (strstr(r, "DEFAULT_AUDIO_SINK@ toggle")) snprintf(b->label, sizeof(b->label), "Mute Output");
        else if (strstr(r, "DEFAULT_AUDIO_SOURCE@ toggle")) snprintf(b->label, sizeof(b->label), "Mute Microphone");
        else if (strstr(r, "playerctl play-pause")) snprintf(b->label, sizeof(b->label), "Media Play / Pause");
        else if (strstr(r, "playerctl next")) snprintf(b->label, sizeof(b->label), "Media Next Track");
        else if (strstr(r, "playerctl previous")) snprintf(b->label, sizeof(b->label), "Media Previous Track");
        else if (strstr(r, "fuzzel")) snprintf(b->label, sizeof(b->label), "File Finder (fuzzel)");
        else {
            const char *base = strrchr(r, '/');
            snprintf(b->label, sizeof(b->label), "Launch %.70s", base ? base + 1 : r);
        }
        return;
    }
    if (strcmp(a, "killclient") == 0) snprintf(b->label, sizeof(b->label), "Close Window");
    else if (strcmp(a, "quit") == 0) snprintf(b->label, sizeof(b->label), "Exit Compositor");
    else if (strcmp(a, "togglefloating") == 0) snprintf(b->label, sizeof(b->label), "Toggle Floating");
    else if (strcmp(a, "togglefullscreen") == 0) snprintf(b->label, sizeof(b->label), "Toggle Fullscreen");
    else if (strcmp(a, "toggleglobal") == 0) snprintf(b->label, sizeof(b->label), "Pin Window Globally");
    else if (strcmp(a, "switch_layout") == 0) snprintf(b->label, sizeof(b->label), "Cycle Tiling Layout");
    else if (strcmp(a, "toggleoverview") == 0) snprintf(b->label, sizeof(b->label), "Toggle Overview");
    else if (strcmp(a, "reload_config") == 0) snprintf(b->label, sizeof(b->label), "Reload MangoWM Config");
    else if (strcmp(a, "focusdir") == 0) snprintf(b->label, sizeof(b->label), "Focus %.24s", r);
    else if (strcmp(a, "focusstack") == 0) snprintf(b->label, sizeof(b->label), "Cycle Focus (%.24s)", r);
    else if (strcmp(a, "resizewin") == 0) {
        if (strncmp(r, "-", 1) == 0) snprintf(b->label, sizeof(b->label), "Resize Window Left");
        else if (strncmp(r, "+", 1) == 0) snprintf(b->label, sizeof(b->label), "Resize Window Right");
        else if (strstr(r, ",-")) snprintf(b->label, sizeof(b->label), "Resize Window Up");
        else if (strstr(r, ",+")) snprintf(b->label, sizeof(b->label), "Resize Window Down");
        else snprintf(b->label, sizeof(b->label), "Resize Window (%.24s)", r);
    }
    else if (strcmp(a, "exchange_client") == 0) snprintf(b->label, sizeof(b->label), "Swap Window %.24s", r);
    else if (strcmp(a, "minimized") == 0) snprintf(b->label, sizeof(b->label), "Minimize to Scratchpad");
    else if (strcmp(a, "toggle_scratchpad") == 0) snprintf(b->label, sizeof(b->label), "Toggle Scratchpad");
    else if (strcmp(a, "toggle_named_scratchpad") == 0) snprintf(b->label, sizeof(b->label), "Scratchpad Terminal");
    else if (strcmp(a, "view") == 0) snprintf(b->label, sizeof(b->label), "Switch to Workspace %d", atoi(r));
    else if (strcmp(a, "tag") == 0) snprintf(b->label, sizeof(b->label), "Move Window to Workspace %d", atoi(r));
    else if (strcmp(a, "viewtoleft") == 0) snprintf(b->label, sizeof(b->label), "Previous Workspace");
    else if (strcmp(a, "viewtoright") == 0) snprintf(b->label, sizeof(b->label), "Next Workspace");
    else if (r[0]) snprintf(b->label, sizeof(b->label), "%.40s %.40s", a, r);
    else snprintf(b->label, sizeof(b->label), "%.80s", a);
}

static void load_mango_binds(ShortcutStore *ss) {
    ss->n_binds = 0;
    char path[PATH_MAX];
    util_cfg_path(path, sizeof(path), "mango/config.conf");
    FILE *f = fopen(path, "r");
    if (!f) return;

    char sec[48] = "General";
    char line[1024];
    int lno = 0;
    while (fgets(line, sizeof(line), f)) {
        lno++;
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (strncmp(p, "# ---", 5) == 0) {
            char *s = p + 5;
            while (*s && isspace((unsigned char)*s)) s++;
            char *e = strstr(s, "---");
            if (e) *e = '\0';
            util_trim_ws(s);
            char *par = strchr(s, '(');
            if (par) { *par = '\0'; util_trim_ws(s); }
            if (*s) snprintf(sec, sizeof(sec), "%.47s", s);
            continue;
        }
        if (strncmp(p, "bind=", 5) != 0) continue;
        if (ss->n_binds >= MAX_MANGO_BINDS) continue;

        char work[1024];
        snprintf(work, sizeof(work), "%s", p + 5);
        util_trim_ws(work);
        char *c1 = strchr(work, ',');
        if (!c1) continue;
        *c1 = '\0';
        char *c2 = strchr(c1 + 1, ',');
        if (!c2) continue;
        *c2 = '\0';
        char *c3 = strchr(c2 + 1, ',');
        if (c3) *c3 = '\0';

        MangoBind *b = &ss->binds[ss->n_binds++];
        memset(b, 0, sizeof(*b));
        b->line_no = lno;
        snprintf(b->section, sizeof(b->section), "%.47s", sec);
        snprintf(b->mods, sizeof(b->mods), "%.47s", work);
        snprintf(b->key, sizeof(b->key), "%.47s", c1 + 1);
        snprintf(b->action, sizeof(b->action), "%.63s", c2 + 1);
        if (c3) snprintf(b->args, sizeof(b->args), "%.255s", c3 + 1);
        util_trim_ws(b->mods);
        util_trim_ws(b->key);
        util_trim_ws(b->action);
        util_trim_ws(b->args);
        humanize_bind(b);
    }
    fclose(f);
}

static void load_phone_binds(ShortcutStore *ss) {
    ss->n_phone = 0;
    char path[PATH_MAX];
    util_cfg_path(path, sizeof(path), "wllink/shortcuts.conf");
    FILE *f = fopen(path, "r");
    if (!f) return;

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '#' || !*p) continue;
        char *bar = strchr(p, '|');
        if (!bar || ss->n_phone >= MAX_PHONE_BINDS) continue;
        *bar = '\0';
        char *lhs = p, *rhs = bar + 1;
        util_trim_ws(lhs);
        util_trim_ws(rhs);
        if (!*lhs || !*rhs) continue;
        PhoneBind *pb = &ss->phone[ss->n_phone++];
        snprintf(pb->label, sizeof(pb->label), "%.47s", lhs);
        snprintf(pb->target, sizeof(pb->target), "%.95s", rhs);
    }
    fclose(f);
}

void shortcuts_load(ShortcutStore *ss) {
    if (!ss) return;
    memset(ss, 0, sizeof(*ss));
    load_mango_binds(ss);
    load_phone_binds(ss);
    ss->loaded = true;
}

int shortcuts_find_conflict(const ShortcutStore *ss, int ignore_idx, const char *mods, const char *key) {
    if (!ss || !mods || !key) return -1;
    for (int i = 0; i < ss->n_binds; i++) {
        if (i == ignore_idx) continue;
        if (strcasecmp(ss->binds[i].mods, mods) == 0 && strcasecmp(ss->binds[i].key, key) == 0) {
            return i;
        }
    }
    return -1;
}

bool shortcuts_update_mango_bind(ShortcutStore *ss, int idx, const char *new_mods, const char *new_key) {
    if (!ss || idx < 0 || idx >= ss->n_binds || !new_mods || !new_key || !*new_key) return false;
    int target_line = ss->binds[idx].line_no;
    char path[PATH_MAX];
    util_cfg_path(path, sizeof(path), "mango/config.conf");

    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t cap = 32768, len = 0;
    char *out = malloc(cap);
    if (!out) { fclose(f); return false; }

    char line[1024];
    int lno = 0;
    bool replaced = false;
    while (fgets(line, sizeof(line), f)) {
        lno++;
        const char *src = line;
        char repl[512];
        if (lno == target_line && strncmp(line, "bind=", 5) == 0) {
            if (ss->binds[idx].args[0]) {
                snprintf(repl, sizeof(repl), "bind=%s,%s,%s,%s\n",
                         new_mods, new_key, ss->binds[idx].action, ss->binds[idx].args);
            } else {
                snprintf(repl, sizeof(repl), "bind=%s,%s,%s\n",
                         new_mods, new_key, ss->binds[idx].action);
            }
            src = repl;
            replaced = true;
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

    if (!replaced) { free(out); return false; }

    char test_p[PATH_MAX];
    bool ok = util_write_temp_file("wlset-mango", out, len, test_p, sizeof(test_p)) &&
              mango_cfg_validate_file(test_p);
    if (test_p[0]) unlink(test_p);
    if (!ok) { free(out); return false; }

    ok = util_write_atomic(path, out, len);
    free(out);
    if (!ok) return false;

    snprintf(ss->binds[idx].mods, sizeof(ss->binds[idx].mods), "%.47s", new_mods);
    snprintf(ss->binds[idx].key, sizeof(ss->binds[idx].key), "%.47s", new_key);
    if (!getenv("WLSET_NO_RELOAD")) {
        char *av[] = { "mmsg", "dispatch", "reload_config", NULL };
        util_run_wait_rc(av);
    }
    return true;
}

static bool save_phone_binds(ShortcutStore *ss) {
    char path[PATH_MAX];
    util_cfg_path(path, sizeof(path), "wllink/shortcuts.conf");
    char buf[4096];
    int n = snprintf(buf, sizeof(buf),
        "# wllink extensible shortcuts — synced automatically to your phone on connect\n"
        "# Managed by wlset (live reload via wllink-ctl reload)\n");
    for (int i = 0; i < ss->n_phone && n > 0 && (size_t)n < sizeof(buf) - 160; i++) {
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, "%-8s | %s\n",
                      ss->phone[i].label, ss->phone[i].target);
    }
    if (n <= 0 || !util_write_atomic(path, buf, (size_t)n)) return false;

    if (!getenv("WLSET_NO_RELOAD")) {
        char ctl[PATH_MAX];
        util_bin_path(ctl, sizeof(ctl), "wllink-ctl");
        if (access(ctl, X_OK) == 0) {
            char *av[] = { ctl, "reload", NULL };
            util_run_wait_rc(av);
        }
    }
    return true;
}

bool shortcuts_phone_move(ShortcutStore *ss, int idx, int delta) {
    if (!ss || idx < 0 || idx >= ss->n_phone) return false;
    int dst = idx + delta;
    if (dst < 0 || dst >= ss->n_phone) return false;
    PhoneBind tmp = ss->phone[idx];
    ss->phone[idx] = ss->phone[dst];
    ss->phone[dst] = tmp;
    return save_phone_binds(ss);
}

bool shortcuts_phone_remove(ShortcutStore *ss, int idx) {
    if (!ss || idx < 0 || idx >= ss->n_phone) return false;
    for (int i = idx; i < ss->n_phone - 1; i++) ss->phone[i] = ss->phone[i + 1];
    ss->n_phone--;
    return save_phone_binds(ss);
}

bool shortcuts_phone_add(ShortcutStore *ss, const char *label, const char *target) {
    if (!ss || ss->n_phone >= MAX_PHONE_BINDS || !label || !target) return false;
    char lbuf[48], tbuf[96];
    snprintf(lbuf, sizeof(lbuf), "%.47s", label);
    snprintf(tbuf, sizeof(tbuf), "%.95s", target);
    for (char *p = lbuf; *p; p++) if (*p == '|' || *p == '\r' || *p == '\n') *p = ' ';
    for (char *p = tbuf; *p; p++) if (*p == '|' || *p == '\r' || *p == '\n') *p = ' ';
    util_trim_ws(lbuf);
    util_trim_ws(tbuf);
    if (!lbuf[0] || !tbuf[0]) return false;
    PhoneBind *pb = &ss->phone[ss->n_phone++];
    memcpy(pb->label, lbuf, sizeof(pb->label));
    memcpy(pb->target, tbuf, sizeof(pb->target));
    return save_phone_binds(ss);
}
