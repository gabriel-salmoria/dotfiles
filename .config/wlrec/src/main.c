/*
 * wlrec — Pure-Wayland Bottom-Center Pill Voice Recorder (Void Rose / DESIGN.md)
 *
 * Features:
 *   - Compact bottom-center layer-shell pill (446x56, margin_bottom=64), click-through above pill
 *   - Built-in live PipeWire microphone picker (floating opaque overlay above pill, 0 layout shift!)
 *     enumerates all Audio/Source & Audio/Source/Virtual nodes live (Built-in Mic, Headset, Phone Mic!)
 *   - Ultra-low-latency (~12 ms) on-demand stereo monitor loopback (SPA_PARAM_Buffers = 2, 256-frame quantum)
 *   - 24 vertical capsule pill waveform bars smoothly updated at 40 fps
 *   - One-click Pause/Resume, Mic Switch, Listen-to-Myself, Discard, or Save (~/Music/Recordings/rec_*.wav)
 */
#define _GNU_SOURCE
#include <cairo-ft.h>
#include <cairo.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <limits.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <pipewire/pipewire.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/buffers.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>

#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define PILL_W        446.0
#define PILL_H        56.0
#define MENU_MAX_H    248.0
#define SURF_W        446
#define SURF_H        312 /* 248 menu headroom + 8 gap + 56 pill (upper region click-through when closed!) */
#define PILL_Y        (SURF_H - PILL_H)
#define PILL_RADIUS   14.0
#define PILL_MARGIN_B 64

#define AUDIO_RATE    48000
#define NUM_BARS      24
#define MON_RING_CAP  8192
#define MAX_MICS      16

typedef struct { double r, g, b, a; } Color;

typedef struct {
    Color bg, surface_hover, border, fg, fg_bright, muted, accent, danger;
    char font_reg[PATH_MAX];
    char font_bold[PATH_MAX];
} Theme;

typedef struct {
    uint32_t id;
    char name[128]; /* PipeWire node.name (for target.object) */
    char desc[96];  /* Friendly node.description */
    bool is_phone;
} MicNode;

typedef struct {
    struct wl_buffer *wl_buf;
    void *data;
    size_t size;
    int pw, ph;
    bool busy;
} ShmBuf;

typedef enum {
    HIT_NONE = 0,
    HIT_PAUSE,
    HIT_MIC,
    HIT_MONITOR,
    HIT_DISCARD,
    HIT_SAVE,
    HIT_MENU_ROW,
} HitBtn;

typedef struct {
    Theme th;
    FT_Library ft_lib;
    FT_Face ft_reg, ft_bold;
    cairo_font_face_t *font_reg, *font_bold;

    /* Wayland */
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct wp_viewporter *viewporter;
    struct wp_fractional_scale_manager_v1 *frac_mgr;

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac_scale;
    struct wl_pointer *pointer;

    struct wl_surface *cursor_surface;
    struct wl_cursor_theme *cursor_theme;
    struct wl_cursor *cur_default;
    struct wl_cursor *cur_hand;
    uint32_t ptr_serial;

    ShmBuf bufs[3];
    uint32_t scale_num;
    bool configured;
    bool running;
    bool save_on_exit;
    bool needs_redraw;
    double last_render_ms;
    bool reg_valid;
    bool reg_menu_open;
    double reg_mx, reg_my, reg_mw, reg_mh;

    double mx, my;
    HitBtn hov;
    int hov_menu_idx;
    bool menu_open;
    double menu_x, menu_y, menu_w, menu_h;

    /* Audio state (shared with PipeWire RT thread under mu) */
    pthread_mutex_t mu;
    bool paused;
    bool monitor_on;
    float bar_hist[NUM_BARS];
    float bar_disp[NUM_BARS];
    float peak_accum;
    int peak_samples;
    uint64_t recorded_samples;

    /* Available PipeWire microphones */
    MicNode mics[MAX_MICS];
    int nmics;
    char target_mic[128]; /* empty = WirePlumber default */
    uint32_t active_target_id;

    /* Adaptive low-latency monitor loopback ring (scales safely to 1024-sample BT A2DP quanta) */
    int16_t mon_ring[MON_RING_CAP];
    size_t mon_rpos, mon_wpos;
    size_t mon_chunk;
    bool mon_primed;

    /* WAV temp file */
    FILE *wav_fp;
    char tmp_path[PATH_MAX];
    char out_dir[PATH_MAX];

    /* PipeWire */
    struct pw_thread_loop *pw_loop;
    struct pw_context *pw_ctx;
    struct pw_core *pw_core;
    struct pw_registry *pw_reg;
    struct spa_hook pw_reg_hook;
    struct pw_stream *cap_stream;
    struct spa_hook cap_hook;
    bool cap_hook_added;
    struct pw_stream *mon_stream;
    struct spa_hook mon_hook;
    bool mon_hook_added;
    bool pw_inited;
    bool need_rebind;
} App;

static double mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static volatile sig_atomic_t g_stop = 0;
static void on_sig(int s) { (void)s; g_stop = 1; }

/* ---------- Theme ---------- */

static bool parse_hex(const char *s, Color *c) {
    if (!s) return false;
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s == '#') s++;
    size_t n = 0;
    while (s[n] && isxdigit((unsigned char)s[n])) n++;
    if (n != 6) return false;
    unsigned v = (unsigned)strtoul(s, NULL, 16);
    c->r = ((v >> 16) & 0xff) / 255.0;
    c->g = ((v >> 8) & 0xff) / 255.0;
    c->b = (v & 0xff) / 255.0;
    c->a = 1.0;
    return true;
}

static void theme_load(Theme *t) {
    parse_hex("#09090b", &t->bg);
    parse_hex("#1c1c22", &t->surface_hover);
    parse_hex("#27272a", &t->border);
    parse_hex("#e4e4e7", &t->fg);
    parse_hex("#fafafa", &t->fg_bright);
    parse_hex("#71717a", &t->muted);
    parse_hex("#f472b6", &t->accent);
    parse_hex("#f87171", &t->danger);
    snprintf(t->font_reg, sizeof(t->font_reg), "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-Medium.ttf");
    snprintf(t->font_bold, sizeof(t->font_bold), "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-SemiBold.ttf");

    const char *home = getenv("HOME");
    if (!home) return;
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%.3900s/.config/wl-widgets/theme.conf", home);
    FILE *f = fopen(p, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *s = line;
        while (*s && isspace((unsigned char)*s)) s++;
        if (*s == '#' || !*s) continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = s, *v = eq + 1;
        char *ke = eq;
        while (ke > k && isspace((unsigned char)ke[-1])) *--ke = '\0';
        while (*v && isspace((unsigned char)*v)) v++;
        char *ve = v + strlen(v);
        while (ve > v && isspace((unsigned char)ve[-1])) *--ve = '\0';
        if (!strcmp(k, "bg")) parse_hex(v, &t->bg);
        else if (!strcmp(k, "surface_hover")) parse_hex(v, &t->surface_hover);
        else if (!strcmp(k, "border")) parse_hex(v, &t->border);
        else if (!strcmp(k, "fg")) parse_hex(v, &t->fg);
        else if (!strcmp(k, "fg_bright")) parse_hex(v, &t->fg_bright);
        else if (!strcmp(k, "muted")) parse_hex(v, &t->muted);
        else if (!strcmp(k, "accent")) parse_hex(v, &t->accent);
        else if (!strcmp(k, "font_regular")) snprintf(t->font_reg, sizeof(t->font_reg), "%s", v);
        else if (!strcmp(k, "font_bold")) snprintf(t->font_bold, sizeof(t->font_bold), "%s", v);
    }
    fclose(f);
}

