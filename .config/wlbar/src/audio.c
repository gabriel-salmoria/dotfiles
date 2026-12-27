#define _GNU_SOURCE
#include "audio.h"
#include <math.h>
#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>
#include <spa/param/props.h>
#include <spa/param/route.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PW_SINKS   32
#define MAX_PW_DEVS    16
#define MAX_DEV_ROUTES 16

typedef struct {
    bool in_use;
    uint32_t id;
    char name[128];
    uint32_t device_id;      /* 0 if virtual sink */
    int32_t profile_device;  /* card.profile.device, -1 if none */

    struct pw_node *proxy;
    struct spa_hook listener;

    bool has_props;
    bool muted;
    double cubic_vol; /* 0.0 .. 1.5 */
    int n_channels;
} SinkNode;

typedef struct {
    int32_t route_index;
    int32_t route_device;
    int n_channels;
    bool valid;
} DevRoute;

typedef struct {
    bool in_use;
    uint32_t id;
    struct pw_device *proxy;
    struct spa_hook listener;
    DevRoute routes[MAX_DEV_ROUTES];
    int n_routes;
} AudioDevice;

struct AudioMon {
    struct pw_loop *loop;
    struct pw_context *ctx;
    struct pw_core *core;
    struct pw_registry *reg;
    struct spa_hook reg_listener;

    struct pw_metadata *meta;
    struct spa_hook meta_listener;
    uint32_t meta_id;

    char default_sink_name[128];
    char configured_sink_name[128];

    SinkNode sinks[MAX_PW_SINKS];
    AudioDevice devs[MAX_PW_DEVS];

    bool ready;
    int vol_pct;
    bool muted;
    bool dirty;
};

static bool extract_json_name(const char *json, char *out, size_t out_sz) {
    if (!json || !out || out_sz == 0) return false;
    const char *p = strstr(json, "\"name\"");
    if (!p) return false;
    p = strchr(p + 6, ':');
    if (!p) return false;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '"') return false;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < out_sz) {
        if (*p == '\\' && p[1]) p++;
        out[i++] = *p++;
    }
    out[i] = '\0';
    return i > 0;
}

static SinkNode *find_default_sink(AudioMon *a) {
    const char *target = a->default_sink_name[0] ? a->default_sink_name : a->configured_sink_name;
    if (target[0]) {
        for (int i = 0; i < MAX_PW_SINKS; i++) {
            if (a->sinks[i].in_use && strcmp(a->sinks[i].name, target) == 0) {
                return &a->sinks[i];
            }
        }
    }
    for (int i = 0; i < MAX_PW_SINKS; i++) {
        if (a->sinks[i].in_use && a->sinks[i].has_props) return &a->sinks[i];
    }
    return NULL;
}

static void recompute_output(AudioMon *a) {
    SinkNode *sn = find_default_sink(a);
    bool nready = (sn != NULL && sn->has_props);
    int npct = nready ? (int)lround(sn->cubic_vol * 100.0) : 0;
    bool nmut = nready ? sn->muted : false;
    if (nready != a->ready || npct != a->vol_pct || nmut != a->muted) {
        a->ready = nready;
        a->vol_pct = npct;
        a->muted = nmut;
        a->dirty = true;
    }
}

/* ---------- PipeWire Metadata Listener ---------- */

static int on_meta_property(void *ud, uint32_t id, const char *key, const char *type, const char *value) {
    (void)type;
    AudioMon *a = ud;
    if (id != 0 || !key) return 0;
    if (strcmp(key, "default.audio.sink") == 0) {
        if (value && extract_json_name(value, a->default_sink_name, sizeof(a->default_sink_name))) {
            recompute_output(a);
        } else if (!value) {
            a->default_sink_name[0] = '\0';
            recompute_output(a);
        }
    } else if (strcmp(key, "default.configured.audio.sink") == 0) {
        if (value && extract_json_name(value, a->configured_sink_name, sizeof(a->configured_sink_name))) {
            recompute_output(a);
        } else if (!value) {
            a->configured_sink_name[0] = '\0';
            recompute_output(a);
        }
    }
    return 0;
}

