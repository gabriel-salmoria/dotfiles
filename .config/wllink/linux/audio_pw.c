#define _GNU_SOURCE
#include "audio_pw.h"
#include <errno.h>
#include <opus/opus.h>
#include <pipewire/pipewire.h>
#include <pthread.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/buffers.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

#define AUDIO_RATE        48000
#define AUDIO_FRAME_SAMPS 480    /* 10 ms @ 48 kHz */
#define MIC_RING_SAMPS    16384  /* ~340 ms ring buffer (power of 2) */
#define RELAY_ACC_CAP     4096
#define MAX_SEEN_PORTS    1024

typedef struct {
    uint32_t port_id;
    uint32_t node_id;
    bool is_in;
    uint8_t ch; /* 0=other/mono, 1=FL, 2=FR */
} SeenPort;

struct AudioPw {
    AudioRelaySendCb relay_cb;
    void *ud;

    bool pw_inited;
    struct pw_thread_loop *loop;
    struct pw_context *ctx;
    struct pw_core *core;
    struct spa_hook core_hook;
    _Atomic bool pw_lost;
    bool want_mic_recover;
    bool want_relay_recover;

    /* Phone Mic (Phone -> PC virtual microphone via PipeWire null-audio-sink adapter + passive feeder) */
    bool mic_active;
    int mic_ev_fd;
    _Atomic bool mic_consumer;
    struct pw_registry *mic_reg;
    struct spa_hook mic_reg_hook;
    struct pw_proxy *mic_vnode;
    struct spa_hook mic_vnode_hook;
    struct pw_proxy *mic_link;
    struct pw_stream *mic_stream;
    struct spa_hook mic_listener;
    uint32_t mic_vnode_id;
    uint32_t mic_feeder_id;
    SeenPort seen_ports[MAX_SEEN_PORTS];
    int n_seen_ports;

    OpusDecoder *mic_dec;
    pthread_mutex_t mic_mu;
    int16_t mic_ring[MIC_RING_SAMPS];
    uint32_t mic_rpos;
    uint32_t mic_wpos;
    bool mic_primed;

    /* AudioRelay (PC -> Phone virtual speaker sink via null-audio-sink adapter + passive stereo reader) */
    bool relay_active;
    int relay_ev_fd;
    _Atomic bool relay_has_audio;
    int relay_silent_frames;
    struct pw_registry *relay_reg;
    struct spa_hook relay_reg_hook;
    struct pw_proxy *relay_vnode;
    struct spa_hook relay_vnode_hook;
    struct pw_proxy *relay_link_fl;
    struct pw_proxy *relay_link_fr;
    struct pw_stream *relay_stream;
    struct spa_hook relay_listener;
    uint32_t relay_vnode_id;
    uint32_t relay_reader_id;
    SeenPort relay_ports[MAX_SEEN_PORTS];
    int n_relay_ports;
    OpusEncoder *relay_enc;
    int16_t relay_acc[RELAY_ACC_CAP * 2];
    int relay_acc_frames;
    uint32_t relay_seq;
};

static uint32_t now_ms_u32(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000ULL + ts.tv_nsec / 1000000ULL);
}

/* ---------- Phone Mic Adapter Linker (Order-Independent, Zero Race) ---------- */

static void try_link_mic_locked(AudioPw *a) {
    if (!a || !a->core || a->mic_link) return;
    if (a->mic_vnode && a->mic_vnode_id == PW_ID_ANY) {
        uint32_t bid = pw_proxy_get_bound_id(a->mic_vnode);
        if (bid != PW_ID_ANY) a->mic_vnode_id = bid;
    }
    if (a->mic_stream && a->mic_feeder_id == PW_ID_ANY) {
        uint32_t nid = pw_stream_get_node_id(a->mic_stream);
        if (nid != PW_ID_ANY) a->mic_feeder_id = nid;
    }
    if (a->mic_vnode_id == PW_ID_ANY || a->mic_feeder_id == PW_ID_ANY) return;

    uint32_t vnode_in_port = PW_ID_ANY;
    uint32_t feeder_out_port = PW_ID_ANY;
    for (int i = 0; i < a->n_seen_ports; i++) {
        if (a->seen_ports[i].node_id == a->mic_vnode_id && a->seen_ports[i].is_in) {
            vnode_in_port = a->seen_ports[i].port_id;
        } else if (a->seen_ports[i].node_id == a->mic_feeder_id && !a->seen_ports[i].is_in) {
            feeder_out_port = a->seen_ports[i].port_id;
        }
    }
    if (vnode_in_port == PW_ID_ANY || feeder_out_port == PW_ID_ANY) return;

    char on[16], op[16], in_n[16], ip[16];
    snprintf(on, sizeof(on), "%u", a->mic_feeder_id);
    snprintf(op, sizeof(op), "%u", feeder_out_port);
    snprintf(in_n, sizeof(in_n), "%u", a->mic_vnode_id);
    snprintf(ip, sizeof(ip), "%u", vnode_in_port);

    struct pw_properties *lp = pw_properties_new(
        PW_KEY_LINK_OUTPUT_NODE, on,
        PW_KEY_LINK_OUTPUT_PORT, op,
        PW_KEY_LINK_INPUT_NODE, in_n,
        PW_KEY_LINK_INPUT_PORT, ip,
        PW_KEY_LINK_PASSIVE, "true",
        NULL);
    a->mic_link = pw_core_create_object(a->core, "link-factory",
                                        PW_TYPE_INTERFACE_Link, PW_VERSION_LINK,
                                        &lp->dict, 0);
    pw_properties_free(lp);
    if (a->mic_link && a->mic_reg) {
        /* Unsubscribe global registry once linked -> 0.0 idle PipeWire thread wakeups! */
        spa_hook_remove(&a->mic_reg_hook);
        pw_proxy_destroy((struct pw_proxy *)a->mic_reg);
        a->mic_reg = NULL;
        a->n_seen_ports = 0;
    }
}