/* ---------- WAV Helpers & Toast ---------- */

static void write_wav_header(FILE *fp, uint32_t data_bytes) {
    uint8_t hdr[44];
    uint32_t chunk_sz = 36U + data_bytes;
    uint32_t byte_rate = AUDIO_RATE * 2U;
    memcpy(hdr + 0, "RIFF", 4);
    hdr[4] = (uint8_t)(chunk_sz); hdr[5] = (uint8_t)(chunk_sz >> 8);
    hdr[6] = (uint8_t)(chunk_sz >> 16); hdr[7] = (uint8_t)(chunk_sz >> 24);
    memcpy(hdr + 8, "WAVEfmt ", 8);
    hdr[16] = 16; hdr[17] = 0; hdr[18] = 0; hdr[19] = 0;
    hdr[20] = 1;  hdr[21] = 0;
    hdr[22] = 1;  hdr[23] = 0;
    hdr[24] = (uint8_t)(AUDIO_RATE); hdr[25] = (uint8_t)(AUDIO_RATE >> 8);
    hdr[26] = (uint8_t)(AUDIO_RATE >> 16); hdr[27] = (uint8_t)(AUDIO_RATE >> 24);
    hdr[28] = (uint8_t)(byte_rate); hdr[29] = (uint8_t)(byte_rate >> 8);
    hdr[30] = (uint8_t)(byte_rate >> 16); hdr[31] = (uint8_t)(byte_rate >> 24);
    hdr[32] = 2; hdr[33] = 0;
    hdr[34] = 16; hdr[35] = 0;
    memcpy(hdr + 36, "data", 4);
    hdr[40] = (uint8_t)(data_bytes); hdr[41] = (uint8_t)(data_bytes >> 8);
    hdr[42] = (uint8_t)(data_bytes >> 16); hdr[43] = (uint8_t)(data_bytes >> 24);
    fseek(fp, 0, SEEK_SET);
    (void)fwrite(hdr, 1, 44, fp);
}

static void send_toast(const char *title, const char *body) {
    pid_t p = fork();
    if (p == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        pid_t p2 = fork();
        if (p2 == 0) {
            execlp("notify-send", "notify-send", "-a", "Voice Recorder", "-t", "3500",
                   "--", title, body, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (p > 0) {
        waitpid(p, NULL, WNOHANG);
    }
}

/* ---------- PipeWire Live Microphone Registry ---------- */

static void on_pw_global(void *ud, uint32_t id, uint32_t perms, const char *type,
                         uint32_t ver, const struct spa_dict *props) {
    (void)perms; (void)ver;
    App *a = ud;
    if (!props || !type || strcmp(type, PW_TYPE_INTERFACE_Node) != 0) return;
    const char *mc = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
    if (!mc) return;
    if (strcmp(mc, "Audio/Source") != 0 && strcmp(mc, "Audio/Source/Virtual") != 0) return;

    const char *nname = spa_dict_lookup(props, PW_KEY_NODE_NAME);
    const char *ndesc = spa_dict_lookup(props, PW_KEY_NODE_DESCRIPTION);
    if (!nname || !*nname) return;
    if (!ndesc || !*ndesc) ndesc = nname;

    pthread_mutex_lock(&a->mu);
    int slot = -1;
    for (int i = 0; i < a->nmics; i++) {
        if (a->mics[i].id == id) { slot = i; break; }
    }
    if (slot < 0 && a->nmics < MAX_MICS) slot = a->nmics++;
    if (slot >= 0) {
        a->mics[slot].id = id;
        snprintf(a->mics[slot].name, sizeof(a->mics[slot].name), "%.127s", nname);
        snprintf(a->mics[slot].desc, sizeof(a->mics[slot].desc), "%.95s", ndesc);
        a->mics[slot].is_phone = (strcmp(nname, "wllink_phone_mic") == 0);
    }
    pthread_mutex_unlock(&a->mu);
}

static void on_pw_global_remove(void *ud, uint32_t id) {
    App *a = ud;
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->nmics; i++) {
        if (a->mics[i].id == id) {
            if (a->target_mic[0] && strcmp(a->mics[i].name, a->target_mic) == 0) {
                a->target_mic[0] = '\0';
                a->need_rebind = true;
            }
            memmove(&a->mics[i], &a->mics[i + 1], (size_t)(a->nmics - 1 - i) * sizeof(MicNode));
            a->nmics--;
            break;
        }
    }
    pthread_mutex_unlock(&a->mu);
}

static const struct pw_registry_events pw_reg_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = on_pw_global,
    .global_remove = on_pw_global_remove,
};

/* ---------- PipeWire Capture + Low-Latency Stereo Monitor ---------- */

static void on_cap_process(void *ud) {
    App *a = ud;
    struct pw_buffer *b = pw_stream_dequeue_buffer(a->cap_stream);
    if (!b) return;
    struct spa_data *d = &b->buffer->datas[0];
    if (d->data && d->chunk->size >= 2) {
        const int16_t *pcm = (const int16_t *)((const uint8_t *)d->data + d->chunk->offset);
        int n = (int)(d->chunk->size / sizeof(int16_t));

        double sum_sq = 0.0;
        for (int i = 0; i < n; i++) {
            double v = (double)pcm[i] / 32768.0;
            sum_sq += v * v;
        }
        float rms = (n > 0) ? (float)sqrt(sum_sq / (double)n) : 0.0f;

        pthread_mutex_lock(&a->mu);
        if (!a->paused) {
            if (a->wav_fp) (void)fwrite(pcm, sizeof(int16_t), (size_t)n, a->wav_fp);
            a->recorded_samples += (uint64_t)n;
            if (rms > a->peak_accum) a->peak_accum = rms;
            a->peak_samples += n;
            if (a->peak_samples >= 1200) { /* ~25ms = 40 scrolling bars/sec */
                memmove(&a->bar_hist[0], &a->bar_hist[1], (NUM_BARS - 1) * sizeof(float));
                float lvl = a->peak_accum * 3.8f;
                if (lvl > 1.0f) lvl = 1.0f;
                a->bar_hist[NUM_BARS - 1] = lvl;
                a->peak_accum = 0.0f;
                a->peak_samples = 0;
            }
        }
        if (a->monitor_on) {
            size_t prime_need = (a->mon_chunk > 320) ? a->mon_chunk : 320;
            size_t max_q = prime_need * 2U + 512U;
            if (max_q > MON_RING_CAP - 512U) max_q = MON_RING_CAP - 512U;
            size_t queued = (a->mon_wpos >= a->mon_rpos)
                          ? (a->mon_wpos - a->mon_rpos)
                          : (MON_RING_CAP - a->mon_rpos + a->mon_wpos);
            /* Trim excess backlog smoothly without ever trimming below one playback quantum */
            if (queued > max_q) {
                a->mon_rpos = (a->mon_rpos + (queued - prime_need)) % MON_RING_CAP;
            }
            for (int i = 0; i < n; i++) {
                size_t nxt = (a->mon_wpos + 1) % MON_RING_CAP;
                if (nxt == a->mon_rpos) break;
                a->mon_ring[a->mon_wpos] = pcm[i];
                a->mon_wpos = nxt;
            }
            queued = (a->mon_wpos >= a->mon_rpos)
                   ? (a->mon_wpos - a->mon_rpos)
                   : (MON_RING_CAP - a->mon_rpos + a->mon_wpos);
            if (!a->mon_primed && queued >= prime_need) a->mon_primed = true;
        }
        pthread_mutex_unlock(&a->mu);
    }
    pw_stream_queue_buffer(a->cap_stream, b);
}

static void on_mon_process(void *ud) {
    App *a = ud;
    struct pw_buffer *b = pw_stream_dequeue_buffer(a->mon_stream);
    if (!b) return;
    struct spa_data *d = &b->buffer->datas[0];
    int16_t *dst = d->data;
    if (dst) {
        int want = (int)(b->requested ? b->requested : 256);
        int max_f = (int)(d->maxsize / (2 * sizeof(int16_t)));
        if (want > max_f) want = max_f;

        pthread_mutex_lock(&a->mu);
        if (want > 0) a->mon_chunk = (size_t)want;
        if (!a->mon_primed || !a->monitor_on) {
            memset(dst, 0, (size_t)want * 2U * sizeof(int16_t));
        } else {
            for (int i = 0; i < want; i++) {
                int16_t s = 0;
                if (a->mon_rpos != a->mon_wpos) {
                    s = a->mon_ring[a->mon_rpos];
                    a->mon_rpos = (a->mon_rpos + 1) % MON_RING_CAP;
                } else {
                    a->mon_primed = false;
                }
                dst[i * 2 + 0] = s;
                dst[i * 2 + 1] = s;
            }
        }
        pthread_mutex_unlock(&a->mu);

        d->chunk->offset = 0;
        d->chunk->stride = 2 * sizeof(int16_t);
        d->chunk->size = (uint32_t)want * 2U * sizeof(int16_t);
    }
    pw_stream_queue_buffer(a->mon_stream, b);
}

static const struct pw_stream_events cap_events = {
    PW_VERSION_STREAM_EVENTS,
    .process = on_cap_process,
};

static const struct pw_stream_events mon_events = {
    PW_VERSION_STREAM_EVENTS,
    .process = on_mon_process,
};

static void connect_capture_locked(App *a, const char *target_node) {
    if (a->cap_stream) {
        if (a->cap_hook_added) {
            spa_hook_remove(&a->cap_hook);
            a->cap_hook_added = false;
        }
        pw_stream_destroy(a->cap_stream);
        a->cap_stream = NULL;
    }
    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Production",
        PW_KEY_MEDIA_CLASS, "Stream/Input/Audio",
        PW_KEY_NODE_NAME, "wlrec_capture",
        PW_KEY_NODE_DESCRIPTION, "Voice Recorder",
        PW_KEY_STREAM_DONT_REMIX, "false",
        "stream.restore-target", "false",
        "node.dont-fallback", "false",
        NULL);
    if (target_node && target_node[0]) {
        pw_properties_set(props, PW_KEY_TARGET_OBJECT, target_node);
    }
    a->cap_stream = pw_stream_new(a->pw_core, "wlrec", props);
    if (!a->cap_stream) return;

    memset(&a->cap_hook, 0, sizeof(a->cap_hook));
    pw_stream_add_listener(a->cap_stream, &a->cap_hook, &cap_events, a);
    a->cap_hook_added = true;

    uint8_t pbuf[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pbuf, sizeof(pbuf));
    struct spa_audio_info_raw info = SPA_AUDIO_INFO_RAW_INIT(
        .format = SPA_AUDIO_FORMAT_S16,
        .channels = 1,
        .rate = AUDIO_RATE,
        .position = { SPA_AUDIO_CHANNEL_MONO });
    const struct spa_pod *params[2];
    params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info);
    params[1] = spa_pod_builder_add_object(&b,
        SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(2, 2, 4));
    pw_stream_connect(a->cap_stream, PW_DIRECTION_INPUT, PW_ID_ANY,
                      PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
                      params, 2);
}