static const struct pw_metadata_events meta_events = {
    PW_VERSION_METADATA_EVENTS,
    .property = on_meta_property,
};

/* ---------- PipeWire Node Listener (Sink Props) ---------- */

typedef struct {
    AudioMon *a;
    int idx;
} NodeHookCtx;

static void on_node_param(void *ud, int seq, uint32_t id, uint32_t index, uint32_t next,
                          const struct spa_pod *param) {
    (void)seq; (void)index; (void)next;
    SinkNode *sn = ud;
    if (!param || id != SPA_PARAM_Props) return;
    if (!spa_pod_is_object(param)) return;

    const struct spa_pod_object *obj = (const struct spa_pod_object *)param;
    const struct spa_pod_prop *prop;
    bool saw_vol = false, saw_mute = false;
    bool mute = sn->muted;
    double cubic = sn->cubic_vol;
    int nch = sn->n_channels;

    SPA_POD_OBJECT_FOREACH(obj, prop) {
        if (prop->key == SPA_PROP_mute) {
            bool b = false;
            if (spa_pod_get_bool(&prop->value, &b) == 0) {
                mute = b;
                saw_mute = true;
            }
        } else if (prop->key == SPA_PROP_channelVolumes) {
            uint32_t n = 0;
            const float *vols = spa_pod_get_array(&prop->value, &n);
            if (vols && n > 0 && spa_pod_is_array(&prop->value) &&
                SPA_POD_ARRAY_VALUE_TYPE(&prop->value) == SPA_TYPE_Float) {
                double sum = 0.0;
                for (uint32_t i = 0; i < n; i++) sum += (double)vols[i];
                double avg = sum / (double)n;
                if (avg < 0.0) avg = 0.0;
                cubic = cbrt(avg);
                nch = (int)n;
                saw_vol = true;
            }
        }
    }
    if (saw_vol || saw_mute) {
        sn->muted = mute;
        sn->cubic_vol = cubic;
        if (nch > 0) sn->n_channels = nch;
        sn->has_props = true;
    }
}

/* Wrapper carrying AudioMon* via offsetof/container trick */
static AudioMon *g_audio_inst = NULL;

static void on_node_param_wrap(void *ud, int seq, uint32_t id, uint32_t index, uint32_t next,
                               const struct spa_pod *param) {
    on_node_param(ud, seq, id, index, next, param);
    if (g_audio_inst) recompute_output(g_audio_inst);
}

static const struct pw_node_events node_events = {
    PW_VERSION_NODE_EVENTS,
    .param = on_node_param_wrap,
};

/* ---------- PipeWire Device Listener (Output Routes for Hardware Volume Control) ---------- */

static void on_device_param(void *ud, int seq, uint32_t id, uint32_t index, uint32_t next,
                            const struct spa_pod *param) {
    (void)seq; (void)index; (void)next;
    AudioDevice *dev = ud;
    if (!param || id != SPA_PARAM_Route || !spa_pod_is_object(param)) return;

    int32_t r_idx = -1, r_dev = -1;
    uint32_t r_dir = 0;
    const struct spa_pod *r_props = NULL;
    if (spa_pod_parse_object(param,
                             SPA_TYPE_OBJECT_ParamRoute, NULL,
                             SPA_PARAM_ROUTE_index,     SPA_POD_OPT_Int(&r_idx),
                             SPA_PARAM_ROUTE_direction, SPA_POD_OPT_Id(&r_dir),
                             SPA_PARAM_ROUTE_device,    SPA_POD_OPT_Int(&r_dev),
                             SPA_PARAM_ROUTE_props,     SPA_POD_OPT_Pod(&r_props)) < 0) {
        return;
    }
    if (r_dir != SPA_DIRECTION_OUTPUT || r_idx < 0 || r_dev < 0) return;

    int nch = 2;
    if (r_props && spa_pod_is_object(r_props)) {
        const struct spa_pod_prop *p = spa_pod_find_prop(r_props, NULL, SPA_PROP_channelVolumes);
        if (p && spa_pod_is_array(&p->value)) {
            uint32_t n = 0;
            spa_pod_get_array(&p->value, &n);
            if (n > 0 && n <= 8) nch = (int)n;
        }
    }

    for (int i = 0; i < dev->n_routes; i++) {
        if (dev->routes[i].route_device == r_dev) {
            dev->routes[i].route_index = r_idx;
            dev->routes[i].n_channels = nch;
            dev->routes[i].valid = true;
            return;
        }
    }
    if (dev->n_routes < MAX_DEV_ROUTES) {
        DevRoute *dr = &dev->routes[dev->n_routes++];
        dr->route_index = r_idx;
        dr->route_device = r_dev;
        dr->n_channels = nch;
        dr->valid = true;
    }
}

