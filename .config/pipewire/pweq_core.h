/*
 * pweq_core.h — Shared PipeWire 20-Band Parametric EQ DSP & WirePlumber smart-filter backend.
 * Shared by pure-Wayland GUI (eqpick) and CLI/TUI (pweq).
 */
#ifndef PWEQ_CORE_H
#define PWEQ_CORE_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>

#define NUM_BANDS        20
#define EQ_NODE_PREFIX   "effect_input.pweq"
#define GAIN_MIN        -15.0f
#define GAIN_MAX         15.0f
#define PREAMP_MIN      -18.0f
#define PREAMP_MAX       18.0f
#define FREQ_MIN         20.0f
#define FREQ_MAX      20000.0f
#define Q_MIN             0.10f
#define Q_MAX            18.00f
#define LIVE_THROTTLE_MS 140
#define MAX_PRESETS      128
#define MAX_PROFILES     16
#define MAX_SINKS        32
#define UNDO_MAX         32

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct {
    float freq;
    float q;
    float gain;
} Band;

typedef struct {
    float preamp_db;
    Band bands[NUM_BANDS];
    bool bypassed;
} EqState;

typedef struct {
    char slug[64];          /* "" for Global fallback, e.g. "hecate_gx05" */
    char label[96];         /* Display name: "HECATE GX05", "Laptop Speakers", "Global (Fallback)" */
    char node_name[128];    /* "effect_input.pweq" or "effect_input.pweq.<slug>" */
    char match_key[64];     /* "" (global), "api.bluez5.address", "node.name", or "node.description" */
    char match_val[192];    /* exact property value */
    EqState st;             /* current working curve */
    EqState saved_st;       /* last saved curve (for A/B compare & dirty indicator) */
    bool dirty_save;
} EqProfile;

typedef struct {
    uint32_t id;
    char node_name[128];
    char description[128];
    char nick[96];
    char bluez_addr[64];
    char device_api[32];
} HwSink;

static const Band DEFAULT_BANDS[NUM_BANDS] = {
    {    24.13f, 2.92f,  0.0f },
    {    34.08f, 2.92f,  0.0f },
    {    48.14f, 2.93f,  0.0f },
    {    67.99f, 2.92f,  0.0f },
    {    96.04f, 2.92f,  0.0f },
    {   135.67f, 2.92f,  0.0f },
    {   191.63f, 2.92f,  0.0f },
    {   270.69f, 2.92f,  0.0f },
    {   382.36f, 2.92f,  0.0f },
    {   540.10f, 2.92f,  0.0f },
    {   762.91f, 2.92f,  0.0f },
    {  1077.64f, 2.92f,  0.0f },
    {  1522.21f, 2.92f,  0.0f },
    {  2150.18f, 2.92f,  0.0f },
    {  3037.20f, 2.92f,  0.0f },
    {  4290.17f, 2.92f,  0.0f },
    {  6060.02f, 2.92f,  0.0f },
    {  8560.01f, 2.92f,  0.0f },
    { 12091.33f, 2.92f,  0.0f },
    { 17079.46f, 2.92f,  0.0f },
};

/* =========================================================================
 * Helpers: time, math, JSON string parsing, slugs, paths
 * ========================================================================= */

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static float clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static float snap_half(float v) {
    return roundf(v * 2.0f) * 0.5f;
}

static float db_to_mult(float db) {
    return powf(10.0f, db / 20.0f);
}

static float mult_to_db(float mult) {
    if (mult <= 1e-6f) return PREAMP_MIN;
    return clampf(20.0f * log10f(mult), PREAMP_MIN, PREAMP_MAX);
}

static void init_flat_state(EqState *st) {
    st->preamp_db = 0.0f;
    st->bypassed = false;
    memcpy(st->bands, DEFAULT_BANDS, sizeof(DEFAULT_BANDS));
}

static bool eq_states_equal(const EqState *a, const EqState *b) {
    if (fabsf(a->preamp_db - b->preamp_db) > 0.04f) return false;
    for (int i = 0; i < NUM_BANDS; i++) {
        if (fabsf(a->bands[i].gain - b->bands[i].gain) > 0.04f) return false;
        if (fabsf(a->bands[i].freq - b->bands[i].freq) > 0.05f) return false;
        if (fabsf(a->bands[i].q - b->bands[i].q) > 0.005f) return false;
    }
    return true;
}

/* Extract `"key"` string value from JSON/SPA-JSON snippet */
static bool extract_json_string(const char *src, const char *key, char *out, size_t out_len) {
    if (!src || !key || !out || out_len == 0) return false;
    char pat[96];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(src, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p && (isspace((unsigned char)*p) || *p == ':' || *p == '=')) p++;
    if (*p != '"') return false;
    p++;
    size_t k = 0;
    while (*p && *p != '"' && k + 1 < out_len) {
        if (*p == '\\' && p[1]) p++;
        out[k++] = *p++;
    }
    out[k] = '\0';
    return k > 0;
}

static void make_slug(const char *label, char *out, size_t out_len) {
    size_t k = 0;
    bool prev_us = true;
    for (const char *p = label; *p && k + 1 < out_len && k < 32; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c)) {
            out[k++] = (char)tolower(c);
            prev_us = false;
        } else if (!prev_us) {
            out[k++] = '_';
            prev_us = true;
        }
    }
    while (k > 0 && out[k - 1] == '_') k--;
    if (k == 0) {
        snprintf(out, out_len, "device");
    } else {
        out[k] = '\0';
    }
}

static int utf8_cols(const char *s) {
    int cols = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p & 0xC0) != 0x80) cols++;
    }
    return cols;
}

static void write_escaped_str(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const char *p = s; *p; p++) {
        if (*p == '"' || *p == '\\') fputc('\\', fp);
        fputc(*p, fp);
    }
    fputc('"', fp);
}