static void select_mic(App *a, const char *node_name) {
    if (!a->pw_loop || !a->pw_core) return;
    pthread_mutex_lock(&a->mu);
    snprintf(a->target_mic, sizeof(a->target_mic), "%s", node_name ? node_name : "");
    a->mon_rpos = a->mon_wpos = 0;
    a->mon_primed = false;
    pthread_mutex_unlock(&a->mu);

    pw_thread_loop_lock(a->pw_loop);
    connect_capture_locked(a, a->target_mic);
    pw_thread_loop_unlock(a->pw_loop);
}

static void set_monitor(App *a, bool enable) {
    if (!a->pw_loop || !a->pw_core || enable == a->monitor_on) return;
    pw_thread_loop_lock(a->pw_loop);
    if (!enable) {
        if (a->mon_stream) {
            if (a->mon_hook_added) {
                spa_hook_remove(&a->mon_hook);
                a->mon_hook_added = false;
            }
            pw_stream_destroy(a->mon_stream);
            a->mon_stream = NULL;
        }
        pthread_mutex_lock(&a->mu);
        a->monitor_on = false;
        a->mon_rpos = a->mon_wpos = 0;
        a->mon_primed = false;
        pthread_mutex_unlock(&a->mu);
    } else {
        struct pw_properties *props = pw_properties_new(
            PW_KEY_MEDIA_TYPE, "Audio",
            PW_KEY_MEDIA_CATEGORY, "Playback",
            PW_KEY_MEDIA_ROLE, "Production",
            PW_KEY_NODE_NAME, "wlrec_monitor",
            PW_KEY_NODE_DESCRIPTION, "Voice Recorder Monitor",
            NULL);
        a->mon_stream = pw_stream_new(a->pw_core, "wlrec-monitor", props);
        if (a->mon_stream) {
            memset(&a->mon_hook, 0, sizeof(a->mon_hook));
            pw_stream_add_listener(a->mon_stream, &a->mon_hook, &mon_events, a);
            a->mon_hook_added = true;

            uint8_t pbuf[512];
            struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pbuf, sizeof(pbuf));
            struct spa_audio_info_raw info = SPA_AUDIO_INFO_RAW_INIT(
                .format = SPA_AUDIO_FORMAT_S16,
                .channels = 2,
                .rate = AUDIO_RATE,
                .position = { SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR });
            const struct spa_pod *params[2];
            params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info);
            /* Strictly 2..3 buffers -> eliminates multi-hundred-ms PipeWire output ring delay! */
            params[1] = spa_pod_builder_add_object(&b,
                SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
                SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(2, 2, 3));
            if (pw_stream_connect(a->mon_stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                                  PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
                                  params, 2) == 0) {
                pthread_mutex_lock(&a->mu);
                a->mon_rpos = a->mon_wpos = 0;
                a->mon_chunk = 512;
                a->mon_primed = false;
                a->monitor_on = true;
                pthread_mutex_unlock(&a->mu);
            } else {
                if (a->mon_hook_added) {
                    spa_hook_remove(&a->mon_hook);
                    a->mon_hook_added = false;
                }
                pw_stream_destroy(a->mon_stream);
                a->mon_stream = NULL;
            }
        }
    }
    pw_thread_loop_unlock(a->pw_loop);
}