static const struct pw_device_events device_events = {
    PW_VERSION_DEVICE_EVENTS,
    .param = on_device_param,
};

/* ---------- Registry ---------- */

static void free_sink(SinkNode *sn) {
    if (!sn->in_use) return;
    spa_hook_remove(&sn->listener);
    if (sn->proxy) pw_proxy_destroy((struct pw_proxy *)sn->proxy);
    memset(sn, 0, sizeof(*sn));
}

static void free_dev(AudioDevice *dev) {
    if (!dev->in_use) return;
    spa_hook_remove(&dev->listener);
    if (dev->proxy) pw_proxy_destroy((struct pw_proxy *)dev->proxy);
    memset(dev, 0, sizeof(*dev));
}

static void on_reg_global(void *ud, uint32_t id, uint32_t perms, const char *type,
                          uint32_t version, const struct spa_dict *props) {
    (void)perms; (void)version;
    AudioMon *a = ud;
    if (!type || !props) return;

    if (strcmp(type, PW_TYPE_INTERFACE_Metadata) == 0) {
        const char *mn = spa_dict_lookup(props, PW_KEY_METADATA_NAME);
        if (mn && strcmp(mn, "default") == 0 && !a->meta) {
            a->meta = pw_registry_bind(a->reg, id, type, PW_VERSION_METADATA, 0);
            if (a->meta) {
                a->meta_id = id;
                pw_metadata_add_listener(a->meta, &a->meta_listener, &meta_events, a);
            }
        }
        return;
    }

    if (strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
        const char *mc = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
        const char *nn = spa_dict_lookup(props, PW_KEY_NODE_NAME);
        if (!mc || !nn || !strstr(mc, "Audio/Sink")) return;

        SinkNode *slot = NULL;
        for (int i = 0; i < MAX_PW_SINKS; i++) {
            if (!a->sinks[i].in_use) { slot = &a->sinks[i]; break; }
        }
        if (!slot) return;

        struct pw_node *proxy = pw_registry_bind(a->reg, id, type, PW_VERSION_NODE, 0);
        if (!proxy) return;

        memset(slot, 0, sizeof(*slot));
        slot->in_use = true;
        slot->id = id;
        slot->proxy = proxy;
        slot->n_channels = 2;
        slot->profile_device = -1;
        snprintf(slot->name, sizeof(slot->name), "%s", nn);

        const char *did = spa_dict_lookup(props, PW_KEY_DEVICE_ID);
        if (did) slot->device_id = (uint32_t)strtoul(did, NULL, 10);
        const char *cpd = spa_dict_lookup(props, "card.profile.device");
        if (cpd) slot->profile_device = (int32_t)strtol(cpd, NULL, 10);

        pw_node_add_listener(proxy, &slot->listener, &node_events, slot);
        uint32_t ids[1] = { SPA_PARAM_Props };
        pw_node_subscribe_params(proxy, ids, 1);
        pw_node_enum_params(proxy, 0, SPA_PARAM_Props, 0, UINT32_MAX, NULL);
        return;
    }

    if (strcmp(type, PW_TYPE_INTERFACE_Device) == 0) {
        const char *mc = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
        if (!mc || strcmp(mc, "Audio/Device") != 0) return;

        AudioDevice *slot = NULL;
        for (int i = 0; i < MAX_PW_DEVS; i++) {
            if (!a->devs[i].in_use) { slot = &a->devs[i]; break; }
        }
        if (!slot) return;

        struct pw_device *proxy = pw_registry_bind(a->reg, id, type, PW_VERSION_DEVICE, 0);
        if (!proxy) return;

        memset(slot, 0, sizeof(*slot));
        slot->in_use = true;
        slot->id = id;
        slot->proxy = proxy;
        pw_device_add_listener(proxy, &slot->listener, &device_events, slot);
        uint32_t ids[1] = { SPA_PARAM_Route };
        pw_device_subscribe_params(proxy, ids, 1);
        pw_device_enum_params(proxy, 0, SPA_PARAM_Route, 0, UINT32_MAX, NULL);
    }
}

