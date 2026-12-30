#define _GNU_SOURCE
#include "displays.h"
#include "util.h"
#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <yyjson.h>

static int parse_transform(const char *s) {
    if (!s) return 0;
    if (strcmp(s, "90") == 0) return 1;
    if (strcmp(s, "180") == 0) return 2;
    if (strcmp(s, "270") == 0) return 3;
    return 0;
}

static const char *transform_str(int tr) {
    switch (tr) {
    case 1: return "90";
    case 2: return "180";
    case 3: return "270";
    default: return "normal";
    }
}

void display_logical_size(const DisplayOut *o, int *out_w, int *out_h) {
    int pw = 1920, ph = 1080;
    if (o->cur_mode_idx >= 0 && o->cur_mode_idx < o->n_modes) {
        pw = o->modes[o->cur_mode_idx].width;
        ph = o->modes[o->cur_mode_idx].height;
    } else if (o->n_modes > 0) {
        pw = o->modes[0].width;
        ph = o->modes[0].height;
    }
    if (o->transform == 1 || o->transform == 3) {
        int tmp = pw; pw = ph; ph = tmp;
    }
    double sc = o->scale > 0.1 ? o->scale : 1.0;
    if (out_w) *out_w = (int)lround((double)pw / sc);
    if (out_h) *out_h = (int)lround((double)ph / sc);
}

void displays_virtual_bounds(const DisplayOut *arr, int n, int *min_x, int *min_y, int *max_x, int *max_y) {
    bool any = false;
    int lx = 0, ly = 0, rx = 0, ry = 0;
    for (int i = 0; i < n; i++) {
        if (!arr[i].enabled) continue;
        int w, h;
        display_logical_size(&arr[i], &w, &h);
        if (!any) {
            lx = arr[i].pos_x; ly = arr[i].pos_y;
            rx = arr[i].pos_x + w; ry = arr[i].pos_y + h;
            any = true;
        } else {
            if (arr[i].pos_x < lx) lx = arr[i].pos_x;
            if (arr[i].pos_y < ly) ly = arr[i].pos_y;
            if (arr[i].pos_x + w > rx) rx = arr[i].pos_x + w;
            if (arr[i].pos_y + h > ry) ry = arr[i].pos_y + h;
        }
    }
    if (min_x) *min_x = lx;
    if (min_y) *min_y = ly;
    if (max_x) *max_x = rx;
    if (max_y) *max_y = ry;
}

void displays_normalize_origin(DisplayOut *arr, int n) {
    int mx = 0, my = 0;
    displays_virtual_bounds(arr, n, &mx, &my, NULL, NULL);
    for (int i = 0; i < n; i++) {
        if (!arr[i].enabled) continue;
        arr[i].pos_x -= mx;
        arr[i].pos_y -= my;
    }
}

void displays_snap_output(DisplayOut *arr, int n, int idx) {
    if (idx < 0 || idx >= n || !arr[idx].enabled) return;
    int aw, ah;
    display_logical_size(&arr[idx], &aw, &ah);
    const int snap = 100;

    for (int j = 0; j < n; j++) {
        if (j == idx || !arr[j].enabled) continue;
        int bw, bh;
        display_logical_size(&arr[j], &bw, &bh);
        int bx = arr[j].pos_x, by = arr[j].pos_y;

        /* Horizontal edge snaps */
        if (abs(arr[idx].pos_x - (bx + bw)) < snap) arr[idx].pos_x = bx + bw;
        else if (abs((arr[idx].pos_x + aw) - bx) < snap) arr[idx].pos_x = bx - aw;
        else if (abs(arr[idx].pos_x - bx) < snap) arr[idx].pos_x = bx;
        else if (abs((arr[idx].pos_x + aw) - (bx + bw)) < snap) arr[idx].pos_x = bx + bw - aw;

        /* Vertical edge snaps */
        if (abs(arr[idx].pos_y - (by + bh)) < snap) arr[idx].pos_y = by + bh;
        else if (abs((arr[idx].pos_y + ah) - by) < snap) arr[idx].pos_y = by - ah;
        else if (abs(arr[idx].pos_y - by) < snap) arr[idx].pos_y = by;
        else if (abs((arr[idx].pos_y + ah) - (by + bh)) < snap) arr[idx].pos_y = by + bh - ah;
    }
}