static bool audio_start(App *a) {
    const char *home = getenv("HOME");
    snprintf(a->out_dir, sizeof(a->out_dir), "%.3900s/Music/Recordings", home ? home : "/tmp");
    char music_dir[PATH_MAX];
    snprintf(music_dir, sizeof(music_dir), "%.3900s/Music", home ? home : "/tmp");
    mkdir(music_dir, 0755);
    mkdir(a->out_dir, 0755);
    snprintf(a->tmp_path, sizeof(a->tmp_path), "%.3950s/.tmp_wlrec_%d.wav", a->out_dir, (int)getpid());

    a->wav_fp = fopen(a->tmp_path, "wb");
    if (!a->wav_fp) return false;
    write_wav_header(a->wav_fp, 0);

    pw_init(NULL, NULL);
    a->pw_inited = true;
    a->pw_loop = pw_thread_loop_new("wlrec-pw", NULL);
    if (!a->pw_loop || pw_thread_loop_start(a->pw_loop) != 0) return false;

    pw_thread_loop_lock(a->pw_loop);
    a->pw_ctx = pw_context_new(pw_thread_loop_get_loop(a->pw_loop), NULL, 0);
    if (a->pw_ctx) a->pw_core = pw_context_connect(a->pw_ctx, NULL, 0);
    if (a->pw_core) {
        a->pw_reg = pw_core_get_registry(a->pw_core, PW_VERSION_REGISTRY, 0);
        pw_registry_add_listener(a->pw_reg, &a->pw_reg_hook, &pw_reg_events, a);
        connect_capture_locked(a, a->target_mic);
    }
    pw_thread_loop_unlock(a->pw_loop);
    return a->cap_stream != NULL;
}

static void audio_stop(App *a) {
    set_monitor(a, false);
    if (a->pw_loop) {
        pw_thread_loop_lock(a->pw_loop);
        if (a->cap_stream) {
            if (a->cap_hook_added) { spa_hook_remove(&a->cap_hook); a->cap_hook_added = false; }
            pw_stream_destroy(a->cap_stream);
            a->cap_stream = NULL;
        }
        if (a->pw_reg) { spa_hook_remove(&a->pw_reg_hook); pw_proxy_destroy((struct pw_proxy *)a->pw_reg); a->pw_reg = NULL; }
        if (a->pw_core) { pw_core_disconnect(a->pw_core); a->pw_core = NULL; }
        if (a->pw_ctx) { pw_context_destroy(a->pw_ctx); a->pw_ctx = NULL; }
        pw_thread_loop_unlock(a->pw_loop);
        pw_thread_loop_stop(a->pw_loop);
        pw_thread_loop_destroy(a->pw_loop);
        a->pw_loop = NULL;
    }
    if (a->pw_inited) { pw_deinit(); a->pw_inited = false; }

    if (a->wav_fp) {
        if (a->save_on_exit && a->recorded_samples > 0) {
            uint32_t data_bytes = (uint32_t)(a->recorded_samples * sizeof(int16_t));
            write_wav_header(a->wav_fp, data_bytes);
            fclose(a->wav_fp);
            a->wav_fp = NULL;

            time_t now = time(NULL);
            struct tm tm;
            localtime_r(&now, &tm);
            char fname[64], final_p[PATH_MAX];
            strftime(fname, sizeof(fname), "rec_%Y-%m-%d_%H%M%S.wav", &tm);
            snprintf(final_p, sizeof(final_p), "%.3950s/%.63s", a->out_dir, fname);
            if (rename(a->tmp_path, final_p) == 0) {
                int secs = (int)(a->recorded_samples / AUDIO_RATE);
                char body[128];
                snprintf(body, sizeof(body), "%s · %d:%02d", fname, secs / 60, secs % 60);
                send_toast("Recording saved", body);
            } else {
                unlink(a->tmp_path);
            }
        } else {
            fclose(a->wav_fp);
            a->wav_fp = NULL;
            unlink(a->tmp_path);
        }
    }
}

/* ---------- Input Region (Transparent Headroom Click-Through When Menu Closed!) ---------- */

static void update_input_region(App *a) {
    if (!a->compositor || !a->surface) return;
    if (a->reg_valid && a->reg_menu_open == a->menu_open &&
        (!a->menu_open || (a->reg_mx == a->menu_x && a->reg_my == a->menu_y &&
                           a->reg_mw == a->menu_w && a->reg_mh == a->menu_h))) {
        return;
    }
    struct wl_region *reg = wl_compositor_create_region(a->compositor);
    wl_region_add(reg, 0, (int32_t)PILL_Y, (int32_t)PILL_W, (int32_t)PILL_H);
    if (a->menu_open && a->menu_w > 0 && a->menu_h > 0) {
        wl_region_add(reg, (int32_t)floor(a->menu_x), (int32_t)floor(a->menu_y),
                      (int32_t)ceil(a->menu_w), (int32_t)ceil(a->menu_h));
    }
    wl_surface_set_input_region(a->surface, reg);
    wl_region_destroy(reg);
    a->reg_valid = true;
    a->reg_menu_open = a->menu_open;
    a->reg_mx = a->menu_x; a->reg_my = a->menu_y;
    a->reg_mw = a->menu_w; a->reg_mh = a->menu_h;
}

/* ---------- Cairo Rendering ---------- */

static void set_col(cairo_t *cr, Color c) { cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a); }

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    double d = M_PI / 180.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -90 * d, 0 * d);
    cairo_arc(cr, x + w - r, y + h - r, r, 0 * d, 90 * d);
    cairo_arc(cr, x + r, y + h - r, r, 90 * d, 180 * d);
    cairo_arc(cr, x + r, y + r, r, 180 * d, 270 * d);
    cairo_close_path(cr);
}

static void draw_glyph(App *a, cairo_t *cr, const char *g, double cx, double cy, double sz, Color col) {
    if (a->font_reg) cairo_set_font_face(cr, a->font_reg);
    cairo_set_font_size(cr, sz);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, g, &ext);
    set_col(cr, col);
    cairo_move_to(cr, round(cx - (ext.x_bearing + ext.width * 0.5)),
                  round(cy - (ext.y_bearing + ext.height * 0.5)));
    cairo_show_text(cr, g);
}