static void on_reg_remove(void *ud, uint32_t id) {
    AudioMon *a = ud;
    if (a->meta && a->meta_id == id) {
        spa_hook_remove(&a->meta_listener);
        pw_proxy_destroy((struct pw_proxy *)a->meta);
        a->meta = NULL;
        a->meta_id = 0;
        return;
    }
    for (int i = 0; i < MAX_PW_SINKS; i++) {
        if (a->sinks[i].in_use && a->sinks[i].id == id) {
            free_sink(&a->sinks[i]);
            recompute_output(a);
            return;
        }
    }
    for (int i = 0; i < MAX_PW_DEVS; i++) {
        if (a->devs[i].in_use && a->devs[i].id == id) {
            free_dev(&a->devs[i]);
            return;
        }
    }
}

static const struct pw_registry_events reg_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = on_reg_global,
    .global_remove = on_reg_remove,
};

/* ---------- Native Volume & Mute Control (Zero Forks!) ---------- */

static bool apply_sink_param(AudioMon *a, SinkNode *sn, bool set_mute, bool new_mute,
                             bool set_vol, double new_cubic) {
    if (!a || !sn || !sn->proxy) return false;
    int nch = sn->n_channels > 0 && sn->n_channels <= 8 ? sn->n_channels : 2;
    float vols[8];
    float lin = (float)(new_cubic * new_cubic * new_cubic);
    for (int i = 0; i < nch; i++) vols[i] = lin;

    /* Prefer Device SPA_PARAM_Route (with save=true) on hardware sinks so WirePlumber persists it */
    if (sn->device_id != 0 && sn->profile_device >= 0) {
        for (int i = 0; i < MAX_PW_DEVS; i++) {
            AudioDevice *dev = &a->devs[i];
            if (!dev->in_use || dev->id != sn->device_id || !dev->proxy) continue;
            for (int r = 0; r < dev->n_routes; r++) {
                if (dev->routes[r].valid && dev->routes[r].route_device == sn->profile_device) {
                    int rnch = dev->routes[r].n_channels > 0 ? dev->routes[r].n_channels : nch;
                    for (int c = 0; c < rnch && c < 8; c++) vols[c] = lin;

                    uint8_t buf[512];
                    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
                    struct spa_pod_frame f1, f2;
                    spa_pod_builder_push_object(&b, &f1, SPA_TYPE_OBJECT_ParamRoute, SPA_PARAM_Route);
                    spa_pod_builder_add(&b,
                                        SPA_PARAM_ROUTE_index,  SPA_POD_Int(dev->routes[r].route_index),
                                        SPA_PARAM_ROUTE_device, SPA_POD_Int(dev->routes[r].route_device),
                                        SPA_PARAM_ROUTE_save,   SPA_POD_Bool(true),
                                        0);
                    spa_pod_builder_prop(&b, SPA_PARAM_ROUTE_props, 0);
                    spa_pod_builder_push_object(&b, &f2, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
                    if (set_mute) spa_pod_builder_add(&b, SPA_PROP_mute, SPA_POD_Bool(new_mute), 0);
                    if (set_vol) {
                        spa_pod_builder_add(&b, SPA_PROP_channelVolumes,
                                            SPA_POD_Array(sizeof(float), SPA_TYPE_Float, (uint32_t)rnch, vols), 0);
                    }
                    spa_pod_builder_pop(&b, &f2);
                    struct spa_pod *pod = spa_pod_builder_pop(&b, &f1);
                    pw_device_set_param(dev->proxy, SPA_PARAM_Route, 0, pod);
                    pw_loop_iterate(a->loop, 0);
                    return true;
                }
            }
        }
    }

    /* Fallback: set SPA_PARAM_Props directly on the Node (virtual / filter sinks) */
    uint8_t buf[256];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    struct spa_pod_frame f;
    spa_pod_builder_push_object(&b, &f, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
    if (set_mute) spa_pod_builder_add(&b, SPA_PROP_mute, SPA_POD_Bool(new_mute), 0);
    if (set_vol) {
        spa_pod_builder_add(&b, SPA_PROP_channelVolumes,
                            SPA_POD_Array(sizeof(float), SPA_TYPE_Float, (uint32_t)nch, vols), 0);
    }
    struct spa_pod *pod = spa_pod_builder_pop(&b, &f);
    pw_node_set_param(sn->proxy, SPA_PARAM_Props, 0, pod);
    pw_loop_iterate(a->loop, 0);
    return true;
}

bool audio_toggle_mute(AudioMon *a) {
    if (!a) return false;
    SinkNode *sn = find_default_sink(a);
    if (!sn) return false;
    bool nm = !sn->muted;
    return apply_sink_param(a, sn, true, nm, false, 0.0);
}

bool audio_adjust_volume(AudioMon *a, double delta) {
    if (!a) return false;
    SinkNode *sn = find_default_sink(a);
    if (!sn) return false;
    double nv = sn->cubic_vol + delta;
    if (nv < 0.0) nv = 0.0;
    if (nv > 1.50) nv = 1.50;
    return apply_sink_param(a, sn, false, false, true, nv);
}

/* ---------- Lifecycle ---------- */

AudioMon *audio_create(void) {
    pw_init(NULL, NULL);
    AudioMon *a = calloc(1, sizeof(*a));
    if (!a) return NULL;
    g_audio_inst = a;

    a->loop = pw_loop_new(NULL);
    if (!a->loop) { free(a); g_audio_inst = NULL; return NULL; }
    a->ctx = pw_context_new(a->loop, NULL, 0);
    if (!a->ctx) { pw_loop_destroy(a->loop); free(a); g_audio_inst = NULL; return NULL; }
    a->core = pw_context_connect(a->ctx, NULL, 0);
    if (!a->core) {
        pw_context_destroy(a->ctx);
        pw_loop_destroy(a->loop);
        free(a);
        g_audio_inst = NULL;
        return NULL;
    }

    a->reg = pw_core_get_registry(a->core, PW_VERSION_REGISTRY, 0);
    pw_registry_add_listener(a->reg, &a->reg_listener, &reg_events, a);

    /* Brief initial sync iterations so startup already has volume/mute */
    for (int i = 0; i < 6; i++) pw_loop_iterate(a->loop, 5);
    recompute_output(a);
    a->dirty = false;
    return a;
}

void audio_destroy(AudioMon *a) {
    if (!a) return;
    for (int i = 0; i < MAX_PW_SINKS; i++) free_sink(&a->sinks[i]);
    for (int i = 0; i < MAX_PW_DEVS; i++) free_dev(&a->devs[i]);
    if (a->meta) {
        spa_hook_remove(&a->meta_listener);
        pw_proxy_destroy((struct pw_proxy *)a->meta);
    }
    if (a->reg) {
        spa_hook_remove(&a->reg_listener);
        pw_proxy_destroy((struct pw_proxy *)a->reg);
    }
    if (a->core) pw_core_disconnect(a->core);
    if (a->ctx)  pw_context_destroy(a->ctx);
    if (a->loop) pw_loop_destroy(a->loop);
    if (g_audio_inst == a) g_audio_inst = NULL;
    free(a);
    pw_deinit();
}

int audio_get_fd(const AudioMon *a) {
    return (a && a->loop) ? pw_loop_get_fd(a->loop) : -1;
}

bool audio_on_event(AudioMon *a) {
    if (!a || !a->loop) return false;
    a->dirty = false;
    pw_loop_iterate(a->loop, 0);
    return a->dirty;
}

void audio_fill_snap(const AudioMon *a, BarSnap *snap) {
    if (!a || !snap) return;
    snap->audio_ready = a->ready;
    snap->audio_pct = a->vol_pct;
    snap->audio_muted = a->muted;
}