/* Exact combined RBJ peaking biquad response: peak (20-20kHz) + perceived loudness offset (80-8kHz) */
static void compute_curve_metrics(const EqState *st, float *out_peak_db, float *out_loudness_db) {
    const double fs = 48000.0;
    double b0[NUM_BANDS], b1[NUM_BANDS], b2[NUM_BANDS];
    double a0[NUM_BANDS], a1[NUM_BANDS], a2[NUM_BANDS];
    bool active[NUM_BANDS];

    for (int i = 0; i < NUM_BANDS; i++) {
        if (fabsf(st->bands[i].gain) < 0.001f) {
            active[i] = false;
            continue;
        }
        active[i] = true;
        double f0 = clampf(st->bands[i].freq, FREQ_MIN, (float)(fs * 0.49));
        double q = clampf(st->bands[i].q, Q_MIN, Q_MAX);
        double A = pow(10.0, (double)st->bands[i].gain / 40.0);
        double w0 = 2.0 * M_PI * f0 / fs;
        double cw = cos(w0);
        double sw = sin(w0);
        double alpha = sw / (2.0 * q);
        b0[i] = 1.0 + alpha * A;
        b1[i] = -2.0 * cw;
        b2[i] = 1.0 - alpha * A;
        a0[i] = 1.0 + alpha / A;
        a1[i] = -2.0 * cw;
        a2[i] = 1.0 - alpha / A;
    }

    double max_db = 0.0;
    double sum_mid_db = 0.0;
    int cnt_mid = 0;
    const int N = 220;
    const double log_min = log(20.0);
    const double log_max = log(20000.0);
    for (int k = 0; k <= N; k++) {
        double f = exp(log_min + (log_max - log_min) * ((double)k / (double)N));
        double w = 2.0 * M_PI * f / fs;
        double c1 = cos(w), s1 = sin(w);
        double c2 = cos(2.0 * w), s2 = sin(2.0 * w);
        double total_db = 0.0;
        for (int i = 0; i < NUM_BANDS; i++) {
            if (!active[i]) continue;
            double nr = b0[i] + b1[i] * c1 + b2[i] * c2;
            double ni = -(b1[i] * s1 + b2[i] * s2);
            double dr = a0[i] + a1[i] * c1 + a2[i] * c2;
            double di = -(a1[i] * s1 + a2[i] * s2);
            double num = nr * nr + ni * ni;
            double den = dr * dr + di * di;
            if (den > 1e-18 && num > 1e-18)
                total_db += 10.0 * log10(num / den);
        }
        if (total_db > max_db) max_db = total_db;
        if (f >= 80.0 && f <= 8000.0) {
            sum_mid_db += total_db;
            cnt_mid++;
        }
    }
    if (out_peak_db) *out_peak_db = (float)max_db;
    if (out_loudness_db) *out_loudness_db = (cnt_mid > 0) ? (float)(sum_mid_db / cnt_mid) : 0.0f;
}

static float compute_curve_peak_db(const EqState *st) {
    float peak = 0.0f;
    compute_curve_metrics(st, &peak, NULL);
    return peak;
}

static void get_config_dir(char *out, size_t len) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        snprintf(out, len, "%s/pipewire", xdg);
    } else {
        const char *home = getenv("HOME");
        snprintf(out, len, "%s/.config/pipewire", home ? home : ".");
    }
}

static void get_conf_path(char *out, size_t len) {
    char dir[448];
    get_config_dir(dir, sizeof(dir));
    snprintf(out, len, "%s/pipewire.conf.d/10-eq.conf", dir);
}

static void get_presets_dir(char *out, size_t len) {
    char dir[448];
    get_config_dir(dir, sizeof(dir));
    snprintf(out, len, "%s/eq-presets", dir);
}