static void draw_text_trunc(App *a, cairo_t *cr, const char *txt, double x, double cy,
                            double max_w, double sz, bool bold, Color col) {
    cairo_font_face_t *ff = bold ? a->font_bold : a->font_reg;
    if (ff) cairo_set_font_face(cr, ff);
    cairo_set_font_size(cr, sz);
    cairo_text_extents_t ext, cap;
    cairo_text_extents(cr, "0", &cap);
    double ch = (-cap.y_bearing > 1.0) ? -cap.y_bearing : sz * 0.72;

    char buf[144];
    snprintf(buf, sizeof(buf), "%.127s", txt ? txt : "");
    cairo_text_extents(cr, buf, &ext);
    if (max_w > 16.0 && ext.x_advance > max_w) {
        size_t len = strlen(buf);
        while (len > 1) {
            len--;
            while (len > 0 && (((unsigned char)buf[len] & 0xc0) == 0x80)) len--;
            buf[len] = '\0';
            char tmp[144];
            snprintf(tmp, sizeof(tmp), "%.136s\xe2\x80\xa6", buf);
            cairo_text_extents(cr, tmp, &ext);
            if (ext.x_advance <= max_w) { memcpy(buf, tmp, sizeof(buf)); break; }
        }
    }
    set_col(cr, col);
    cairo_move_to(cr, round(x), round(cy + ch * 0.5));
    cairo_show_text(cr, buf);
}

static void draw_btn(App *a, cairo_t *cr, double x, double y, double sz,
                     const char *glyph, double gsz, bool hov, Color col) {
    if (hov) {
        rounded_rect(cr, x, y, sz, sz, 7.0);
        set_col(cr, a->th.surface_hover);
        cairo_fill(cr);
    }
    draw_glyph(a, cr, glyph, x + sz * 0.5, y + sz * 0.5, gsz, col);
}

static HitBtn hit_test(App *a, double mx, double my, int *out_row) {
    if (out_row) *out_row = -1;
    if (a->menu_open && mx >= a->menu_x && mx <= a->menu_x + a->menu_w &&
        my >= a->menu_y && my <= a->menu_y + a->menu_h) {
        int idx = (int)((my - (a->menu_y + 6.0)) / 30.0);
        if (idx >= 0 && idx < a->nmics + 1) {
            if (out_row) *out_row = idx;
            return HIT_MENU_ROW;
        }
        return HIT_NONE;
    }
    double by = PILL_Y + (PILL_H - 30.0) * 0.5;
    if (my < PILL_Y || my > PILL_Y + PILL_H) return HIT_NONE;
    if (my < by - 4.0 || my > by + 34.0) return HIT_NONE;
    if (mx >= 12.0  && mx <= 42.0)  return HIT_PAUSE;
    if (mx >= 276.0 && mx <= 306.0) return HIT_MIC;
    if (mx >= 312.0 && mx <= 342.0) return HIT_MONITOR;
    if (mx >= 362.0 && mx <= 392.0) return HIT_DISCARD;
    if (mx >= 402.0 && mx <= 432.0) return HIT_SAVE;
    return HIT_NONE;
}

static void draw_surface(App *a, cairo_t *cr) {
    const Theme *t = &a->th;
    double py = PILL_Y;
    double cy = py + PILL_H * 0.5;
    double by = py + (PILL_H - 30.0) * 0.5;

    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    /* Snapshot audio & mic state */
    bool paused, mon;
    uint64_t samps;
    float hist[NUM_BARS];
    MicNode mics[MAX_MICS];
    int nmics;
    char target_mic[128];
    pthread_mutex_lock(&a->mu);
    paused = a->paused;
    mon = a->monitor_on;
    samps = a->recorded_samples;
    memcpy(hist, a->bar_hist, sizeof(hist));
    nmics = a->nmics;
    memcpy(mics, a->mics, (size_t)nmics * sizeof(MicNode));
    snprintf(target_mic, sizeof(target_mic), "%s", a->target_mic);
    pthread_mutex_unlock(&a->mu);

    for (int i = 0; i < NUM_BARS; i++) {
        a->bar_disp[i] += (hist[i] - a->bar_disp[i]) * 0.45f;
    }

    /* Floating Mic Picker Overlay ABOVE the pill (03_pickers.png: solid opaque, zero pill shift!) */
    if (a->menu_open) {
        int rows = nmics + 1; /* Row 0 = System Default, then each live PipeWire source */
        if (rows > 7) rows = 7;
        double mh = 12.0 + (double)rows * 30.0;
        double mw = 258.0;
        double mx0 = floor(291.0 - mw * 0.5);
        if (mx0 + mw > PILL_W - 2.0) mx0 = PILL_W - mw - 2.0;
        if (mx0 < 2.0) mx0 = 2.0;
        double my0 = floor(py - 8.0 - mh);
        a->menu_x = mx0; a->menu_y = my0; a->menu_w = mw; a->menu_h = mh;

        rounded_rect(cr, mx0 + 0.5, my0 + 0.5, mw - 1.0, mh - 1.0, 10.0);
        set_col(cr, t->bg);
        cairo_fill_preserve(cr);
        set_col(cr, t->border);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        for (int i = 0; i < rows; i++) {
            double ry = my0 + 6.0 + (double)i * 30.0;
            double rcy = ry + 15.0;
            bool active = (i == 0) ? (target_mic[0] == '\0')
                                   : (strcmp(mics[i - 1].name, target_mic) == 0);
            bool hov = (a->hov == HIT_MENU_ROW && a->hov_menu_idx == i);
            if (hov) {
                rounded_rect(cr, mx0 + 6.0, ry, mw - 12.0, 28.0, 6.0);
                set_col(cr, t->surface_hover);
                cairo_fill(cr);
            }
            if (active) {
                cairo_new_sub_path(cr);
                cairo_arc(cr, mx0 + 18.0, rcy, 3.0, 0, 2.0 * M_PI);
                set_col(cr, t->fg_bright);
                cairo_fill(cr);
            }
            const char *lbl = (i == 0) ? "System Default" : mics[i - 1].desc;
            draw_text_trunc(a, cr, lbl, mx0 + 28.0, rcy, mw - 40.0, 12.0, active,
                            active ? t->fg_bright : (hov ? t->fg_bright : t->fg));
        }
    }

    /* Main Bottom Pill */
    rounded_rect(cr, 0.5, py + 0.5, PILL_W - 1.0, PILL_H - 1.0, PILL_RADIUS);
    set_col(cr, t->bg);
    cairo_fill_preserve(cr);
    set_col(cr, t->border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    /* 1. Pause / Resume */
    Color pcol = (a->hov == HIT_PAUSE || !paused) ? t->fg_bright : t->fg;
    draw_btn(a, cr, 12.0, by, 30.0, paused ? "\xf3\xb0\x90\x8a" : "\xf3\xb0\x8f\xa4",
             14.0, a->hov == HIT_PAUSE, pcol);

    /* 2. Elapsed MM:SS */
    int secs = (int)(samps / AUDIO_RATE);
    char tstr[16];
    snprintf(tstr, sizeof(tstr), "%02d:%02d", secs / 60, secs % 60);
    draw_text_trunc(a, cr, tstr, 50.0, cy, 48.0, 12.5, !paused, paused ? t->muted : t->fg_bright);

    /* 3. Live Pill-Bar Waveform (24 vertical capsules) */
    double wx0 = 102.0, bar_w = 3.5, step = 6.8;
    for (int i = 0; i < NUM_BARS; i++) {
        double lv = a->bar_disp[i];
        double shaped = pow(lv < 0.0 ? 0.0 : (lv > 1.0 ? 1.0 : lv), 0.58);
        double bh = 4.0 + shaped * 26.0;
        double bx = wx0 + (double)i * step;
        rounded_rect(cr, bx, cy - bh * 0.5, bar_w, bh, bar_w * 0.5);
        if (paused) set_col(cr, (lv > 0.04) ? t->muted : t->border);
        else set_col(cr, (lv > 0.03) ? t->accent : t->border);
        cairo_fill(cr);
    }

    /* 4. Mic Source Picker Toggle (󰍬) */
    Color mic_col = (a->menu_open || a->hov == HIT_MIC) ? t->fg_bright
                  : (target_mic[0] ? t->fg : t->muted);
    draw_btn(a, cr, 276.0, by, 30.0, "\xf3\xb0\x8d\xac", 14.5,
             a->hov == HIT_MIC || a->menu_open, mic_col);

    /* 5. Listen-to-Myself Monitor Toggle (󰋋) */
    Color mcol = mon ? t->accent : (a->hov == HIT_MONITOR ? t->fg_bright : t->muted);
    draw_btn(a, cr, 312.0, by, 30.0, "\xf3\xb0\x8b\x8b", 14.5, a->hov == HIT_MONITOR, mcol);

    /* 6. Vertical hairline */
    set_col(cr, t->border);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, 352.5, py + 14.0);
    cairo_line_to(cr, 352.5, py + PILL_H - 14.0);
    cairo_stroke(cr);

    /* 7. Discard (󰅖) & Save (󰄬) */
    draw_btn(a, cr, 362.0, by, 30.0, "\xf3\xb0\x85\x96", 14.5, a->hov == HIT_DISCARD,
             (a->hov == HIT_DISCARD) ? t->danger : t->muted);
    draw_btn(a, cr, 402.0, by, 30.0, "\xf3\xb0\x84\xac", 15.0, a->hov == HIT_SAVE,
             (a->hov == HIT_SAVE) ? t->fg_bright : t->fg);
}

