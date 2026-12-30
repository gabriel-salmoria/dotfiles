#define _GNU_SOURCE
#include "phone_cfg.h"
#include "util.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void phone_cfg_refresh(PhoneState *ps) {
    if (!ps) return;
    /* Preserve user-chosen camera preferences when camera is currently off */
    int prev_w = ps->cam_w > 0 ? ps->cam_w : 1280;
    int prev_h = ps->cam_h > 0 ? ps->cam_h : 720;
    int prev_fps = ps->cam_fps > 0 ? ps->cam_fps : 30;
    int prev_lens = ps->cam_lens;
    bool prev_torch = ps->cam_torch;

    memset(ps, 0, sizeof(*ps));
    ps->loaded = true;
    ps->battery = -1;
    ps->rtt_ms = -1;
    ps->cam_w = prev_w;
    ps->cam_h = prev_h;
    ps->cam_fps = prev_fps;
    ps->cam_lens = prev_lens;
    ps->cam_torch = prev_torch;

    char bin[PATH_MAX];
    util_bin_path(bin, sizeof(bin), "wllink-ctl");
    if (access(bin, X_OK) != 0) return;

    char *av[] = { bin, "status", NULL };
    char *raw = util_run_capture_argv(av);
    if (!raw) return;

    int live_w = 0, live_h = 0, live_fps = 0, live_lens = 0;
    bool live_torch = false;
    char *save = NULL;
    for (char *line = strtok_r(raw, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        size_t l = strlen(line);
        while (l > 0 && line[l - 1] == '\r') line[--l] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        ps->daemon_ok = true;
        if (strcmp(k, "connected") == 0) ps->connected = atoi(v) != 0;
        else if (strcmp(k, "peer_name") == 0) snprintf(ps->peer_name, sizeof(ps->peer_name), "%.63s", v);
        else if (strcmp(k, "transport") == 0) snprintf(ps->transport, sizeof(ps->transport), "%.31s", v);
        else if (strcmp(k, "battery") == 0) ps->battery = atoi(v);
        else if (strcmp(k, "charging") == 0) ps->charging = atoi(v) != 0;
        else if (strcmp(k, "rtt_ms") == 0) ps->rtt_ms = atoi(v);
        else if (strcmp(k, "mic") == 0) ps->mic = atoi(v) != 0;
        else if (strcmp(k, "relay") == 0) ps->relay = atoi(v) != 0;
        else if (strcmp(k, "cam") == 0) ps->cam = atoi(v) != 0;
        else if (strcmp(k, "cam_w") == 0) live_w = atoi(v);
        else if (strcmp(k, "cam_h") == 0) live_h = atoi(v);
        else if (strcmp(k, "cam_fps") == 0) live_fps = atoi(v);
        else if (strcmp(k, "cam_lens") == 0) live_lens = atoi(v);
        else if (strcmp(k, "cam_torch") == 0) live_torch = atoi(v) != 0;
        else if (strcmp(k, "pairing") == 0) ps->pairing = atoi(v) != 0;
        else if (strcmp(k, "pair_ttl") == 0) ps->pair_ttl = atoi(v);
        else if (strcmp(k, "pair_pin") == 0) snprintf(ps->pair_pin, sizeof(ps->pair_pin), "%.15s", v);
        else if (strcmp(k, "pair_host") == 0) snprintf(ps->pair_host, sizeof(ps->pair_host), "%.63s", v);
        else if (strcmp(k, "pair_port") == 0) ps->pair_port = atoi(v);
        else if (strcmp(k, "paired_count") == 0) ps->paired_count = atoi(v);
    }
    free(raw);

    if (ps->cam) {
        if (live_w > 0) ps->cam_w = live_w;
        if (live_h > 0) ps->cam_h = live_h;
        if (live_fps > 0) ps->cam_fps = live_fps;
        ps->cam_lens = live_lens;
        ps->cam_torch = live_torch;
    }
}

void phone_set_relay(PhoneState *ps, bool on) {
    char bin[PATH_MAX]; util_bin_path(bin, sizeof(bin), "wllink-ctl");
    char *av[] = { bin, "relay", on ? "on" : "off", NULL };
    util_run_wait_rc(av);
    phone_cfg_refresh(ps);
}

void phone_set_mic(PhoneState *ps, bool on) {
    char bin[PATH_MAX]; util_bin_path(bin, sizeof(bin), "wllink-ctl");
    char *av[] = { bin, "mic", on ? "on" : "off", NULL };
    util_run_wait_rc(av);
    phone_cfg_refresh(ps);
}

void phone_set_cam(PhoneState *ps, bool on, int w, int h, int fps, int lens, bool torch) {
    char bin[PATH_MAX]; util_bin_path(bin, sizeof(bin), "wllink-ctl");
    ps->cam_w = w; ps->cam_h = h; ps->cam_fps = fps;
    ps->cam_lens = lens; ps->cam_torch = torch;
    if (!on) {
        char *av[] = { bin, "cam", "off", NULL };
        util_run_wait_rc(av);
    } else {
        char ws[16], hs[16], fs[16], ls[16], ts[16];
        snprintf(ws, sizeof(ws), "%d", w);
        snprintf(hs, sizeof(hs), "%d", h);
        snprintf(fs, sizeof(fs), "%d", fps);
        snprintf(ls, sizeof(ls), "%d", lens);
        snprintf(ts, sizeof(ts), "%d", torch ? 1 : 0);
        char *av[] = { bin, "cam", "on", ws, hs, fs, ls, ts, NULL };
        util_run_wait_rc(av);
    }
    phone_cfg_refresh(ps);
}

void phone_toggle_pair(PhoneState *ps) {
    char bin[PATH_MAX]; util_bin_path(bin, sizeof(bin), "wllink-ctl");
    char *av[] = { bin, ps->pairing ? "pair-stop" : "pair", NULL };
    util_run_wait_rc(av);
    phone_cfg_refresh(ps);
}

void phone_disconnect(PhoneState *ps) {
    char bin[PATH_MAX]; util_bin_path(bin, sizeof(bin), "wllink-ctl");
    char *av[] = { bin, "disconnect", NULL };
    util_run_wait_rc(av);
    phone_cfg_refresh(ps);
}

void phone_unpair(PhoneState *ps) {
    char bin[PATH_MAX]; util_bin_path(bin, sizeof(bin), "wllink-ctl");
    char *av[] = { bin, "unpair", NULL };
    util_run_wait_rc(av);
    phone_cfg_refresh(ps);
}