static void ensure_dir(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static void profile_finalize_identity(EqProfile *prof) {
    if (!prof->node_name[0]) {
        if (prof->slug[0])
            snprintf(prof->node_name, sizeof(prof->node_name), "%s.%s", EQ_NODE_PREFIX, prof->slug);
        else
            snprintf(prof->node_name, sizeof(prof->node_name), "%s", EQ_NODE_PREFIX);
    }
    if (!prof->slug[0]) {
        size_t plen = strlen(EQ_NODE_PREFIX);
        if (strncmp(prof->node_name, EQ_NODE_PREFIX, plen) == 0 && prof->node_name[plen] == '.') {
            snprintf(prof->slug, sizeof(prof->slug), "%s", prof->node_name + plen + 1);
        }
    }
    if (!prof->label[0]) {
        if (!prof->match_key[0])
            snprintf(prof->label, sizeof(prof->label), "Global (Fallback)");
        else if (prof->slug[0])
            snprintf(prof->label, sizeof(prof->label), "%s", prof->slug);
        else
            snprintf(prof->label, sizeof(prof->label), "Device");
    }
}

static bool profile_is_global(const EqProfile *p) {
    return p->match_key[0] == '\0' || p->match_val[0] == '\0';
}

static bool profile_matches_sink(const EqProfile *p, const HwSink *s) {
    if (!p || !s || !p->match_key[0] || !p->match_val[0]) return false;
    if (strcmp(p->match_key, "api.bluez5.address") == 0)
        return s->bluez_addr[0] && strcmp(s->bluez_addr, p->match_val) == 0;
    if (strcmp(p->match_key, "node.name") == 0)
        return s->node_name[0] && strcmp(s->node_name, p->match_val) == 0;
    if (strcmp(p->match_key, "node.description") == 0)
        return s->description[0] && strcmp(s->description, p->match_val) == 0;
    return false;
}

/* =========================================================================
 * Multi-Profile Config & EqualizerAPO Preset I/O
 * ========================================================================= */

static void parse_target_json(const char *str, char *key_out, size_t klen,
                              char *val_out, size_t vlen) {
    key_out[0] = '\0';
    val_out[0] = '\0';
    if (!str) return;
    if (extract_json_string(str, "api.bluez5.address", val_out, vlen)) {
        snprintf(key_out, klen, "api.bluez5.address");
    } else if (extract_json_string(str, "node.name", val_out, vlen)) {
        snprintf(key_out, klen, "node.name");
    } else if (extract_json_string(str, "node.description", val_out, vlen)) {
        snprintf(key_out, klen, "node.description");
    }
}

static int load_conf_profiles(const char *path, EqProfile *profiles, int max_profiles) {
    FILE *fp = fopen(path, "r");
    if (!fp) return 0;

    int count = 0;
    EqProfile *cur = NULL;
    int cur_band = -2;
    bool in_capture = false;

    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '#' || *p == '\0') continue;

        if (strstr(p, "libpipewire-module-filter-chain")) {
            if (cur) {
                profile_finalize_identity(cur);
                cur->saved_st = cur->st;
                cur->dirty_save = false;
            }
            if (count >= max_profiles) {
                cur = NULL;
                continue;
            }
            cur = &profiles[count++];
            memset(cur, 0, sizeof(*cur));
            init_flat_state(&cur->st);
            cur_band = -2;
            in_capture = false;
            continue;
        }

        if (!cur) continue;

        if (strstr(p, "capture.props")) {
            in_capture = true;
            cur_band = -2;
            continue;
        }
        if (strstr(p, "playback.props")) {
            in_capture = false;
            cur_band = -2;
            continue;
        }

        char name[64];
        if (!in_capture && sscanf(p, "name = %63s", name) == 1) {
            if (strcmp(name, "preamp") == 0) {
                cur_band = -1;
            } else if (name[0] == 'b' && isdigit((unsigned char)name[1])) {
                int idx = atoi(name + 1);
                cur_band = (idx >= 0 && idx < NUM_BANDS) ? idx : -2;
            } else {
                cur_band = -2;
            }
            continue;
        }

        if (!in_capture && strstr(p, "control") && cur_band >= -1) {
            if (cur_band == -1) {
                char *m = strstr(p, "\"Mult\"");
                if (m) {
                    char *eq = strchr(m, '=');
                    if (eq) cur->st.preamp_db = mult_to_db(strtof(eq + 1, NULL));
                }
            } else {
                char *f = strstr(p, "\"Freq\"");
                char *q = strstr(p, "\"Q\"");
                char *g = strstr(p, "\"Gain\"");
                if (f) {
                    char *eq = strchr(f, '=');
                    if (eq) cur->st.bands[cur_band].freq = clampf(strtof(eq + 1, NULL), FREQ_MIN, FREQ_MAX);
                }
                if (q) {
                    char *eq = strchr(q, '=');
                    if (eq) cur->st.bands[cur_band].q = clampf(strtof(eq + 1, NULL), Q_MIN, Q_MAX);
                }
                if (g) {
                    char *eq = strchr(g, '=');
                    if (eq) cur->st.bands[cur_band].gain = clampf(strtof(eq + 1, NULL), GAIN_MIN, GAIN_MAX);
                }
            }
            continue;
        }

        if (in_capture) {
            if (strncmp(p, "filter.smart.target", 19) == 0) {
                char *brace = strchr(p, '{');
                if (brace) {
                    parse_target_json(brace, cur->match_key, sizeof(cur->match_key),
                                      cur->match_val, sizeof(cur->match_val));
                }
            } else if (strncmp(p, "filter.smart.disabled", 21) == 0) {
                char *eq = strchr(p, '=');
                if (eq) {
                    while (*++eq && isspace((unsigned char)*eq)) {}
                    if (strncmp(eq, "true", 4) == 0) cur->st.bypassed = true;
                    else if (strncmp(eq, "false", 5) == 0) cur->st.bypassed = false;
                }
            } else if (strncmp(p, "pweq.profile.label", 18) == 0) {
                char *q1 = strchr(p, '"');
                if (q1) {
                    char *q2 = strchr(q1 + 1, '"');
                    if (q2 && q2 > q1 + 1) {
                        size_t len = (size_t)(q2 - (q1 + 1));
                        if (len >= sizeof(cur->label)) len = sizeof(cur->label) - 1;
                        memcpy(cur->label, q1 + 1, len);
                        cur->label[len] = '\0';
                    }
                }
            } else if (strncmp(p, "node.name", 9) == 0) {
                char *q1 = strchr(p, '"');
                if (q1) {
                    char *q2 = strchr(q1 + 1, '"');
                    if (q2 && q2 > q1 + 1) {
                        size_t len = (size_t)(q2 - (q1 + 1));
                        if (len >= sizeof(cur->node_name)) len = sizeof(cur->node_name) - 1;
                        memcpy(cur->node_name, q1 + 1, len);
                        cur->node_name[len] = '\0';
                    }
                }
            }
        }
    }

    if (cur) {
        profile_finalize_identity(cur);
        cur->saved_st = cur->st;
        cur->dirty_save = false;
    }

    fclose(fp);
    return count;
}