static void on_mic_vnode_bound(void *ud, uint32_t global_id) {
    AudioPw *a = ud;
    a->mic_vnode_id = global_id;
    try_link_mic_locked(a);
}

static const struct pw_proxy_events mic_vnode_events = {
    PW_VERSION_PROXY_EVENTS,
    .bound = on_mic_vnode_bound,
};

static void on_mic_reg_global(void *ud, uint32_t id, uint32_t perms, const char *type,
                              uint32_t ver, const struct spa_dict *props) {
    (void)perms; (void)ver;
    AudioPw *a = ud;
    if (!props || !type || strcmp(type, PW_TYPE_INTERFACE_Port) != 0) return;
    const char *nid_s = spa_dict_lookup(props, PW_KEY_NODE_ID);
    const char *dir = spa_dict_lookup(props, PW_KEY_PORT_DIRECTION);
    if (!nid_s || !dir) return;
    uint32_t nid = (uint32_t)strtoul(nid_s, NULL, 10);
    if (a->mic_vnode_id != PW_ID_ANY && a->mic_feeder_id != PW_ID_ANY &&
        nid != a->mic_vnode_id && nid != a->mic_feeder_id) {
        return;
    }
    bool is_in = (strcmp(dir, "in") == 0);

    if (a->n_seen_ports < MAX_SEEN_PORTS) {
        a->seen_ports[a->n_seen_ports++] = (SeenPort){ .port_id = id, .node_id = nid, .is_in = is_in };
    } else {
        memmove(&a->seen_ports[0], &a->seen_ports[1], (MAX_SEEN_PORTS - 1) * sizeof(SeenPort));
        a->seen_ports[MAX_SEEN_PORTS - 1] = (SeenPort){ .port_id = id, .node_id = nid, .is_in = is_in };
    }
    try_link_mic_locked(a);
}

static void on_mic_reg_remove(void *ud, uint32_t id) {
    AudioPw *a = ud;
    for (int i = 0; i < a->n_seen_ports; i++) {
        if (a->seen_ports[i].port_id == id) {
            memmove(&a->seen_ports[i], &a->seen_ports[i + 1],
                    (size_t)(a->n_seen_ports - 1 - i) * sizeof(SeenPort));
            a->n_seen_ports--;
            break;
        }
    }
}

static const struct pw_registry_events mic_reg_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = on_mic_reg_global,
    .global_remove = on_mic_reg_remove,
};

/* ---------- Phone Mic PipeWire Process Callback ---------- */

static void notify_mic_consumer(AudioPw *a, bool active) {
    bool prev = atomic_exchange(&a->mic_consumer, active);
    if (prev != active && a->mic_ev_fd >= 0) {
        uint64_t one = 1;
        ssize_t w = write(a->mic_ev_fd, &one, sizeof(one));
        (void)w;
    }
}

static void on_mic_state_changed(void *ud, enum pw_stream_state old,
                                 enum pw_stream_state state, const char *err) {
    (void)old; (void)err;
    AudioPw *a = ud;
    if ((state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING) && a->mic_stream) {
        uint32_t nid = pw_stream_get_node_id(a->mic_stream);
        if (nid != PW_ID_ANY) {
            a->mic_feeder_id = nid;
            try_link_mic_locked(a);
        }
    }
    bool streaming = (state == PW_STREAM_STATE_STREAMING);
    if (!streaming) {
        /* Flush stale buffered PCM so the next consumer starts cleanly without old audio */
        pthread_mutex_lock(&a->mic_mu);
        a->mic_rpos = a->mic_wpos = 0;
        a->mic_primed = false;
        pthread_mutex_unlock(&a->mic_mu);
    }
    notify_mic_consumer(a, streaming);
}

static void on_mic_process(void *ud) {
    AudioPw *a = ud;
    struct pw_buffer *b = pw_stream_dequeue_buffer(a->mic_stream);
    if (!b) return;

    struct spa_buffer *buf = b->buffer;
    int16_t *dst = buf->datas[0].data;
    if (!dst) { pw_stream_queue_buffer(a->mic_stream, b); return; }

    uint32_t max_frames = buf->datas[0].maxsize / sizeof(int16_t);
    uint32_t req = b->requested ? (uint32_t)b->requested : AUDIO_FRAME_SAMPS;
    if (req > max_frames) req = max_frames;

    pthread_mutex_lock(&a->mic_mu);
    uint32_t avail = a->mic_wpos - a->mic_rpos;
    /* Wait for at least 1.5 frames (~15 ms) to prime jitter buffer */
    if (!a->mic_primed) {
        if (avail >= AUDIO_FRAME_SAMPS + AUDIO_FRAME_SAMPS / 2) a->mic_primed = true;
    }
    if (a->mic_primed && avail >= req) {
        for (uint32_t i = 0; i < req; i++) {
            dst[i] = a->mic_ring[(a->mic_rpos + i) & (MIC_RING_SAMPS - 1)];
        }
        a->mic_rpos += req;
        /* Keep latency bounded (< 60 ms): trim excess backlog smoothly */
        avail = a->mic_wpos - a->mic_rpos;
        if (avail > AUDIO_FRAME_SAMPS * 6U) {
            a->mic_rpos = a->mic_wpos - AUDIO_FRAME_SAMPS * 2U;
        }
    } else if (a->mic_primed && a->mic_dec && req <= AUDIO_FRAME_SAMPS * 2U) {
        /* Opus Packet Loss Concealment on brief underrun */
        int dec = opus_decode(a->mic_dec, NULL, 0, dst, (int)req, 0);
        if (dec < (int)req) memset(dst, 0, req * sizeof(int16_t));
        if (avail == 0) a->mic_primed = false;
    } else {
        memset(dst, 0, req * sizeof(int16_t));
    }
    pthread_mutex_unlock(&a->mic_mu);

    buf->datas[0].chunk->offset = 0;
    buf->datas[0].chunk->stride = sizeof(int16_t);
    buf->datas[0].chunk->size = req * sizeof(int16_t);
    pw_stream_queue_buffer(a->mic_stream, b);
}