static void load_kanshi_profiles(DisplayState *ds) {
    ds->n_kanshi = 0;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char path[PATH_MAX];
    if (xdg && xdg[0]) snprintf(path, sizeof(path), "%s/kanshi/config", xdg);
    else snprintf(path, sizeof(path), "%s/.config/kanshi/config", home ? home : "/tmp");

    FILE *f = fopen(path, "r");
    if (!f) return;

    KanshiProfile *cur = NULL;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '#' || !*p) continue;
        if (strncmp(p, "profile", 7) == 0 && (isspace((unsigned char)p[7]) || p[7] == '{')) {
            if (ds->n_kanshi >= MAX_KANSHI_PROFS) { cur = NULL; continue; }
            cur = &ds->kanshi[ds->n_kanshi++];
            memset(cur, 0, sizeof(*cur));
            char *q = p + 7;
            while (*q && isspace((unsigned char)*q)) q++;
            char *brace = strchr(q, '{');
            if (brace) *brace = '\0';
            size_t nl = strlen(q);
            while (nl > 0 && isspace((unsigned char)q[nl - 1])) q[--nl] = '\0';
            snprintf(cur->name, sizeof(cur->name), "%s", *q ? q : "default");
        } else if (*p == '}') {
            cur = NULL;
        } else if (cur && strncmp(p, "output", 6) == 0 && isspace((unsigned char)p[6])) {
            char *q = p + 6;
            while (*q && isspace((unsigned char)*q)) q++;
            char outname[32] = {0};
            int k = 0;
            while (*q && !isspace((unsigned char)*q) && k < 31) outname[k++] = *q++;
            if (outname[0]) {
                size_t sl = strlen(cur->summary);
                snprintf(cur->summary + sl, sizeof(cur->summary) - sl, "%s%s", sl ? " + " : "", outname);
            }
        }
    }
    fclose(f);

    /* Mark profile active if its output names match current live enabled outputs */
    char live_sum[128] = {0};
    for (int i = 0; i < ds->n_outputs; i++) {
        if (!ds->live[i].enabled) continue;
        size_t sl = strlen(live_sum);
        snprintf(live_sum + sl, sizeof(live_sum) - sl, "%s%s", sl ? " + " : "", ds->live[i].name);
    }
    for (int i = 0; i < ds->n_kanshi; i++) {
        ds->kanshi[i].active = (live_sum[0] && strcmp(ds->kanshi[i].summary, live_sum) == 0);
    }
}

bool displays_reload(DisplayState *ds) {
    if (!ds) return false;
    FILE *fp = popen("wlr-randr --json 2>/dev/null", "r");
    if (!fp) return false;

    size_t cap = 16384, len = 0;
    char *buf = malloc(cap);
    if (!buf) { pclose(fp); return false; }
    size_t nr;
    while ((nr = fread(buf + len, 1, cap - len - 1, fp)) > 0) {
        len += nr;
        if (len + 1024 >= cap) {
            cap *= 2;
            char *nb = realloc(buf, cap);
            if (!nb) break;
            buf = nb;
        }
    }
    pclose(fp);
    buf[len] = '\0';

    yyjson_doc *doc = yyjson_read(buf, len, 0);
    free(buf);
    if (!doc) return false;

    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_arr(root)) { yyjson_doc_free(doc); return false; }

    char prev_sel[32] = {0};
    if (ds->selected_idx >= 0 && ds->selected_idx < ds->n_outputs) {
        snprintf(prev_sel, sizeof(prev_sel), "%s", ds->live[ds->selected_idx].name);
    }

    int count = 0;
    size_t idx, max;
    yyjson_val *item;
    yyjson_arr_foreach(root, idx, max, item) {
        if (count >= MAX_OUTPUTS) break;
        DisplayOut *o = &ds->live[count];
        memset(o, 0, sizeof(*o));
        const char *name = yyjson_get_str(yyjson_obj_get(item, "name"));
        const char *make = yyjson_get_str(yyjson_obj_get(item, "make"));
        const char *model = yyjson_get_str(yyjson_obj_get(item, "model"));
        const char *desc = yyjson_get_str(yyjson_obj_get(item, "description"));
        snprintf(o->name, sizeof(o->name), "%s", name ? name : "OUT");
        snprintf(o->make, sizeof(o->make), "%s", make ? make : "");
        snprintf(o->model, sizeof(o->model), "%s", model ? model : "");
        snprintf(o->description, sizeof(o->description), "%s", desc ? desc : "");
        o->enabled = yyjson_get_bool(yyjson_obj_get(item, "enabled"));
        yyjson_val *pos = yyjson_obj_get(item, "position");
        if (pos) {
            o->pos_x = yyjson_get_int(yyjson_obj_get(pos, "x"));
            o->pos_y = yyjson_get_int(yyjson_obj_get(pos, "y"));
        }
        double sc = yyjson_get_num(yyjson_obj_get(item, "scale"));
        o->scale = sc > 0.1 ? sc : 1.0;
        o->transform = parse_transform(yyjson_get_str(yyjson_obj_get(item, "transform")));
        o->adaptive_sync = yyjson_get_bool(yyjson_obj_get(item, "adaptive_sync"));
        o->cur_mode_idx = 0;

        yyjson_val *modes = yyjson_obj_get(item, "modes");
        if (yyjson_is_arr(modes)) {
            size_t mi, mmax;
            yyjson_val *mv;
            yyjson_arr_foreach(modes, mi, mmax, mv) {
                if (o->n_modes >= MAX_MODES) break;
                OutputMode *m = &o->modes[o->n_modes];
                m->width = yyjson_get_int(yyjson_obj_get(mv, "width"));
                m->height = yyjson_get_int(yyjson_obj_get(mv, "height"));
                m->refresh = yyjson_get_num(yyjson_obj_get(mv, "refresh"));
                m->preferred = yyjson_get_bool(yyjson_obj_get(mv, "preferred"));
                m->current = yyjson_get_bool(yyjson_obj_get(mv, "current"));
                if (m->current) o->cur_mode_idx = o->n_modes;
                o->n_modes++;
            }
        }
        count++;
    }
    yyjson_doc_free(doc);

    ds->n_outputs = count;
    if (!ds->dirty) {
        memcpy(ds->draft, ds->live, sizeof(ds->live));
    }
    ds->selected_idx = 0;
    if (prev_sel[0]) {
        for (int i = 0; i < ds->n_outputs; i++) {
            if (strcmp(ds->live[i].name, prev_sel) == 0) { ds->selected_idx = i; break; }
        }
    }
    load_kanshi_profiles(ds);
    return count > 0;
}