static bool save_conf_profiles(const char *path, const EqProfile *profiles, int count) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        ensure_dir(dir);
    }

    char tmp[540];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return false;

    fprintf(fp,
            "# Managed by pweq — Native PipeWire 20-band Parametric EQ (0 extra processes, ~0 MB RAM)\n"
            "# Per-device WirePlumber smart filters: inactive chains stay passive at 0%% CPU.\n"
            "context.modules = [\n");

    for (int pi = 0; pi < count; pi++) {
        const EqProfile *prof = &profiles[pi];
        bool is_glob = profile_is_global(prof);

        char desc[140];
        if (is_glob) snprintf(desc, sizeof(desc), "Parametric EQ");
        else snprintf(desc, sizeof(desc), "Parametric EQ (%s)", prof->label);

        char smart_name[96];
        char out_name[128];
        if (prof->slug[0]) {
            snprintf(smart_name, sizeof(smart_name), "pweq.%s", prof->slug);
            snprintf(out_name, sizeof(out_name), "effect_output.pweq.%s", prof->slug);
        } else {
            snprintf(smart_name, sizeof(smart_name), "pweq");
            snprintf(out_name, sizeof(out_name), "effect_output.pweq");
        }

        fprintf(fp, "    {   name = libpipewire-module-filter-chain\n"
                    "        args = {\n"
                    "            node.description = ");
        write_escaped_str(fp, desc);
        fprintf(fp, "\n            media.name       = ");
        write_escaped_str(fp, desc);
        fprintf(fp,
                "\n            filter.graph = {\n"
                "                nodes = [\n"
                "                    {\n"
                "                        type    = builtin\n"
                "                        name    = preamp\n"
                "                        label   = linear\n"
                "                        control = { \"Mult\" = %.8f \"Add\" = 0.0 }\n"
                "                    }\n",
                db_to_mult(prof->st.preamp_db));

        for (int i = 0; i < NUM_BANDS; i++) {
            fprintf(fp,
                    "                    {\n"
                    "                        type    = builtin\n"
                    "                        name    = b%d\n"
                    "                        label   = bq_peaking\n"
                    "                        control = { \"Freq\" = %.2f \"Q\" = %.2f \"Gain\" = %.2f }\n"
                    "                    }\n",
                    i, prof->st.bands[i].freq, prof->st.bands[i].q, prof->st.bands[i].gain);
        }

        fprintf(fp,
                "                ]\n"
                "                links = [\n"
                "                    { output = \"preamp:Out\" input = \"b0:In\" }\n");
        for (int i = 0; i < NUM_BANDS - 1; i++) {
            fprintf(fp, "                    { output = \"b%d:Out\" input = \"b%d:In\" }\n", i, i + 1);
        }
        fprintf(fp,
                "                ]\n"
                "            }\n"
                "            audio.channels = 2\n"
                "            audio.position = [ FL FR ]\n"
                "            capture.props = {\n"
                "                node.name             = ");
        write_escaped_str(fp, prof->node_name);
        fprintf(fp, "\n                media.class           = Audio/Sink\n"
                    "                filter.smart          = true\n"
                    "                filter.smart.name     = ");
        write_escaped_str(fp, smart_name);
        fprintf(fp, "\n                filter.smart.disabled = %s\n"
                    "                pweq.profile.label    = ",
                prof->st.bypassed ? "true" : "false");
        write_escaped_str(fp, prof->label);
        fputc('\n', fp);

        if (!is_glob) {
            fprintf(fp, "                filter.smart.target   = { ");
            write_escaped_str(fp, prof->match_key);
            fprintf(fp, " = ");
            write_escaped_str(fp, prof->match_val);
            if (strcmp(prof->match_key, "api.bluez5.address") == 0) {
                fprintf(fp, ", \"media.class\" = \"Audio/Sink\", \"api.bluez5.profile\" = \"a2dp-sink\"");
            }
            fprintf(fp, " }\n");
        }

        fprintf(fp, "            }\n"
                    "            playback.props = {\n"
                    "                node.name          = ");
        write_escaped_str(fp, out_name);
        fprintf(fp, "\n                node.passive       = true\n");
        if (!is_glob) {
            fprintf(fp, "                node.dont-fallback = true\n"
                        "                node.linger        = true\n");
        }
        fprintf(fp, "            }\n"
                    "        }\n"
                    "    }\n");
    }

    fprintf(fp, "]\n");

    if (fclose(fp) != 0) {
        unlink(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

/* Load EqualizerAPO / AutoEQ .txt file into EqState (up to 20 bands) */
static bool load_apo_preset(const char *path, EqState *st) {
    FILE *fp = fopen(path, "r");
    if (!fp) return false;

    EqState next;
    init_flat_state(&next);
    next.bypassed = st->bypassed;

    char line[512];
    int count = 0;
    while (fgets(line, sizeof(line), fp)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '#' || *p == '\0') continue;

        if (strncasecmp(p, "Preamp:", 7) == 0) {
            next.preamp_db = clampf(strtof(p + 7, NULL), PREAMP_MIN, PREAMP_MAX);
            continue;
        }
        if (strncasecmp(p, "Filter", 6) == 0 && count < NUM_BANDS) {
            char *colon = strchr(p, ':');
            if (!colon) continue;
            char *s = colon + 1;
            while (*s && isspace((unsigned char)*s)) s++;
            bool on = (strncasecmp(s, "ON", 2) == 0);
            if (!on && strncasecmp(s, "OFF", 3) != 0) continue;

            float fc = DEFAULT_BANDS[count].freq;
            float gain = 0.0f;
            float q = 1.41f;
            char *fc_p = strcasestr(s, "Fc");
            char *g_p = strcasestr(s, "Gain");
            char *q_p = strcasestr(s, " Q ");
            if (!q_p) q_p = strcasestr(s, "\tQ ");
            if (fc_p) fc = clampf(strtof(fc_p + 2, NULL), FREQ_MIN, FREQ_MAX);
            if (g_p) gain = clampf(strtof(g_p + 4, NULL), GAIN_MIN, GAIN_MAX);
            if (q_p) q = clampf(strtof(q_p + 2, NULL), Q_MIN, Q_MAX);

            next.bands[count].freq = fc;
            next.bands[count].q = q;
            next.bands[count].gain = on ? gain : 0.0f;
            count++;
        }
    }
    fclose(fp);
    if (count == 0) return false;
    *st = next;
    return true;
}

static bool save_apo_preset(const char *path, const EqState *st) {
    char dir[768];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        ensure_dir(dir);
    }

    FILE *fp = fopen(path, "w");
    if (!fp) return false;
    fprintf(fp, "# Saved by pweq\n");
    fprintf(fp, "Preamp: %.1f dB\n", st->preamp_db);
    for (int i = 0; i < NUM_BANDS; i++) {
        fprintf(fp, "Filter %d: ON PK Fc %.2f Hz Gain %.1f dB Q %.2f\n",
                i + 1, st->bands[i].freq, st->bands[i].gain, st->bands[i].q);
    }
    return fclose(fp) == 0;
}

/* =========================================================================
 * Native PipeWire Client (Multi-Node Smart Filters + Default Sink Tracking)
 * ========================================================================= */

typedef struct PwClient PwClient;

typedef struct {
    PwClient *owner;
    bool in_use;
    struct pw_node *node;
    struct spa_hook listener;
    uint32_t node_id;
    char node_name[128];
    char slug[64];
    char label[96];
    char match_key[64];
    char match_val[192];
    bool has_live_params;
    bool has_meta_bypass;
    bool has_prop_bypass;
    bool initial_prop_bypass;
    EqState live;
} LiveEqNode;

struct PwClient {
    struct pw_thread_loop *loop;
    struct pw_context *context;
    struct pw_core *core;
    struct spa_hook core_listener;

    struct pw_registry *registry;
    struct spa_hook registry_listener;

    LiveEqNode eq_nodes[MAX_PROFILES];