static const struct pw_stream_events mic_stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_mic_state_changed,
    .process = on_mic_process,
};

/* ---------- Phone Speaker (AudioRelay) Adapter Stereo Linker ---------- */

static uint8_t parse_port_channel(const struct spa_dict *props) {
    const char *ch = spa_dict_lookup(props, PW_KEY_AUDIO_CHANNEL);
    if (!ch) ch = spa_dict_lookup(props, PW_KEY_PORT_NAME);
    if (!ch) return 0;
    if (strcmp(ch, "FL") == 0 || strstr(ch, "_FL") != NULL) return 1;
    if (strcmp(ch, "FR") == 0 || strstr(ch, "_FR") != NULL) return 2;
    return 0;
}

static struct pw_proxy *create_passive_link(struct pw_core *core,
                                            uint32_t out_node, uint32_t out_port,
                                            uint32_t in_node, uint32_t in_port) {
    char on[16], op[16], in_n[16], ip[16];
    snprintf(on, sizeof(on), "%u", out_node);
    snprintf(op, sizeof(op), "%u", out_port);
    snprintf(in_n, sizeof(in_n), "%u", in_node);
    snprintf(ip, sizeof(ip), "%u", in_port);
    struct pw_properties *lp = pw_properties_new(
        PW_KEY_LINK_OUTPUT_NODE, on,
        PW_KEY_LINK_OUTPUT_PORT, op,
        PW_KEY_LINK_INPUT_NODE, in_n,
        PW_KEY_LINK_INPUT_PORT, ip,
        PW_KEY_LINK_PASSIVE, "true",
        NULL);
    struct pw_proxy *link = pw_core_create_object(core, "link-factory",
                                                  PW_TYPE_INTERFACE_Link, PW_VERSION_LINK,
                                                  &lp->dict, 0);
    pw_properties_free(lp);
    return link;
}

static void try_link_relay_locked(AudioPw *a) {
    if (!a || !a->core || (a->relay_link_fl && a->relay_link_fr)) return;
    if (a->relay_vnode && a->relay_vnode_id == PW_ID_ANY) {
        uint32_t bid = pw_proxy_get_bound_id(a->relay_vnode);
        if (bid != PW_ID_ANY) a->relay_vnode_id = bid;
    }
    if (a->relay_stream && a->relay_reader_id == PW_ID_ANY) {
        uint32_t nid = pw_stream_get_node_id(a->relay_stream);
        if (nid != PW_ID_ANY) a->relay_reader_id = nid;
    }
    if (a->relay_vnode_id == PW_ID_ANY || a->relay_reader_id == PW_ID_ANY) return;

    uint32_t v_out_fl = PW_ID_ANY, v_out_fr = PW_ID_ANY;
    uint32_t r_in_fl  = PW_ID_ANY, r_in_fr  = PW_ID_ANY;
    for (int i = 0; i < a->n_relay_ports; i++) {
        const SeenPort *sp = &a->relay_ports[i];
        if (sp->node_id == a->relay_vnode_id && !sp->is_in) {
            if (sp->ch == 1) v_out_fl = sp->port_id;
            else if (sp->ch == 2) v_out_fr = sp->port_id;
        } else if (sp->node_id == a->relay_reader_id && sp->is_in) {
            if (sp->ch == 1) r_in_fl = sp->port_id;
            else if (sp->ch == 2) r_in_fr = sp->port_id;
        }
    }
    if (!a->relay_link_fl && v_out_fl != PW_ID_ANY && r_in_fl != PW_ID_ANY) {
        a->relay_link_fl = create_passive_link(a->core, a->relay_vnode_id, v_out_fl,
                                               a->relay_reader_id, r_in_fl);
    }
    if (!a->relay_link_fr && v_out_fr != PW_ID_ANY && r_in_fr != PW_ID_ANY) {
        a->relay_link_fr = create_passive_link(a->core, a->relay_vnode_id, v_out_fr,
                                               a->relay_reader_id, r_in_fr);
    }
    if (a->relay_link_fl && a->relay_link_fr && a->relay_reg) {
        /* Unsubscribe global registry once stereo passive links are bound -> 0.0 idle wakeups! */
        spa_hook_remove(&a->relay_reg_hook);
        pw_proxy_destroy((struct pw_proxy *)a->relay_reg);
        a->relay_reg = NULL;
        a->n_relay_ports = 0;
    }
}

static void on_relay_vnode_bound(void *ud, uint32_t global_id) {
    AudioPw *a = ud;
    a->relay_vnode_id = global_id;
    try_link_relay_locked(a);
}

static const struct pw_proxy_events relay_vnode_events = {
    PW_VERSION_PROXY_EVENTS,
    .bound = on_relay_vnode_bound,
};