void displays_init(DisplayState *ds) {
    memset(ds, 0, sizeof(*ds));
    displays_reload(ds);
}

void displays_discard_draft(DisplayState *ds) {
    if (!ds) return;
    memcpy(ds->draft, ds->live, sizeof(ds->live));
    ds->dirty = false;
}

static bool apply_config_array(const DisplayOut *arr, int n) {
    if (n <= 0) return false;
    char *argv[MAX_OUTPUTS * 14 + 4];
    char bufs[MAX_OUTPUTS * 6][64];
    int argc = 0, bi = 0;
    argv[argc++] = "wlr-randr";

    for (int i = 0; i < n; i++) {
        const DisplayOut *o = &arr[i];
        argv[argc++] = "--output";
        argv[argc++] = (char *)o->name;
        if (!o->enabled) {
            argv[argc++] = "--off";
            continue;
        }
        argv[argc++] = "--on";
        if (o->cur_mode_idx >= 0 && o->cur_mode_idx < o->n_modes) {
            const OutputMode *m = &o->modes[o->cur_mode_idx];
            snprintf(bufs[bi], sizeof(bufs[bi]), "%dx%d@%.6fHz", m->width, m->height, m->refresh);
            argv[argc++] = "--mode";
            argv[argc++] = bufs[bi++];
        }
        snprintf(bufs[bi], sizeof(bufs[bi]), "%d,%d", o->pos_x, o->pos_y);
        argv[argc++] = "--pos";
        argv[argc++] = bufs[bi++];

        snprintf(bufs[bi], sizeof(bufs[bi]), "%.2f", o->scale > 0.1 ? o->scale : 1.0);
        argv[argc++] = "--scale";
        argv[argc++] = bufs[bi++];

        argv[argc++] = "--transform";
        argv[argc++] = (char *)transform_str(o->transform);

        argv[argc++] = "--adaptive-sync";
        argv[argc++] = o->adaptive_sync ? "enabled" : "disabled";
    }
    argv[argc] = NULL;

    pid_t pid = fork();
    if (pid == 0) {
        freopen("/dev/null", "w", stdout);
        freopen("/dev/null", "w", stderr);
        execvp("wlr-randr", argv);
        _exit(127);
    }
    if (pid < 0) return false;
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

bool displays_set_primary_scale_now(DisplayState *ds, double scale) {
    if (!ds || ds->n_outputs <= 0) return false;
    int idx = 0;
    for (int i = 0; i < ds->n_outputs; i++) {
        if (strcmp(ds->live[i].name, "eDP-1") == 0) { idx = i; break; }
    }
    char sc[16];
    snprintf(sc, sizeof(sc), "%.2f", scale);
    char *av[] = { "wlr-randr", "--output", ds->live[idx].name, "--scale", sc, NULL };
    bool ok = (util_run_wait_rc(av) == 0);
    if (ok) {
        ds->live[idx].scale = scale;
        ds->draft[idx].scale = scale;
    }
    return ok;
}

bool displays_switch_kanshi_profile(DisplayState *ds, int idx) {
    if (!ds || idx < 0 || idx >= ds->n_kanshi || !ds->kanshi[idx].name[0]) return false;
    char *av[] = { "kanshictl", "switch", ds->kanshi[idx].name, NULL };
    if (util_run_wait_rc(av) != 0) return false;
    displays_reload(ds);
    return true;
}

bool displays_apply_draft(DisplayState *ds) {
    if (!ds || ds->n_outputs <= 0) return false;
    /* Safety: ensure at least one output remains enabled */
    int enabled_cnt = 0;
    for (int i = 0; i < ds->n_outputs; i++) if (ds->draft[i].enabled) enabled_cnt++;
    if (enabled_cnt == 0) return false;

    displays_normalize_origin(ds->draft, ds->n_outputs);
    memcpy(ds->backup, ds->live, sizeof(ds->live));
    if (!apply_config_array(ds->draft, ds->n_outputs)) return false;

    ds->dirty = false;
    displays_reload(ds);
    ds->confirm_pending = true;
    ds->confirm_sec_left = 10;
    return true;
}

void displays_confirm_keep(DisplayState *ds) {
    if (!ds) return;
    ds->confirm_pending = false;
    ds->confirm_sec_left = 0;
}

bool displays_revert_backup(DisplayState *ds) {
    if (!ds || !ds->confirm_pending) return false;
    ds->confirm_pending = false;
    ds->confirm_sec_left = 0;
    bool ok = apply_config_array(ds->backup, ds->n_outputs);
    ds->dirty = false;
    displays_reload(ds);
    return ok;
}

void displays_preset_extend(DisplayState *ds) {
    if (!ds || ds->n_outputs <= 0) return;
    int x = 0;
    for (int i = 0; i < ds->n_outputs; i++) {
        ds->draft[i].enabled = true;
        ds->draft[i].pos_x = x;
        ds->draft[i].pos_y = 0;
        int w, h;
        display_logical_size(&ds->draft[i], &w, &h);
        x += w;
    }
    ds->dirty = true;
}

void displays_preset_mirror(DisplayState *ds) {
    if (!ds || ds->n_outputs <= 0) return;
    for (int i = 0; i < ds->n_outputs; i++) {
        ds->draft[i].enabled = true;
        ds->draft[i].pos_x = 0;
        ds->draft[i].pos_y = 0;
    }
    ds->dirty = true;
}

void displays_preset_external_only(DisplayState *ds) {
    if (!ds || ds->n_outputs < 2) return;
    int x = 0;
    for (int i = 0; i < ds->n_outputs; i++) {
        bool is_int = (strncmp(ds->draft[i].name, "eDP", 3) == 0);
        ds->draft[i].enabled = !is_int;
        if (!is_int) {
            ds->draft[i].pos_x = x;
            ds->draft[i].pos_y = 0;
            int w, h;
            display_logical_size(&ds->draft[i], &w, &h);
            x += w;
        }
    }
    ds->dirty = true;
}

void displays_preset_laptop_only(DisplayState *ds) {
    if (!ds || ds->n_outputs <= 0) return;
    bool has_int = false;
    for (int i = 0; i < ds->n_outputs; i++) {
        if (strncmp(ds->draft[i].name, "eDP", 3) == 0) has_int = true;
    }
    if (!has_int) return;
    for (int i = 0; i < ds->n_outputs; i++) {
        bool is_int = (strncmp(ds->draft[i].name, "eDP", 3) == 0);
        ds->draft[i].enabled = is_int;
        if (is_int) { ds->draft[i].pos_x = 0; ds->draft[i].pos_y = 0; }
    }
    ds->dirty = true;
}

int display_unique_resolutions(const DisplayOut *o, int *ws, int *hs, int max_n) {
    if (!o) return 0;
    int n = 0;
    for (int i = 0; i < o->n_modes && n < max_n; i++) {
        bool dup = false;
        for (int j = 0; j < n; j++) {
            if (ws[j] == o->modes[i].width && hs[j] == o->modes[i].height) { dup = true; break; }
        }
        if (!dup) {
            ws[n] = o->modes[i].width;
            hs[n] = o->modes[i].height;
            n++;
        }
    }
    return n;
}

int display_refresh_rates_for_res(const DisplayOut *o, int w, int h, int *mode_idxs, int max_n) {
    if (!o) return 0;
    int n = 0;
    for (int i = 0; i < o->n_modes && n < max_n; i++) {
        if (o->modes[i].width == w && o->modes[i].height == h) {
            mode_idxs[n++] = i;
        }
    }
    return n;
}