    struct pw_metadata *filters_meta;
    struct spa_hook filters_meta_listener;
    uint32_t filters_meta_id;
    struct { uint32_t subject; bool disabled; } meta_bypasses[MAX_PROFILES * 2];
    int meta_bypass_count;

    struct pw_metadata *default_meta;
    struct spa_hook default_meta_listener;
    uint32_t default_meta_id;

    HwSink sinks[MAX_SINKS];
    int sink_count;
    char default_sink_name[128];
    char configured_sink_name[128];

    int pending_sync;
    bool synced;
    bool connected;
};

static LiveEqNode *find_live_node_by_name_locked(PwClient *pw, const char *node_name) {
    for (int i = 0; i < MAX_PROFILES; i++) {
        if (pw->eq_nodes[i].in_use && strcmp(pw->eq_nodes[i].node_name, node_name) == 0)
            return &pw->eq_nodes[i];
    }
    return NULL;
}

static LiveEqNode *find_live_node_by_id_locked(PwClient *pw, uint32_t id) {
    for (int i = 0; i < MAX_PROFILES; i++) {
        if (pw->eq_nodes[i].in_use && pw->eq_nodes[i].node_id == id)
            return &pw->eq_nodes[i];
    }
    return NULL;
}

static void on_core_done(void *data, uint32_t id, int seq) {
    PwClient *pw = data;
    if (id == PW_ID_CORE && seq == pw->pending_sync) {
        pw->synced = true;
        pw_thread_loop_signal(pw->loop, false);
    }
}

static void on_core_error(void *data, uint32_t id, int seq, int res, const char *message) {
    (void)seq; (void)res; (void)message;
    PwClient *pw = data;
    if (id == PW_ID_CORE) {
        pw->connected = false;
        pw_thread_loop_signal(pw->loop, false);
    }
}

static const struct pw_core_events core_events = {
    PW_VERSION_CORE_EVENTS,
    .done = on_core_done,
    .error = on_core_error,
};

static void on_node_param(void *data, int seq, uint32_t id, uint32_t index,
                          uint32_t next, const struct spa_pod *param) {
    (void)seq; (void)index; (void)next;
    LiveEqNode *en = data;
    if (id != SPA_PARAM_Props || !param) return;

    const struct spa_pod_prop *prop = spa_pod_find_prop(param, NULL, SPA_PROP_params);
    if (!prop || !spa_pod_is_struct(&prop->value)) return;

    struct spa_pod_parser parser;
    struct spa_pod_frame f;
    spa_pod_parser_pod(&parser, &prop->value);
    if (spa_pod_parser_push_struct(&parser, &f) < 0) return;

    bool found = false;
    while (true) {
        const char *key = NULL;
        if (spa_pod_parser_get_string(&parser, &key) < 0) break;

        float val = 0.0f;
        if (spa_pod_parser_get_float(&parser, &val) < 0) {
            struct spa_pod *skip = NULL;
            if (spa_pod_parser_get_pod(&parser, &skip) < 0) break;
            continue;
        }
        if (!key) continue;

        if (strcmp(key, "preamp:Mult") == 0) {
            en->live.preamp_db = mult_to_db(val);
            found = true;
        } else if (key[0] == 'b' && isdigit((unsigned char)key[1])) {
            const char *colon = strchr(key, ':');
            if (!colon) continue;
            int idx = atoi(key + 1);
            if (idx < 0 || idx >= NUM_BANDS) continue;
            const char *port = colon + 1;
            if (strcmp(port, "Freq") == 0) {
                en->live.bands[idx].freq = clampf(val, FREQ_MIN, FREQ_MAX);
                found = true;
            } else if (strcmp(port, "Q") == 0) {
                en->live.bands[idx].q = clampf(val, Q_MIN, Q_MAX);
                found = true;
            } else if (strcmp(port, "Gain") == 0) {
                en->live.bands[idx].gain = clampf(val, GAIN_MIN, GAIN_MAX);
                found = true;
            }
        }
    }
    spa_pod_parser_pop(&parser, &f);
    if (found) en->has_live_params = true;
}

static const struct pw_node_events node_events = {
    PW_VERSION_NODE_EVENTS,
    .param = on_node_param,
};

static int on_filters_metadata_property(void *data, uint32_t subject, const char *key,
                                        const char *type, const char *value) {
    (void)type;
    PwClient *pw = data;
    if (!key || strcmp(key, "filter.smart.disabled") != 0) return 0;

    /* Record in order-independent cache in case node arrives after metadata */
    int mi = -1;
    for (int i = 0; i < pw->meta_bypass_count; i++) {
        if (pw->meta_bypasses[i].subject == subject) { mi = i; break; }
    }
    if (value == NULL) {
        if (mi >= 0) {
            pw->meta_bypasses[mi] = pw->meta_bypasses[--pw->meta_bypass_count];
        }
    } else {
        bool dis = (strcmp(value, "true") == 0);
        if (mi >= 0) {
            pw->meta_bypasses[mi].disabled = dis;
        } else if (pw->meta_bypass_count < (int)(sizeof(pw->meta_bypasses) / sizeof(pw->meta_bypasses[0]))) {
            pw->meta_bypasses[pw->meta_bypass_count].subject = subject;
            pw->meta_bypasses[pw->meta_bypass_count].disabled = dis;
            pw->meta_bypass_count++;
        }
    }

    LiveEqNode *en = find_live_node_by_id_locked(pw, subject);
    if (!en) return 0;
    if (value == NULL) {
        en->has_meta_bypass = false;
        en->live.bypassed = en->initial_prop_bypass;
    } else {
        en->has_meta_bypass = true;
        en->live.bypassed = (strcmp(value, "true") == 0);
    }
    return 0;
}

static const struct pw_metadata_events filters_metadata_events = {
    PW_VERSION_METADATA_EVENTS,
    .property = on_filters_metadata_property,
};