static void on_relay_reg_global(void *ud, uint32_t id, uint32_t perms, const char *type,
                                uint32_t ver, const struct spa_dict *props) {
    (void)perms; (void)ver;
    AudioPw *a = ud;
    if (!props || !type || strcmp(type, PW_TYPE_INTERFACE_Port) != 0) return;
    const char *nid_s = spa_dict_lookup(props, PW_KEY_NODE_ID);
    const char *dir = spa_dict_lookup(props, PW_KEY_PORT_DIRECTION);
    if (!nid_s || !dir) return;
    uint32_t nid = (uint32_t)strtoul(nid_s, NULL, 10);
    if (a->relay_vnode_id != PW_ID_ANY && a->relay_reader_id != PW_ID_ANY &&
        nid != a->relay_vnode_id && nid != a->relay_reader_id) {
        return;
    }
    SeenPort sp = {
        .port_id = id,
        .node_id = nid,
        .is_in = (strcmp(dir, "in") == 0),
        .ch = parse_port_channel(props),
    };
    if (a->n_relay_ports < MAX_SEEN_PORTS) {
        a->relay_ports[a->n_relay_ports++] = sp;
    } else {
        memmove(&a->relay_ports[0], &a->relay_ports[1], (MAX_SEEN_PORTS - 1) * sizeof(SeenPort));
        a->relay_ports[MAX_SEEN_PORTS - 1] = sp;
    }
    try_link_relay_locked(a);
}

static void on_relay_reg_remove(void *ud, uint32_t id) {
    AudioPw *a = ud;
    for (int i = 0; i < a->n_relay_ports; i++) {
        if (a->relay_ports[i].port_id == id) {
            memmove(&a->relay_ports[i], &a->relay_ports[i + 1],
                    (size_t)(a->n_relay_ports - 1 - i) * sizeof(SeenPort));
            a->n_relay_ports--;
            break;
        }
    }
}

static const struct pw_registry_events relay_reg_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = on_relay_reg_global,
    .global_remove = on_relay_reg_remove,
};

/* ---------- AudioRelay (PC -> Phone) PipeWire Capture Callback ---------- */

static void notify_relay_audio(AudioPw *a, bool active) {
    bool prev = atomic_exchange(&a->relay_has_audio, active);
    if (prev != active && a->relay_ev_fd >= 0) {
        uint64_t one = 1;
        ssize_t w = write(a->relay_ev_fd, &one, sizeof(one));
        (void)w;
    }
}

static void on_relay_state_changed(void *ud, enum pw_stream_state old,
                                   enum pw_stream_state state, const char *err) {
    (void)old; (void)err;
    AudioPw *a = ud;
    if ((state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING) && a->relay_stream) {
        uint32_t nid = pw_stream_get_node_id(a->relay_stream);
        if (nid != PW_ID_ANY) {
            a->relay_reader_id = nid;
            try_link_relay_locked(a);
        }
    }
    if (state != PW_STREAM_STATE_STREAMING) {
        a->relay_acc_frames = 0;
        a->relay_silent_frames = 150;
        notify_relay_audio(a, false);
    }
}

static void on_relay_process(void *ud) {
    AudioPw *a = ud;
    struct pw_buffer *b = pw_stream_dequeue_buffer(a->relay_stream);
    if (!b) return;

    struct spa_buffer *buf = b->buffer;
    const int16_t *src = buf->datas[0].data;
    if (src && a->relay_enc && a->relay_cb) {
        uint32_t bytes = buf->datas[0].chunk->size;
        uint32_t off = buf->datas[0].chunk->offset;
        const int16_t *pcm = (const int16_t *)((const uint8_t *)src + off);
        int frames = (int)(bytes / (sizeof(int16_t) * 2U));

        int pos = 0;
        while (pos < frames) {
            int space = RELAY_ACC_CAP - a->relay_acc_frames;
            int take = (frames - pos < space) ? (frames - pos) : space;
            memcpy(&a->relay_acc[a->relay_acc_frames * 2], &pcm[pos * 2],
                   (size_t)take * 2U * sizeof(int16_t));
            a->relay_acc_frames += take;
            pos += take;

            while (a->relay_acc_frames >= AUDIO_FRAME_SAMPS) {
                /* Noise-floor silence gate (-72 dBFS = |sample| <= 8): ignores PipeWire/EQ
                 * float->S16 dither and enters 0-packet standby after 1.5 s of silence! */
                bool nonzero = false;
                for (int i = 0; i < AUDIO_FRAME_SAMPS * 2; i++) {
                    int v = a->relay_acc[i];
                    if (v > 8 || v < -8) { nonzero = true; break; }
                }
                if (nonzero) {
                    a->relay_silent_frames = 0;
                    notify_relay_audio(a, true);
                } else if (a->relay_silent_frames < 150) {
                    a->relay_silent_frames++;
                    if (a->relay_silent_frames >= 150) notify_relay_audio(a, false);
                }

                if (a->relay_silent_frames < 150) {
                    uint8_t pkt[AUDIO_HDR_SIZE + 512];
                    opus_int32 n = opus_encode(a->relay_enc, a->relay_acc, AUDIO_FRAME_SAMPS,
                                               pkt + AUDIO_HDR_SIZE, 512);
                    if (n > 0) {
                        wl_put_u32(pkt + 0, a->relay_seq++);
                        wl_put_u32(pkt + 4, now_ms_u32());
                        pkt[8] = AUDIO_FLAG_STEREO;
                        a->relay_cb(a->ud, pkt, AUDIO_HDR_SIZE + (size_t)n);
                    }
                }
                int rem = a->relay_acc_frames - AUDIO_FRAME_SAMPS;
                if (rem > 0) {
                    memmove(a->relay_acc, &a->relay_acc[AUDIO_FRAME_SAMPS * 2],
                            (size_t)rem * 2U * sizeof(int16_t));
                }
                a->relay_acc_frames = rem;
            }
        }
    }
    pw_stream_queue_buffer(a->relay_stream, b);
}