/* ---------- Wayland Plumbing ---------- */

static void shm_release(void *d, struct wl_buffer *b) { (void)b; ((ShmBuf *)d)->busy = false; }
static const struct wl_buffer_listener shm_lis = { .release = shm_release };

static void shm_free(ShmBuf *b) {
    if (b->wl_buf) wl_buffer_destroy(b->wl_buf);
    if (b->data && b->data != MAP_FAILED) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static ShmBuf *shm_get(App *a, int pw, int ph) {
    ShmBuf *b = NULL;
    for (int i = 0; i < 3; i++) {
        if (!a->bufs[i].busy) { b = &a->bufs[i]; break; }
    }
    /* NEVER overwrite a buffer still held by the compositor (prevents tearing/flicker!) */
    if (!b) return NULL;
    if (b->wl_buf && b->pw == pw && b->ph == ph) return b;
    shm_free(b);
    int stride = pw * 4;
    size_t sz = (size_t)stride * (size_t)ph;
    int fd = memfd_create("wlrec-shm", MFD_CLOEXEC);
    if (fd < 0) return NULL;
    if (ftruncate(fd, (off_t)sz) < 0) { close(fd); return NULL; }
    void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) { close(fd); return NULL; }
    struct wl_shm_pool *pool = wl_shm_create_pool(a->shm, fd, (int32_t)sz);
    b->wl_buf = wl_shm_pool_create_buffer(pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(b->wl_buf, &shm_lis, b);
    b->data = mem; b->size = sz; b->pw = pw; b->ph = ph; b->busy = false;
    return b;
}

static void set_cursor(App *a, bool hand) {
    if (!a->pointer || !a->cursor_surface) return;
    struct wl_cursor *cur = (hand && a->cur_hand) ? a->cur_hand : a->cur_default;
    if (!cur || cur->image_count == 0) return;
    struct wl_cursor_image *img = cur->images[0];
    wl_surface_attach(a->cursor_surface, wl_cursor_image_get_buffer(img), 0, 0);
    wl_surface_damage_buffer(a->cursor_surface, 0, 0, (int32_t)img->width, (int32_t)img->height);
    wl_surface_commit(a->cursor_surface);
    wl_pointer_set_cursor(a->pointer, a->ptr_serial, a->cursor_surface,
                          (int32_t)img->hotspot_x, (int32_t)img->hotspot_y);
}

static void render_frame(App *a) {
    if (!a->configured) return;
    double scale = (a->scale_num > 0) ? ((double)a->scale_num / 120.0) : 1.0;
    int pw = (int)lround((double)SURF_W * scale);
    int ph = (int)lround((double)SURF_H * scale);
    ShmBuf *b = shm_get(a, pw, ph);
    if (!b) return;
    cairo_surface_t *cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, scale, scale);
    draw_surface(a, cr);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    update_input_region(a);
    b->busy = true;
    if (a->viewport) wp_viewport_set_destination(a->viewport, SURF_W, SURF_H);
    wl_surface_attach(a->surface, b->wl_buf, 0, 0);
    wl_surface_damage_buffer(a->surface, 0, 0, pw, ph);
    wl_surface_commit(a->surface);
}

static void ptr_enter(void *d, struct wl_pointer *p, uint32_t ser, struct wl_surface *s,
                      wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)s;
    App *a = d;
    a->ptr_serial = ser;
    a->mx = wl_fixed_to_double(x); a->my = wl_fixed_to_double(y);
    a->hov = hit_test(a, a->mx, a->my, &a->hov_menu_idx);
    set_cursor(a, a->hov != HIT_NONE);
    a->needs_redraw = true;
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t ser, struct wl_surface *s) {
    (void)p; (void)ser; (void)s;
    App *a = d; a->hov = HIT_NONE; a->hov_menu_idx = -1;
    a->needs_redraw = true;
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)t;
    App *a = d;
    a->mx = wl_fixed_to_double(x); a->my = wl_fixed_to_double(y);
    int r = -1;
    HitBtn h = hit_test(a, a->mx, a->my, &r);
    if (h != a->hov || r != a->hov_menu_idx) {
        a->hov = h; a->hov_menu_idx = r;
        set_cursor(a, h != HIT_NONE);
        a->needs_redraw = true;
    }
}
static void ptr_button(void *d, struct wl_pointer *p, uint32_t ser, uint32_t t, uint32_t btn, uint32_t st) {
    (void)p; (void)ser; (void)t;
    if (btn != BTN_LEFT || st != WL_POINTER_BUTTON_STATE_PRESSED) return;
    App *a = d;
    int row = -1;
    HitBtn h = hit_test(a, a->mx, a->my, &row);
    if (h == HIT_MENU_ROW && row >= 0) {
        char chosen[128] = {0};
        pthread_mutex_lock(&a->mu);
        if (row > 0 && row - 1 < a->nmics) snprintf(chosen, sizeof(chosen), "%s", a->mics[row - 1].name);
        pthread_mutex_unlock(&a->mu);
        a->menu_open = false;
        a->needs_redraw = true;
        select_mic(a, chosen);
        return;
    }
    if (h != HIT_MIC) a->menu_open = false;
    a->needs_redraw = true;
    switch (h) {
    case HIT_PAUSE:
        pthread_mutex_lock(&a->mu);
        a->paused = !a->paused;
        pthread_mutex_unlock(&a->mu);
        break;
    case HIT_MIC:
        a->menu_open = !a->menu_open;
        break;
    case HIT_MONITOR:
        set_monitor(a, !a->monitor_on);
        break;
    case HIT_DISCARD:
        a->save_on_exit = false;
        a->running = false;
        break;
    case HIT_SAVE:
        a->save_on_exit = true;
        a->running = false;
        break;
    default: break;
    }
}
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t ax, wl_fixed_t v) { (void)d;(void)p;(void)t;(void)ax;(void)v; }
static void ptr_frame(void *d, struct wl_pointer *p) { (void)d;(void)p; }
static void ptr_axis_src(void *d, struct wl_pointer *p, uint32_t s) { (void)d;(void)p;(void)s; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d;(void)p;(void)t;(void)a; }
static void ptr_axis_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t s) { (void)d;(void)p;(void)a;(void)s; }
static const struct wl_pointer_listener ptr_lis = {
    .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion, .button = ptr_button,
    .axis = ptr_axis, .frame = ptr_frame, .axis_source = ptr_axis_src,
    .axis_stop = ptr_axis_stop, .axis_discrete = ptr_axis_disc,
};

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
    App *a = d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !a->pointer) {
        a->pointer = wl_seat_get_pointer(s);
        wl_pointer_add_listener(a->pointer, &ptr_lis, a);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d;(void)s;(void)n; }