static int on_default_metadata_property(void *data, uint32_t subject, const char *key,
                                        const char *type, const char *value) {
    (void)subject; (void)type;
    PwClient *pw = data;
    if (!key) return 0;
    if (strcmp(key, "default.audio.sink") == 0) {
        if (!value) {
            pw->default_sink_name[0] = '\0';
        } else {
            extract_json_string(value, "name", pw->default_sink_name, sizeof(pw->default_sink_name));
        }
    } else if (strcmp(key, "default.configured.audio.sink") == 0) {
        if (!value) {
            pw->configured_sink_name[0] = '\0';
        } else {
            extract_json_string(value, "name", pw->configured_sink_name, sizeof(pw->configured_sink_name));
        }
    }
    return 0;
}

static const struct pw_metadata_events default_metadata_events = {
    PW_VERSION_METADATA_EVENTS,
    .property = on_default_metadata_property,
};

static void on_registry_global(void *data, uint32_t id, uint32_t permissions,
                               const char *type, uint32_t version,
                               const struct spa_dict *props) {
    (void)permissions; (void)version;
    PwClient *pw = data;
    if (!props) return;

    if (strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
        const char *name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
        const char *mclass = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
        if (!name) return;

        size_t plen = strlen(EQ_NODE_PREFIX);
        if (strncmp(name, EQ_NODE_PREFIX, plen) == 0 &&
            (name[plen] == '\0' || name[plen] == '.')) {
            if (find_live_node_by_name_locked(pw, name)) return;
            LiveEqNode *slot = NULL;
            for (int i = 0; i < MAX_PROFILES; i++) {
                if (!pw->eq_nodes[i].in_use) {
                    slot = &pw->eq_nodes[i];
                    break;
                }
            }
            if (!slot) return;

            struct pw_node *node = pw_registry_bind(pw->registry, id, type, PW_VERSION_NODE, 0);
            if (!node) return;

            memset(slot, 0, sizeof(*slot));
            slot->owner = pw;
            slot->in_use = true;
            slot->node = node;
            slot->node_id = id;
            init_flat_state(&slot->live);
            snprintf(slot->node_name, sizeof(slot->node_name), "%s", name);
            if (name[plen] == '.')
                snprintf(slot->slug, sizeof(slot->slug), "%s", name + plen + 1);

            const char *lbl = spa_dict_lookup(props, "pweq.profile.label");
            if (lbl && lbl[0]) snprintf(slot->label, sizeof(slot->label), "%s", lbl);

            const char *tgt = spa_dict_lookup(props, "filter.smart.target");
            if (tgt && tgt[0]) {
                parse_target_json(tgt, slot->match_key, sizeof(slot->match_key),
                                  slot->match_val, sizeof(slot->match_val));
            }

            const char *dis = spa_dict_lookup(props, "filter.smart.disabled");
            slot->has_prop_bypass = (dis != NULL);
            slot->initial_prop_bypass = (dis && strcmp(dis, "true") == 0);
            slot->live.bypassed = slot->initial_prop_bypass;
            for (int mi = 0; mi < pw->meta_bypass_count; mi++) {
                if (pw->meta_bypasses[mi].subject == id) {
                    slot->has_meta_bypass = true;
                    slot->live.bypassed = pw->meta_bypasses[mi].disabled;
                    break;
                }
            }

            pw_node_add_listener(slot->node, &slot->listener, &node_events, slot);
            uint32_t ids[] = { SPA_PARAM_Props };
            pw_node_subscribe_params(slot->node, ids, 1);
            pw_node_enum_params(slot->node, 0, SPA_PARAM_Props, 0, UINT32_MAX, NULL);
        } else if (mclass && strcmp(mclass, "Audio/Sink") == 0) {
            /* Real hardware sinks (exclude filter-chain/loopback virtual sinks) */
            const char *lg = spa_dict_lookup(props, "node.link-group");
            if (lg && lg[0]) return;
            if (pw->sink_count >= MAX_SINKS) return;

            for (int i = 0; i < pw->sink_count; i++) {
                if (pw->sinks[i].id == id) return;
            }
            HwSink *s = &pw->sinks[pw->sink_count++];
            memset(s, 0, sizeof(*s));
            s->id = id;
            snprintf(s->node_name, sizeof(s->node_name), "%s", name);
            const char *desc = spa_dict_lookup(props, PW_KEY_NODE_DESCRIPTION);
            const char *nick = spa_dict_lookup(props, PW_KEY_NODE_NICK);
            const char *bz = spa_dict_lookup(props, "api.bluez5.address");
            const char *api = spa_dict_lookup(props, "device.api");
            snprintf(s->description, sizeof(s->description), "%s", desc ? desc : name);
            snprintf(s->nick, sizeof(s->nick), "%s", nick ? nick : s->description);
            if (bz && bz[0]) {
                snprintf(s->bluez_addr, sizeof(s->bluez_addr), "%s", bz);
            } else if (strncmp(name, "bluez_output.", 13) == 0 && strlen(name) >= 30) {
                /* Registry globals omit api.bluez5.address; derive MAC from bluez_output.XX_XX_... */
                char mac[18];
                bool ok = true;
                for (int k = 0; k < 17; k++) {
                    char ch = name[13 + k];
                    if (k % 3 == 2) {
                        if (ch != '_' && ch != ':') { ok = false; break; }
                        mac[k] = ':';
                    } else {
                        if (!isxdigit((unsigned char)ch)) { ok = false; break; }
                        mac[k] = (char)toupper((unsigned char)ch);
                    }
                }
                mac[17] = '\0';
                if (ok) snprintf(s->bluez_addr, sizeof(s->bluez_addr), "%s", mac);
            }
            if (api) snprintf(s->device_api, sizeof(s->device_api), "%s", api);
        }
    } else if (strcmp(type, PW_TYPE_INTERFACE_Metadata) == 0) {
        const char *mname = spa_dict_lookup(props, "metadata.name");
        if (!mname) return;
        if (strcmp(mname, "filters") == 0 && !pw->filters_meta) {
            pw->filters_meta = pw_registry_bind(pw->registry, id, type, PW_VERSION_METADATA, 0);
            if (pw->filters_meta) {
                pw->filters_meta_id = id;
                pw_metadata_add_listener(pw->filters_meta, &pw->filters_meta_listener,
                                         &filters_metadata_events, pw);
            }
        } else if (strcmp(mname, "default") == 0 && !pw->default_meta) {
            pw->default_meta = pw_registry_bind(pw->registry, id, type, PW_VERSION_METADATA, 0);
            if (pw->default_meta) {
                pw->default_meta_id = id;
                pw_metadata_add_listener(pw->default_meta, &pw->default_meta_listener,
                                         &default_metadata_events, pw);
            }
        }
    }
}