static const struct pw_stream_events relay_stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_relay_state_changed,
    .process = on_relay_process,
};

/* ---------- On-Demand PipeWire Thread Loop Lifecycle (0 Idle Threads!) ---------- */

static void on_core_error(void *ud, uint32_t id, int seq, int res, const char *message) {
    (void)seq; (void)message;
    AudioPw *a = ud;
    if (id == PW_ID_CORE && (res == -EPIPE || res == -ECONNRESET || res == -ESHUTDOWN)) {
        atomic_store(&a->pw_lost, true);
        if (a->mic_ev_fd >= 0) {
            uint64_t one = 1;
            ssize_t w = write(a->mic_ev_fd, &one, sizeof(one));
            (void)w;
        }
    }
}

static const struct pw_core_events core_events = {
    PW_VERSION_CORE_EVENTS,
    .error = on_core_error,
};

static bool ensure_loop(AudioPw *a) {
    if (a->loop && a->core) return true;
    if (!a->pw_inited) {
        pw_init(NULL, NULL);
        a->pw_inited = true;
    }
    a->loop = pw_thread_loop_new("wllink-audio", NULL);
    if (!a->loop) return false;
    if (pw_thread_loop_start(a->loop) != 0) {
        pw_thread_loop_destroy(a->loop);
        a->loop = NULL;
        return false;
    }
    pw_thread_loop_lock(a->loop);
    a->ctx = pw_context_new(pw_thread_loop_get_loop(a->loop), NULL, 0);
    if (a->ctx) a->core = pw_context_connect(a->ctx, NULL, 0);
    if (a->core) {
        memset(&a->core_hook, 0, sizeof(a->core_hook));
        pw_core_add_listener(a->core, &a->core_hook, &core_events, a);
    }
    pw_thread_loop_unlock(a->loop);
    if (!a->core) {
        pw_thread_loop_lock(a->loop);
        if (a->ctx) { pw_context_destroy(a->ctx); a->ctx = NULL; }
        pw_thread_loop_unlock(a->loop);
        pw_thread_loop_stop(a->loop);
        pw_thread_loop_destroy(a->loop);
        a->loop = NULL;
        return false;
    }
    return true;
}

static void maybe_stop_loop(AudioPw *a) {
    if (!a->loop || a->mic_active || a->relay_active) return;
    pw_thread_loop_lock(a->loop);
    if (a->core) {
        spa_hook_remove(&a->core_hook);
        pw_core_disconnect(a->core);
        a->core = NULL;
    }
    if (a->ctx)  { pw_context_destroy(a->ctx); a->ctx = NULL; }
    pw_thread_loop_unlock(a->loop);
    pw_thread_loop_stop(a->loop);
    pw_thread_loop_destroy(a->loop);
    a->loop = NULL;
}

/* ---------- Public API ---------- */

AudioPw *audio_pw_create(AudioRelaySendCb relay_cb, void *ud) {
    AudioPw *a = calloc(1, sizeof(*a));
    if (!a) return NULL;
    a->relay_cb = relay_cb;
    a->ud = ud;
    a->mic_vnode_id = PW_ID_ANY;
    a->mic_feeder_id = PW_ID_ANY;
    a->relay_vnode_id = PW_ID_ANY;
    a->relay_reader_id = PW_ID_ANY;
    a->mic_ev_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    atomic_init(&a->mic_consumer, false);
    a->relay_ev_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    atomic_init(&a->relay_has_audio, false);
    atomic_init(&a->pw_lost, false);
    pthread_mutex_init(&a->mic_mu, NULL);
    return a;
}

void audio_pw_destroy(AudioPw *a) {
    if (!a) return;
    audio_pw_set_mic(a, false);
    audio_pw_set_relay(a, false);
    if (a->mic_ev_fd >= 0) {
        close(a->mic_ev_fd);
        a->mic_ev_fd = -1;
    }
    if (a->relay_ev_fd >= 0) {
        close(a->relay_ev_fd);
        a->relay_ev_fd = -1;
    }
    pthread_mutex_destroy(&a->mic_mu);
    if (a->pw_inited) pw_deinit();
    free(a);
}

static void teardown_mic_locked(AudioPw *a) {
    if (a->mic_link) {
        pw_proxy_destroy(a->mic_link);
        a->mic_link = NULL;
    }
    if (a->mic_stream) {
        spa_hook_remove(&a->mic_listener);
        pw_stream_destroy(a->mic_stream);
        a->mic_stream = NULL;
    }
    if (a->mic_vnode) {
        spa_hook_remove(&a->mic_vnode_hook);
        pw_proxy_destroy(a->mic_vnode);
        a->mic_vnode = NULL;
    }
    if (a->mic_reg) {
        spa_hook_remove(&a->mic_reg_hook);
        pw_proxy_destroy((struct pw_proxy *)a->mic_reg);
        a->mic_reg = NULL;
    }
    a->mic_vnode_id = PW_ID_ANY;
    a->mic_feeder_id = PW_ID_ANY;
    a->n_seen_ports = 0;
    a->mic_active = false;
    atomic_store(&a->mic_consumer, false);
}