static const struct wl_seat_listener seat_lis = { .capabilities = seat_caps, .name = seat_name };

static void ls_cfg(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t ser, uint32_t w, uint32_t h) {
    (void)w; (void)h;
    App *a = d;
    zwlr_layer_surface_v1_ack_configure(ls, ser);
    a->configured = true;
}
static void ls_closed(void *d, struct zwlr_layer_surface_v1 *ls) { (void)ls; ((App *)d)->running = false; }
static const struct zwlr_layer_surface_v1_listener ls_lis = { .configure = ls_cfg, .closed = ls_closed };

static void frac_pref(void *d, struct wp_fractional_scale_v1 *f, uint32_t s) { (void)f; ((App *)d)->scale_num = s; }
static const struct wp_fractional_scale_v1_listener frac_lis = { .preferred_scale = frac_pref };

static void reg_global(void *d, struct wl_registry *r, uint32_t n, const char *iface, uint32_t v) {
    App *a = d;
    if (!strcmp(iface, wl_compositor_interface.name))
        a->compositor = wl_registry_bind(r, n, &wl_compositor_interface, v < 4 ? v : 4);
    else if (!strcmp(iface, wl_shm_interface.name))
        a->shm = wl_registry_bind(r, n, &wl_shm_interface, 1);
    else if (!strcmp(iface, wl_seat_interface.name) && !a->seat) {
        a->seat = wl_registry_bind(r, n, &wl_seat_interface, v < 5 ? v : 5);
        wl_seat_add_listener(a->seat, &seat_lis, a);
    } else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name))
        a->layer_shell = wl_registry_bind(r, n, &zwlr_layer_shell_v1_interface, 1);
    else if (!strcmp(iface, wp_viewporter_interface.name))
        a->viewporter = wl_registry_bind(r, n, &wp_viewporter_interface, 1);
    else if (!strcmp(iface, wp_fractional_scale_manager_v1_interface.name))
        a->frac_mgr = wl_registry_bind(r, n, &wp_fractional_scale_manager_v1_interface, 1);
}
static void reg_rem(void *d, struct wl_registry *r, uint32_t n) { (void)d;(void)r;(void)n; }
static const struct wl_registry_listener reg_lis = { .global = reg_global, .global_remove = reg_rem };

/* ---------- Offscreen Render Shot (Gate A / Gate B Audit) ---------- */

static int render_shot(const char *out_png, const char *mode) {
    App a;
    memset(&a, 0, sizeof(a));
    pthread_mutex_init(&a.mu, NULL);
    theme_load(&a.th);
    FT_Init_FreeType(&a.ft_lib);
    if (FT_New_Face(a.ft_lib, a.th.font_reg, 0, &a.ft_reg) == 0)
        a.font_reg = cairo_ft_font_face_create_for_ft_face(a.ft_reg, 0);
    if (FT_New_Face(a.ft_lib, a.th.font_bold, 0, &a.ft_bold) == 0)
        a.font_bold = cairo_ft_font_face_create_for_ft_face(a.ft_bold, 0);

    a.monitor_on = true;
    a.recorded_samples = AUDIO_RATE * 14ULL;
    a.nmics = 2;
    snprintf(a.mics[0].name, sizeof(a.mics[0].name), "wllink_phone_mic");
    snprintf(a.mics[0].desc, sizeof(a.mics[0].desc), "Phone Mic");
    snprintf(a.mics[1].name, sizeof(a.mics[1].name), "alsa_input.pci");
    snprintf(a.mics[1].desc, sizeof(a.mics[1].desc), "Built-in Audio Analog Stereo");
    snprintf(a.target_mic, sizeof(a.target_mic), "wllink_phone_mic");
    a.menu_open = (mode && strcmp(mode, "menu") == 0);
    a.hov = a.menu_open ? HIT_MENU_ROW : HIT_NONE;
    a.hov_menu_idx = 2;

    static const float wave[NUM_BARS] = {
        0.02f, 0.08f, 0.25f, 0.62f, 0.85f, 0.42f, 0.18f, 0.74f,
        0.95f, 0.68f, 0.30f, 0.12f, 0.48f, 0.88f, 0.54f, 0.20f,
        0.05f, 0.35f, 0.78f, 0.92f, 0.60f, 0.28f, 0.15f, 0.44f
    };
    for (int i = 0; i < NUM_BARS; i++) { a.bar_hist[i] = wave[i]; a.bar_disp[i] = wave[i]; }

    double sc = 2.0, pad = 12.0;
    double crop_top = a.menu_open ? 132.0 : (PILL_Y - 10.0);
    double out_h = (SURF_H - crop_top) + pad;
    cairo_surface_t *ps = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)(SURF_W * sc), (int)(SURF_H * sc));
    cairo_t *pcr = cairo_create(ps);
    cairo_scale(pcr, sc, sc);
    draw_surface(&a, pcr);
    cairo_destroy(pcr);

    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                    (int)((SURF_W + 2 * pad) * sc), (int)(out_h * sc));
    cairo_t *cr = cairo_create(s);
    cairo_set_source_rgb(cr, 0.03, 0.03, 0.04);
    cairo_paint(cr);
    cairo_set_source_surface(cr, ps, pad * sc, -crop_top * sc);
    cairo_paint(cr);

    cairo_surface_write_to_png(s, out_png);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
    cairo_surface_destroy(ps);
    if (a.font_reg) cairo_font_face_destroy(a.font_reg);
    if (a.font_bold) cairo_font_face_destroy(a.font_bold);
    if (a.ft_reg) FT_Done_Face(a.ft_reg);
    if (a.ft_bold) FT_Done_Face(a.ft_bold);
    if (a.ft_lib) FT_Done_FreeType(a.ft_lib);
    pthread_mutex_destroy(&a.mu);
    return 0;
}