static void on_registry_global_remove(void *data, uint32_t id) {
    PwClient *pw = data;
    LiveEqNode *en = find_live_node_by_id_locked(pw, id);
    if (en && en->node) {
        spa_hook_remove(&en->listener);
        pw_proxy_destroy((struct pw_proxy *)en->node);
        memset(en, 0, sizeof(*en));
    }
    for (int i = 0; i < pw->sink_count; i++) {
        if (pw->sinks[i].id == id) {
            memmove(&pw->sinks[i], &pw->sinks[i + 1],
                    (size_t)(pw->sink_count - i - 1) * sizeof(HwSink));
            pw->sink_count--;
            break;
        }
    }
    if (id == pw->filters_meta_id && pw->filters_meta) {
        spa_hook_remove(&pw->filters_meta_listener);
        pw_proxy_destroy((struct pw_proxy *)pw->filters_meta);
        pw->filters_meta = NULL;
        pw->filters_meta_id = SPA_ID_INVALID;
    }
    if (id == pw->default_meta_id && pw->default_meta) {
        spa_hook_remove(&pw->default_meta_listener);
        pw_proxy_destroy((struct pw_proxy *)pw->default_meta);
        pw->default_meta = NULL;
        pw->default_meta_id = SPA_ID_INVALID;
    }
}

static const struct pw_registry_events registry_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = on_registry_global,
    .global_remove = on_registry_global_remove,
};

static void pw_client_sync_locked(PwClient *pw) {
    if (!pw->core || !pw->connected) return;
    pw->synced = false;
    pw->pending_sync = pw_core_sync(pw->core, PW_ID_CORE, pw->pending_sync);
    int64_t deadline = now_ms() + 800;
    while (!pw->synced && pw->connected && now_ms() < deadline) {
        pw_thread_loop_timed_wait(pw->loop, 1);
    }
}

static bool pw_client_connect(PwClient *pw) {
    memset(pw, 0, sizeof(*pw));
    pw->filters_meta_id = SPA_ID_INVALID;
    pw->default_meta_id = SPA_ID_INVALID;

    pw_init(NULL, NULL);
    pw->loop = pw_thread_loop_new("pweq", NULL);
    if (!pw->loop) return false;

    pw->context = pw_context_new(pw_thread_loop_get_loop(pw->loop), NULL, 0);
    if (!pw->context) return false;

    if (pw_thread_loop_start(pw->loop) < 0) return false;

    pw_thread_loop_lock(pw->loop);
    pw->core = pw_context_connect(pw->context, NULL, 0);
    if (!pw->core) {
        pw_thread_loop_unlock(pw->loop);
        return false;
    }
    pw->connected = true;
    pw_core_add_listener(pw->core, &pw->core_listener, &core_events, pw);
    pw->registry = pw_core_get_registry(pw->core, PW_VERSION_REGISTRY, 0);
    pw_registry_add_listener(pw->registry, &pw->registry_listener, &registry_events, pw);

    /* Three syncs: globals -> bind nodes & metadata -> receive Props & metadata properties */
    pw_client_sync_locked(pw);
    pw_client_sync_locked(pw);
    pw_client_sync_locked(pw);
    pw_thread_loop_unlock(pw->loop);
    return true;
}

static void pw_client_disconnect(PwClient *pw) {
    if (!pw->loop) return;
    pw_thread_loop_lock(pw->loop);
    for (int i = 0; i < MAX_PROFILES; i++) {
        if (pw->eq_nodes[i].in_use && pw->eq_nodes[i].node) {
            spa_hook_remove(&pw->eq_nodes[i].listener);
            pw_proxy_destroy((struct pw_proxy *)pw->eq_nodes[i].node);
            pw->eq_nodes[i].node = NULL;
            pw->eq_nodes[i].in_use = false;
        }
    }
    if (pw->filters_meta) {
        spa_hook_remove(&pw->filters_meta_listener);
        pw_proxy_destroy((struct pw_proxy *)pw->filters_meta);
        pw->filters_meta = NULL;
    }
    if (pw->default_meta) {
        spa_hook_remove(&pw->default_meta_listener);
        pw_proxy_destroy((struct pw_proxy *)pw->default_meta);
        pw->default_meta = NULL;
    }
    if (pw->registry) {
        spa_hook_remove(&pw->registry_listener);
        pw_proxy_destroy((struct pw_proxy *)pw->registry);
        pw->registry = NULL;
    }
    if (pw->core) {
        spa_hook_remove(&pw->core_listener);
        pw_core_disconnect(pw->core);
        pw->core = NULL;
    }
    pw_thread_loop_unlock(pw->loop);
    pw_thread_loop_stop(pw->loop);
    if (pw->context) {
        pw_context_destroy(pw->context);
        pw->context = NULL;
    }
    pw_thread_loop_destroy(pw->loop);
    pw->loop = NULL;
    pw_deinit();
}

static bool pw_client_node_online(PwClient *pw, const char *node_name) {
    if (!pw->loop) return false;
    pw_thread_loop_lock(pw->loop);
    bool ok = pw->connected && (find_live_node_by_name_locked(pw, node_name) != NULL);
    pw_thread_loop_unlock(pw->loop);
    return ok;
}

static bool pw_client_get_active_sink(PwClient *pw, HwSink *out) {
    if (!pw->loop || !out) return false;
    pw_thread_loop_lock(pw->loop);
    const char *want = pw->default_sink_name[0] ? pw->default_sink_name : pw->configured_sink_name;
    bool found = false;
    if (want[0]) {
        for (int i = 0; i < pw->sink_count; i++) {
            if (strcmp(pw->sinks[i].node_name, want) == 0) {
                *out = pw->sinks[i];
                found = true;
                break;
            }
        }
    }
    if (!found && pw->sink_count > 0) {
        *out = pw->sinks[0];
        found = true;
    }
    pw_thread_loop_unlock(pw->loop);
    return found;
}