bool audio_pw_set_mic(AudioPw *a, bool enable) {
    if (!a) return false;
    if (!enable) a->want_mic_recover = false;
    if (enable == a->mic_active) return true;

    if (!enable) {
        if (a->loop) {
            pw_thread_loop_lock(a->loop);
            teardown_mic_locked(a);
            pw_thread_loop_unlock(a->loop);
        } else {
            a->mic_active = false;
        }
        pthread_mutex_lock(&a->mic_mu);
        if (a->mic_dec) { opus_decoder_destroy(a->mic_dec); a->mic_dec = NULL; }
        a->mic_rpos = a->mic_wpos = 0;
        a->mic_primed = false;
        pthread_mutex_unlock(&a->mic_mu);
        maybe_stop_loop(a);
        return true;
    }

    int err = 0;
    OpusDecoder *dec = opus_decoder_create(AUDIO_RATE, 1, &err);
    if (!dec || err != OPUS_OK) return false;

    if (!ensure_loop(a)) {
        opus_decoder_destroy(dec);
        return false;
    }

    pthread_mutex_lock(&a->mic_mu);
    a->mic_dec = dec;
    a->mic_rpos = a->mic_wpos = 0;
    a->mic_primed = false;
    pthread_mutex_unlock(&a->mic_mu);

    pw_thread_loop_lock(a->loop);
    a->mic_vnode_id = PW_ID_ANY;
    a->mic_feeder_id = PW_ID_ANY;
    a->n_seen_ports = 0;

    a->mic_reg = pw_core_get_registry(a->core, PW_VERSION_REGISTRY, 0);
    if (!a->mic_reg) {
        teardown_mic_locked(a);
        pw_thread_loop_unlock(a->loop);
        pthread_mutex_lock(&a->mic_mu);
        opus_decoder_destroy(a->mic_dec);
        a->mic_dec = NULL;
        pthread_mutex_unlock(&a->mic_mu);
        maybe_stop_loop(a);
        return false;
    }
    memset(&a->mic_reg_hook, 0, sizeof(a->mic_reg_hook));
    pw_registry_add_listener(a->mic_reg, &a->mic_reg_hook, &mic_reg_events, a);

    /* Official PipeWire virtual microphone node (real capture_MONO + input_MONO ports,
     * selectable as @DEFAULT_AUDIO_SOURCE@, visible in wlrec/OBS/audiopick/browsers!) */
    struct pw_properties *nprops = pw_properties_new(
        "factory.name", "support.null-audio-sink",
        PW_KEY_NODE_NAME, "wllink_phone_mic",
        PW_KEY_NODE_DESCRIPTION, "Phone Mic",
        PW_KEY_MEDIA_CLASS, "Audio/Source/Virtual",
        PW_KEY_AUDIO_CHANNELS, "1",
        SPA_KEY_AUDIO_POSITION, "[MONO]",
        "monitor.channel-volumes", "true",
        "monitor.passthrough", "true",
        "node.pause-on-idle", "true",
        "session.suspend-timeout-seconds", "1",
        PW_KEY_PRIORITY_SESSION, "1500",
        "device.icon-name", "phone",
        NULL);
    a->mic_vnode = pw_core_create_object(a->core, "adapter",
                                         PW_TYPE_INTERFACE_Node, PW_VERSION_NODE,
                                         &nprops->dict, 0);
    pw_properties_free(nprops);
    if (!a->mic_vnode) {
        teardown_mic_locked(a);
        pw_thread_loop_unlock(a->loop);
        pthread_mutex_lock(&a->mic_mu);
        opus_decoder_destroy(a->mic_dec);
        a->mic_dec = NULL;
        pthread_mutex_unlock(&a->mic_mu);
        maybe_stop_loop(a);
        return false;
    }
    memset(&a->mic_vnode_hook, 0, sizeof(a->mic_vnode_hook));
    pw_proxy_add_listener(a->mic_vnode, &a->mic_vnode_hook, &mic_vnode_events, a);

    /* Internal passive feeder stream linked exclusively to wllink_phone_mic:input_MONO
     * (NO AUTOCONNECT -> never routes to speakers; node.virtual=true -> hidden from mixer apps!) */
    struct pw_properties *sprops = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CATEGORY, "Playback",
        PW_KEY_MEDIA_ROLE, "Communication",
        PW_KEY_NODE_NAME, "wllink_phone_mic_in",
        PW_KEY_NODE_DESCRIPTION, "Phone Mic Feeder",
        PW_KEY_NODE_VIRTUAL, "true",
        PW_KEY_NODE_PASSIVE, "true",
        PW_KEY_NODE_LATENCY, "480/48000",
        NULL);
    a->mic_stream = pw_stream_new(a->core, "wllink_phone_mic_in", sprops);
    if (!a->mic_stream) {
        teardown_mic_locked(a);
        pw_thread_loop_unlock(a->loop);
        pthread_mutex_lock(&a->mic_mu);
        opus_decoder_destroy(a->mic_dec);
        a->mic_dec = NULL;
        pthread_mutex_unlock(&a->mic_mu);
        maybe_stop_loop(a);
        return false;
    }
    memset(&a->mic_listener, 0, sizeof(a->mic_listener));
    pw_stream_add_listener(a->mic_stream, &a->mic_listener, &mic_stream_events, a);

    uint8_t pbuf[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pbuf, sizeof(pbuf));
    const struct spa_pod *params[2];
    struct spa_audio_info_raw info = SPA_AUDIO_INFO_RAW_INIT(
        .format = SPA_AUDIO_FORMAT_S16,
        .channels = 1,
        .rate = AUDIO_RATE,
        .position = { SPA_AUDIO_CHANNEL_MONO });
    params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info);
    params[1] = spa_pod_builder_add_object(&b,
        SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(2, 2, 4));

    int r = pw_stream_connect(a->mic_stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                              PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
                              params, 2);
    if (r < 0) {
        teardown_mic_locked(a);
        pw_thread_loop_unlock(a->loop);
        pthread_mutex_lock(&a->mic_mu);
        opus_decoder_destroy(a->mic_dec);
        a->mic_dec = NULL;
        pthread_mutex_unlock(&a->mic_mu);
        maybe_stop_loop(a);
        return false;
    }
    a->mic_active = true;
    pw_thread_loop_unlock(a->loop);
    return true;
}