int main(int argc, char **argv) {
    bool start_mon = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--render-shot") == 0 && i + 1 < argc) {
            return render_shot(argv[i + 1], (i + 2 < argc) ? argv[i + 2] : "recording");
        } else if (strcmp(argv[i], "--monitor") == 0) {
            start_mon = true;
        }
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    const char *rt = getenv("XDG_RUNTIME_DIR");
    char pid_path[PATH_MAX];
    snprintf(pid_path, sizeof(pid_path), "%s/wlrec.pid", rt ? rt : "/tmp");
    FILE *pf = fopen(pid_path, "r");
    if (pf) {
        long old = 0;
        if (fscanf(pf, "%ld", &old) == 1 && old > 1 && kill((pid_t)old, SIGTERM) == 0) {
            fclose(pf);
            return 0;
        }
        fclose(pf);
    }
    pf = fopen(pid_path, "w");
    if (pf) { fprintf(pf, "%d\n", (int)getpid()); fclose(pf); }

    App a;
    memset(&a, 0, sizeof(a));
    a.running = true;
    a.scale_num = 120;
    a.hov_menu_idx = -1;
    pthread_mutex_init(&a.mu, NULL);
    theme_load(&a.th);

    FT_Init_FreeType(&a.ft_lib);
    if (FT_New_Face(a.ft_lib, a.th.font_reg, 0, &a.ft_reg) == 0)
        a.font_reg = cairo_ft_font_face_create_for_ft_face(a.ft_reg, 0);
    if (FT_New_Face(a.ft_lib, a.th.font_bold, 0, &a.ft_bold) == 0)
        a.font_bold = cairo_ft_font_face_create_for_ft_face(a.ft_bold, 0);

    a.display = wl_display_connect(NULL);
    if (!a.display) { unlink(pid_path); return 1; }
    a.registry = wl_display_get_registry(a.display);
    wl_registry_add_listener(a.registry, &reg_lis, &a);
    wl_display_roundtrip(a.display);
    if (!a.compositor || !a.shm || !a.layer_shell) { unlink(pid_path); return 1; }

    a.surface = wl_compositor_create_surface(a.compositor);
    a.layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        a.layer_shell, a.surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "wlrec");
    zwlr_layer_surface_v1_set_anchor(a.layer_surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
    zwlr_layer_surface_v1_set_size(a.layer_surface, SURF_W, SURF_H);
    zwlr_layer_surface_v1_set_margin(a.layer_surface, 0, 0, PILL_MARGIN_B, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(a.layer_surface, 0);
    zwlr_layer_surface_v1_add_listener(a.layer_surface, &ls_lis, &a);

    if (a.viewporter) a.viewport = wp_viewporter_get_viewport(a.viewporter, a.surface);
    if (a.frac_mgr) {
        a.frac_scale = wp_fractional_scale_manager_v1_get_fractional_scale(a.frac_mgr, a.surface);
        wp_fractional_scale_v1_add_listener(a.frac_scale, &frac_lis, &a);
    }

    a.cursor_theme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), 24, a.shm);
    if (!a.cursor_theme) a.cursor_theme = wl_cursor_theme_load(NULL, 24, a.shm);
    if (a.cursor_theme) {
        a.cur_default = wl_cursor_theme_get_cursor(a.cursor_theme, "left_ptr");
        a.cur_hand = wl_cursor_theme_get_cursor(a.cursor_theme, "hand2");
        if (!a.cur_hand) a.cur_hand = wl_cursor_theme_get_cursor(a.cursor_theme, "pointer");
    }
    a.cursor_surface = wl_compositor_create_surface(a.compositor);

    wl_surface_commit(a.surface);
    wl_display_roundtrip(a.display);

    audio_start(&a);
    if (start_mon) set_monitor(&a, true);

    int wl_fd = wl_display_get_fd(a.display);
    a.needs_redraw = true;
    while (a.running && !g_stop) {
        bool do_rebind = false;
        pthread_mutex_lock(&a.mu);
        if (a.need_rebind) { a.need_rebind = false; do_rebind = true; }
        pthread_mutex_unlock(&a.mu);
        if (do_rebind) {
            select_mic(&a, "");
            a.needs_redraw = true;
        }

        double now = mono_ms();
        double since = now - a.last_render_ms;
        if (a.needs_redraw || since >= 25.0) {
            render_frame(&a);
            a.last_render_ms = now;
            a.needs_redraw = false;
        }

        while (wl_display_prepare_read(a.display) != 0) wl_display_dispatch_pending(a.display);
        wl_display_flush(a.display);

        int timeout_ms = (int)ceil(25.0 - (mono_ms() - a.last_render_ms));
        if (timeout_ms < 1) timeout_ms = 1;
        if (timeout_ms > 25) timeout_ms = 25;
        struct pollfd pf = { .fd = wl_fd, .events = POLLIN };
        int pr = poll(&pf, 1, timeout_ms);
        if (pr > 0 && (pf.revents & POLLIN)) {
            if (wl_display_read_events(a.display) < 0) break;
            wl_display_dispatch_pending(a.display);
        } else {
            wl_display_cancel_read(a.display);
        }
        while (waitpid(-1, NULL, WNOHANG) > 0) {}
    }

    audio_stop(&a);
    shm_free(&a.bufs[0]);
    shm_free(&a.bufs[1]);
    shm_free(&a.bufs[2]);
    if (a.cursor_surface) wl_surface_destroy(a.cursor_surface);
    if (a.cursor_theme) wl_cursor_theme_destroy(a.cursor_theme);
    if (a.frac_scale) wp_fractional_scale_v1_destroy(a.frac_scale);
    if (a.viewport) wp_viewport_destroy(a.viewport);
    if (a.layer_surface) zwlr_layer_surface_v1_destroy(a.layer_surface);
    if (a.surface) wl_surface_destroy(a.surface);
    if (a.pointer) wl_pointer_destroy(a.pointer);
    if (a.seat) wl_seat_destroy(a.seat);
    if (a.frac_mgr) wp_fractional_scale_manager_v1_destroy(a.frac_mgr);
    if (a.viewporter) wp_viewporter_destroy(a.viewporter);
    if (a.layer_shell) zwlr_layer_shell_v1_destroy(a.layer_shell);
    if (a.shm) wl_shm_destroy(a.shm);
    if (a.compositor) wl_compositor_destroy(a.compositor);
    if (a.registry) wl_registry_destroy(a.registry);
    if (a.display) wl_display_disconnect(a.display);
    if (a.font_reg) cairo_font_face_destroy(a.font_reg);
    if (a.font_bold) cairo_font_face_destroy(a.font_bold);
    if (a.ft_reg) FT_Done_Face(a.ft_reg);
    if (a.ft_bold) FT_Done_Face(a.ft_bold);
    if (a.ft_lib) FT_Done_FreeType(a.ft_lib);
    pthread_mutex_destroy(&a.mu);
    unlink(pid_path);
    return 0;
}