static int pw_client_copy_sinks(PwClient *pw, HwSink *out, int max_out) {
    if (!pw->loop) return 0;
    pw_thread_loop_lock(pw->loop);
    int n = pw->sink_count < max_out ? pw->sink_count : max_out;
    if (n > 0) memcpy(out, pw->sinks, (size_t)n * sizeof(HwSink));
    pw_thread_loop_unlock(pw->loop);
    return n;
}

static bool pw_client_push_controls(PwClient *pw, const char *node_name,
                                    const EqState *st, uint32_t mask, bool do_sync) {
    if (!pw->loop || mask == 0) return false;
    pw_thread_loop_lock(pw->loop);
    LiveEqNode *en = pw->connected ? find_live_node_by_name_locked(pw, node_name) : NULL;
    if (!en || !en->node) {
        pw_thread_loop_unlock(pw->loop);
        return false;
    }

    uint8_t buf[8192];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    struct spa_pod_frame obj_f, struct_f;

    spa_pod_builder_push_object(&b, &obj_f, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
    spa_pod_builder_prop(&b, SPA_PROP_params, 0);
    spa_pod_builder_push_struct(&b, &struct_f);

    if (mask & (1u << NUM_BANDS)) {
        spa_pod_builder_string(&b, "preamp:Mult");
        spa_pod_builder_float(&b, db_to_mult(st->preamp_db));
    }
    for (int i = 0; i < NUM_BANDS; i++) {
        if (!(mask & (1u << i))) continue;
        char k[32];
        snprintf(k, sizeof(k), "b%d:Freq", i);
        spa_pod_builder_string(&b, k);
        spa_pod_builder_float(&b, st->bands[i].freq);

        snprintf(k, sizeof(k), "b%d:Q", i);
        spa_pod_builder_string(&b, k);
        spa_pod_builder_float(&b, st->bands[i].q);

        snprintf(k, sizeof(k), "b%d:Gain", i);
        spa_pod_builder_string(&b, k);
        spa_pod_builder_float(&b, st->bands[i].gain);
    }

    spa_pod_builder_pop(&b, &struct_f);
    struct spa_pod *pod = spa_pod_builder_pop(&b, &obj_f);
    pw_node_set_param(en->node, SPA_PARAM_Props, 0, pod);
    if (do_sync) pw_client_sync_locked(pw);
    pw_thread_loop_unlock(pw->loop);
    return true;
}

static bool pw_client_set_bypass(PwClient *pw, const char *node_name,
                                 bool bypassed, bool safeguard_global, bool do_sync) {
    if (!pw->loop) return false;
    pw_thread_loop_lock(pw->loop);
    LiveEqNode *en = pw->connected ? find_live_node_by_name_locked(pw, node_name) : NULL;
    if (!en || !pw->filters_meta) {
        pw_thread_loop_unlock(pw->loop);
        return false;
    }
    pw_metadata_set_property(pw->filters_meta, en->node_id,
                             "filter.smart.disabled", "Spa:String:JSON",
                             bypassed ? "true" : "false");
    en->live.bypassed = bypassed;
    en->has_meta_bypass = true;

    /* Safeguard: when bypassing a targeted profile, ensure Global fallback doesn't intercept */
    if (bypassed && safeguard_global && strcmp(node_name, EQ_NODE_PREFIX) != 0) {
        LiveEqNode *glob = find_live_node_by_name_locked(pw, EQ_NODE_PREFIX);
        if (glob && !glob->live.bypassed) {
            pw_metadata_set_property(pw->filters_meta, glob->node_id,
                                     "filter.smart.disabled", "Spa:String:JSON", "true");
            glob->live.bypassed = true;
            glob->has_meta_bypass = true;
        }
    }

    if (do_sync) pw_client_sync_locked(pw);
    pw_thread_loop_unlock(pw->loop);
    return true;
}

/* =========================================================================
 * Profile Merging & Active Device Auto-Selection
 * ========================================================================= */

static void sync_profiles_with_live(EqProfile *profiles, int *count, PwClient *pw) {
    if (!pw->loop) return;
    pw_thread_loop_lock(pw->loop);
    for (int i = 0; i < MAX_PROFILES; i++) {
        LiveEqNode *en = &pw->eq_nodes[i];
        if (!en->in_use) continue;

        int found = -1;
        for (int j = 0; j < *count; j++) {
            if (strcmp(profiles[j].node_name, en->node_name) == 0) {
                found = j;
                break;
            }
        }
        if (found >= 0) {
            bool conf_bypass = profiles[found].st.bypassed;
            if (en->has_live_params) {
                profiles[found].st = en->live;
                if (!en->has_meta_bypass && !en->has_prop_bypass)
                    profiles[found].st.bypassed = conf_bypass;
                profiles[found].dirty_save = !eq_states_equal(&profiles[found].st, &profiles[found].saved_st);
            } else if (en->has_meta_bypass || en->has_prop_bypass) {
                profiles[found].st.bypassed = en->live.bypassed;
            }
        } else if (*count < MAX_PROFILES) {
            EqProfile *p = &profiles[(*count)++];
            memset(p, 0, sizeof(*p));
            snprintf(p->node_name, sizeof(p->node_name), "%s", en->node_name);
            snprintf(p->slug, sizeof(p->slug), "%s", en->slug);
            snprintf(p->label, sizeof(p->label), "%s", en->label);
            snprintf(p->match_key, sizeof(p->match_key), "%s", en->match_key);
            snprintf(p->match_val, sizeof(p->match_val), "%s", en->match_val);
            profile_finalize_identity(p);
            p->st = en->live;
            p->saved_st = en->live;
            p->dirty_save = false;
        }
    }
    pw_thread_loop_unlock(pw->loop);
}

static int find_profile_for_active_sink(const EqProfile *profiles, int count, PwClient *pw) {
    if (count <= 0) return 0;
    HwSink active;
    if (pw_client_get_active_sink(pw, &active)) {
        for (int i = 0; i < count; i++) {
            if (profile_matches_sink(&profiles[i], &active)) return i;
        }
    }
    for (int i = 0; i < count; i++) {
        if (profile_is_global(&profiles[i])) return i;
    }
    return 0;
}


#endif /* PWEQ_CORE_H */