static void teardown_relay_locked(AudioPw *a) {
    if (a->relay_link_fl) {
        pw_proxy_destroy(a->relay_link_fl);
        a->relay_link_fl = NULL;
    }
    if (a->relay_link_fr) {
        pw_proxy_destroy(a->relay_link_fr);
        a->relay_link_fr = NULL;
    }
    if (a->relay_stream) {
        spa_hook_remove(&a->relay_listener);
        pw_stream_destroy(a->relay_stream);
        a->relay_stream = NULL;
    }
    if (a->relay_vnode) {
        spa_hook_remove(&a->relay_vnode_hook);
        pw_proxy_destroy(a->relay_vnode);
        a->relay_vnode = NULL;
    }
    if (a->relay_reg) {
        spa_hook_remove(&a->relay_reg_hook);
        pw_proxy_destroy((struct pw_proxy *)a->relay_reg);
        a->relay_reg = NULL;
    }
    a->relay_vnode_id = PW_ID_ANY;
    a->relay_reader_id = PW_ID_ANY;
    a->n_relay_ports = 0;
    a->relay_active = false;
    atomic_store(&a->relay_has_audio, false);
}

bool audio_pw_set_relay(AudioPw *a, bool enable) {
    if (!a) return false;
    if (!enable) a->want_relay_recover = false;
    if (enable == a->relay_active) return true;

    if (!enable) {
        if (a->loop) {
            pw_thread_loop_lock(a->loop);
            teardown_relay_locked(a);
            pw_thread_loop_unlock(a->loop);
        } else {
            a->relay_active = false;
            atomic_store(&a->relay_has_audio, false);
        }
        if (a->relay_enc) { opus_encoder_destroy(a->relay_enc); a->relay_enc = NULL; }
        a->relay_acc_frames = 0;
        a->relay_silent_frames = 0;
        maybe_stop_loop(a);
        return true;
    }

    int err = 0;
    OpusEncoder *enc = opus_encoder_create(AUDIO_RATE, 2, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &err);
    if (!enc || err != OPUS_OK) return false;
    opus_encoder_ctl(enc, OPUS_SET_BITRATE(96000));
    opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(5));
    opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC));

    if (!ensure_loop(a)) {
        opus_encoder_destroy(enc);
        return false;
    }
    a->relay_enc = enc;
    a->relay_acc_frames = 0;
    a->relay_silent_frames = 150; /* start in silent standby until audio actually plays into Phone Speaker */
    a->relay_seq = 0;
    atomic_store(&a->relay_has_audio, false);

    pw_thread_loop_lock(a->loop);
    a->relay_vnode_id = PW_ID_ANY;
    a->relay_reader_id = PW_ID_ANY;
    a->n_relay_ports = 0;

    a->relay_reg = pw_core_get_registry(a->core, PW_VERSION_REGISTRY, 0);
    if (!a->relay_reg) {
        teardown_relay_locked(a);
        pw_thread_loop_unlock(a->loop);
        opus_encoder_destroy(a->relay_enc);
        a->relay_enc = NULL;
        maybe_stop_loop(a);
        return false;
    }
    memset(&a->relay_reg_hook, 0, sizeof(a->relay_reg_hook));
    pw_registry_add_listener(a->relay_reg, &a->relay_reg_hook, &relay_reg_events, a);

    /* Real selectable PipeWire Audio/Sink ("Phone Speaker") visible in audiopick & pweq!
     * priority.session=800 keeps headphones/laptop speakers default until user selects it;
     * monitor.channel-volumes=true applies native PipeWire volume & mute; pause-on-idle=true -> 0% idle CPU. */
    struct pw_properties *nprops = pw_properties_new(
        "factory.name", "support.null-audio-sink",
        PW_KEY_NODE_NAME, "wllink_phone_speaker",
        PW_KEY_NODE_DESCRIPTION, "Phone Speaker",
        PW_KEY_MEDIA_CLASS, "Audio/Sink",
        PW_KEY_AUDIO_CHANNELS, "2",
        SPA_KEY_AUDIO_POSITION, "[FL FR]",
        "monitor.channel-volumes", "true",
        "node.pause-on-idle", "true",
        "session.suspend-timeout-seconds", "1",
        PW_KEY_PRIORITY_SESSION, "800",
        "device.icon-name", "phone",
        NULL);
    a->relay_vnode = pw_core_create_object(a->core, "adapter",
                                           PW_TYPE_INTERFACE_Node, PW_VERSION_NODE,
                                           &nprops->dict, 0);
    pw_properties_free(nprops);
    if (!a->relay_vnode) {
        teardown_relay_locked(a);
        pw_thread_loop_unlock(a->loop);
        opus_encoder_destroy(a->relay_enc);
        a->relay_enc = NULL;
        maybe_stop_loop(a);
        return false;
    }
    memset(&a->relay_vnode_hook, 0, sizeof(a->relay_vnode_hook));
    pw_proxy_add_listener(a->relay_vnode, &a->relay_vnode_hook, &relay_vnode_events, a);

    /* Passive hidden stereo reader linked exclusively to wllink_phone_speaker:monitor_FL/FR
     * (NO AUTOCONNECT -> never touches laptop speakers/Bluetooth; node.virtual=true -> hidden from mixers!) */
    struct pw_properties *sprops = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Music",
        PW_KEY_NODE_NAME, "wllink_phone_speaker_out",
        PW_KEY_NODE_DESCRIPTION, "Phone Speaker Reader",
        PW_KEY_NODE_VIRTUAL, "true",
        PW_KEY_NODE_PASSIVE, "true",
        PW_KEY_NODE_LATENCY, "480/48000",
        NULL);
    a->relay_stream = pw_stream_new(a->core, "wllink_phone_speaker_out", sprops);
    if (!a->relay_stream) {
        teardown_relay_locked(a);
        pw_thread_loop_unlock(a->loop);
        opus_encoder_destroy(a->relay_enc);
        a->relay_enc = NULL;
        maybe_stop_loop(a);
        return false;
    }
    memset(&a->relay_listener, 0, sizeof(a->relay_listener));
    pw_stream_add_listener(a->relay_stream, &a->relay_listener, &relay_stream_events, a);

    uint8_t pbuf[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pbuf, sizeof(pbuf));
    const struct spa_pod *params[2];
    struct spa_audio_info_raw info = SPA_AUDIO_INFO_RAW_INIT(
        .format = SPA_AUDIO_FORMAT_S16,
        .channels = 2,
        .rate = AUDIO_RATE,
        .position = { SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR });
    params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info);
    params[1] = spa_pod_builder_add_object(&b,
        SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(2, 2, 4));

    int r = pw_stream_connect(a->relay_stream, PW_DIRECTION_INPUT, PW_ID_ANY,
                              PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
                              params, 2);
    if (r < 0) {
        teardown_relay_locked(a);
        pw_thread_loop_unlock(a->loop);
        opus_encoder_destroy(a->relay_enc);
        a->relay_enc = NULL;
        maybe_stop_loop(a);
        return false;
    }
    a->relay_active = true;
    pw_thread_loop_unlock(a->loop);
    return true;
}

bool audio_pw_mic_active(const AudioPw *a)   { return a && (a->mic_active || a->want_mic_recover); }
bool audio_pw_relay_active(const AudioPw *a) { return a && (a->relay_active || a->want_relay_recover); }

bool audio_pw_needs_recover(const AudioPw *a) {
    return a && (atomic_load(&a->pw_lost) || a->want_mic_recover || a->want_relay_recover);
}

bool audio_pw_recover(AudioPw *a) {
    if (!a) return true;
    if (atomic_exchange(&a->pw_lost, false)) {
        if (a->mic_active) a->want_mic_recover = true;
        if (a->relay_active) a->want_relay_recover = true;
        if (a->loop) {
            pw_thread_loop_lock(a->loop);
            teardown_mic_locked(a);
            teardown_relay_locked(a);
            if (a->core) {
                spa_hook_remove(&a->core_hook);
                pw_core_disconnect(a->core);
                a->core = NULL;
            }
            if (a->ctx) { pw_context_destroy(a->ctx); a->ctx = NULL; }
            pw_thread_loop_unlock(a->loop);
            pw_thread_loop_stop(a->loop);
            pw_thread_loop_destroy(a->loop);
            a->loop = NULL;
        }
        pthread_mutex_lock(&a->mic_mu);
        if (a->mic_dec) { opus_decoder_destroy(a->mic_dec); a->mic_dec = NULL; }
        a->mic_rpos = a->mic_wpos = 0;
        a->mic_primed = false;
        pthread_mutex_unlock(&a->mic_mu);
        if (a->relay_enc) { opus_encoder_destroy(a->relay_enc); a->relay_enc = NULL; }
        a->relay_acc_frames = 0;
        a->relay_silent_frames = 150;
    }
    if (!a->want_mic_recover && !a->want_relay_recover) return true;
    if (!ensure_loop(a)) return false;
    if (a->want_mic_recover) {
        if (!audio_pw_set_mic(a, true)) return false;
        a->want_mic_recover = false;
    }
    if (a->want_relay_recover) {
        if (!audio_pw_set_relay(a, true)) return false;
        a->want_relay_recover = false;
    }
    return true;
}

int audio_pw_mic_event_fd(const AudioPw *a) {
    return a ? a->mic_ev_fd : -1;
}

bool audio_pw_mic_has_consumer(const AudioPw *a) {
    return a && a->mic_active && atomic_load(&a->mic_consumer);
}

int audio_pw_relay_event_fd(const AudioPw *a) {
    return a ? a->relay_ev_fd : -1;
}

bool audio_pw_relay_has_audio(const AudioPw *a) {
    return a && a->relay_active && atomic_load(&a->relay_has_audio);
}

void audio_pw_push_mic_packet(AudioPw *a, const uint8_t *pkt, size_t len) {
    if (!a || !a->mic_active || !pkt || len <= AUDIO_HDR_SIZE) return;
    int16_t pcm[AUDIO_FRAME_SAMPS * 4];
    pthread_mutex_lock(&a->mic_mu);
    if (a->mic_dec) {
        int n = opus_decode(a->mic_dec, pkt + AUDIO_HDR_SIZE, (opus_int32)(len - AUDIO_HDR_SIZE),
                            pcm, AUDIO_FRAME_SAMPS * 4, 0);
        if (n > 0) {
            for (int i = 0; i < n; i++) {
                a->mic_ring[(a->mic_wpos + (uint32_t)i) & (MIC_RING_SAMPS - 1)] = pcm[i];
            }
            a->mic_wpos += (uint32_t)n;
        }
    }
    pthread_mutex_unlock(&a->mic_mu);
}
