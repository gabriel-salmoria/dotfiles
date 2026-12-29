#define _GNU_SOURCE
#include "ipc.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

typedef struct MetaNode {
    IpcMetaEvent ev;
    struct MetaNode *next;
} MetaNode;

struct DaemonIpc {
    int fd;
    char *rx_buf;
    size_t rx_len;
    size_t rx_cap;
    bool spawned_once;
    MetaNode *meta_head;
    MetaNode *meta_tail;
};

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void get_sock_path(char *out, size_t cap) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && *rt) snprintf(out, cap, "%s/wlspot/wlspot.sock", rt);
    else snprintf(out, cap, "/tmp/wlspot.sock");
}

static int try_connect_nonblock(void) {
    char path[256];
    get_sock_path(path, sizeof(path));
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    str_copy(sa.sun_path, sizeof(sa.sun_path), path);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        close(fd);
        return -1;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    return fd;
}

static void spawn_daemon(void) {
    pid_t p = fork();
    if (p != 0) return;
    setsid();
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, 0);
        dup2(devnull, 1);
        dup2(devnull, 2);
        close(devnull);
    }
    close_range(3, ~0U, 0);
    const char *home = getenv("HOME");
    char bin[PATH_MAX];
    if (home) {
        snprintf(bin, sizeof(bin), "%s/.local/bin/wlspot-d", home);
        execl(bin, "wlspot-d", (char *)NULL);
    }
    execlp("wlspot-d", "wlspot-d", (char *)NULL);
    _exit(127);
}

static void push_meta(DaemonIpc *ipc, IpcMetaEvent *ev) {
    MetaNode *n = calloc(1, sizeof(MetaNode));
    if (!n) { ipc_meta_free(ev); return; }
    n->ev = *ev;
    memset(ev, 0, sizeof(*ev));
    if (ipc->meta_tail) ipc->meta_tail->next = n;
    else ipc->meta_head = n;
    ipc->meta_tail = n;
}

DaemonIpc *ipc_create(void) {
    DaemonIpc *ipc = calloc(1, sizeof(DaemonIpc));
    if (!ipc) return NULL;
    ipc->fd = -1;
    ipc->rx_cap = 32768;
    ipc->rx_buf = malloc(ipc->rx_cap);
    return ipc;
}

void ipc_destroy(DaemonIpc *ipc) {
    if (!ipc) return;
    if (ipc->fd >= 0) close(ipc->fd);
    while (ipc->meta_head) {
        MetaNode *n = ipc->meta_head->next;
        ipc_meta_free(&ipc->meta_head->ev);
        free(ipc->meta_head);
        ipc->meta_head = n;
    }
    free(ipc->rx_buf);
    free(ipc);
}

bool ipc_ensure_connected(DaemonIpc *ipc, bool auto_spawn) {
    if (!ipc) return false;
    if (ipc->fd >= 0) return true;
    ipc->fd = try_connect_nonblock();
    if (ipc->fd >= 0) return true;
    if (!auto_spawn) return false;

    if (!ipc->spawned_once) {
        ipc->spawned_once = true;
        spawn_daemon();
    }
    for (int i = 0; i < 30; i++) {
        usleep(40000);
        ipc->fd = try_connect_nonblock();
        if (ipc->fd >= 0) return true;
    }
    return false;
}

int ipc_get_fd(const DaemonIpc *ipc) { return ipc ? ipc->fd : -1; }

static void send_json_line(DaemonIpc *ipc, const char *json) {
    if (!ipc || !json) return;
    if (ipc->fd < 0 && !ipc_ensure_connected(ipc, true)) return;
    size_t len = strlen(json);
    char *line = malloc(len + 2);
    if (!line) return;
    memcpy(line, json, len);
    line[len] = '\n';
    line[len + 1] = '\0';
    size_t off = 0;
    while (off < len + 1) {
        ssize_t w = write(ipc->fd, line + off, (len + 1) - off);
        if (w > 0) {
            off += (size_t)w;
        } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            usleep(1000);
        } else {
            close(ipc->fd);
            ipc->fd = -1;
            ipc->spawned_once = false;
            break;
        }
    }
    free(line);
}

static void add_track_mut(yyjson_mut_doc *doc, yyjson_mut_val *obj, const Track *t) {
    yyjson_mut_obj_add_str(doc, obj, "uri", t->uri);
    yyjson_mut_obj_add_str(doc, obj, "title", t->title);
    yyjson_mut_obj_add_str(doc, obj, "artist", t->artist);
    yyjson_mut_obj_add_str(doc, obj, "album", t->album);
    yyjson_mut_obj_add_str(doc, obj, "album_id", t->album_id);
    yyjson_mut_obj_add_str(doc, obj, "artist_id", t->artist_id);
    yyjson_mut_obj_add_str(doc, obj, "artist_parts", t->artist_parts);
    yyjson_mut_obj_add_str(doc, obj, "artist_ids", t->artist_ids);
    yyjson_mut_obj_add_str(doc, obj, "cover_url", t->cover_url);
    yyjson_mut_obj_add_uint(doc, obj, "duration_ms", t->duration_ms);
}

static void parse_track_ipc(yyjson_val *v, Track *t) {
    memset(t, 0, sizeof(*t));
    if (!v || !yyjson_is_obj(v)) return;
    yyjson_val *u = yyjson_obj_get(v, "uri");
    if (u && yyjson_is_str(u)) {
        str_copy(t->uri, sizeof(t->uri), yyjson_get_str(u));
        const char *last = strrchr(t->uri, ':');
        if (last) str_copy(t->id, sizeof(t->id), last + 1);
    }
    yyjson_val *x;
    if ((x = yyjson_obj_get(v, "title")) && yyjson_is_str(x)) str_copy(t->title, sizeof(t->title), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "artist")) && yyjson_is_str(x)) str_copy(t->artist, sizeof(t->artist), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "album")) && yyjson_is_str(x)) str_copy(t->album, sizeof(t->album), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "album_id")) && yyjson_is_str(x)) str_copy(t->album_id, sizeof(t->album_id), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "artist_id")) && yyjson_is_str(x)) str_copy(t->artist_id, sizeof(t->artist_id), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "artist_parts")) && yyjson_is_str(x)) str_copy(t->artist_parts, sizeof(t->artist_parts), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "artist_ids")) && yyjson_is_str(x)) str_copy(t->artist_ids, sizeof(t->artist_ids), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "cover_url")) && yyjson_is_str(x)) str_copy(t->cover_url, sizeof(t->cover_url), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "duration_ms")) && yyjson_is_int(x)) t->duration_ms = (uint32_t)yyjson_get_uint(x);
}

static void parse_album_ipc(yyjson_val *v, Album *a) {
    memset(a, 0, sizeof(*a));
    if (!v || !yyjson_is_obj(v)) return;
    yyjson_val *x;
    if ((x = yyjson_obj_get(v, "id")) && yyjson_is_str(x)) str_copy(a->id, sizeof(a->id), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "name")) && yyjson_is_str(x)) str_copy(a->name, sizeof(a->name), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "artist")) && yyjson_is_str(x)) str_copy(a->artist, sizeof(a->artist), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "artist_id")) && yyjson_is_str(x)) str_copy(a->artist_id, sizeof(a->artist_id), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "artist_parts")) && yyjson_is_str(x)) str_copy(a->artist_parts, sizeof(a->artist_parts), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "artist_ids")) && yyjson_is_str(x)) str_copy(a->artist_ids, sizeof(a->artist_ids), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "cover_url")) && yyjson_is_str(x)) str_copy(a->cover_url, sizeof(a->cover_url), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "release_date")) && yyjson_is_str(x)) str_copy(a->release_date, sizeof(a->release_date), yyjson_get_str(x));
    if ((x = yyjson_obj_get(v, "total_tracks")) && yyjson_is_int(x)) a->total_tracks = (int)yyjson_get_sint(x);
}

static bool apply_line(DaemonIpc *ipc, const char *line, size_t len, PlayerState *st) {
    yyjson_doc *doc = yyjson_read(line, len, 0);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *tp = yyjson_obj_get(root, "type");
    if (!tp || !yyjson_is_str(tp)) {
        yyjson_doc_free(doc);
        return false;
    }
    const char *kind = yyjson_get_str(tp);

    if (strcmp(kind, "artist_profile") == 0) {
        IpcMetaEvent ev = {0};
        ev.kind = IPC_META_ARTIST;
        yyjson_val *x;
        if ((x = yyjson_obj_get(root, "id")) && yyjson_is_str(x)) str_copy(ev.id, sizeof(ev.id), yyjson_get_str(x));
        if ((x = yyjson_obj_get(root, "name")) && yyjson_is_str(x)) str_copy(ev.title, sizeof(ev.title), yyjson_get_str(x));
        if ((x = yyjson_obj_get(root, "cover_url")) && yyjson_is_str(x)) str_copy(ev.cover_url, sizeof(ev.cover_url), yyjson_get_str(x));
        yyjson_val *tr = yyjson_obj_get(root, "tracks");
        if (tr && yyjson_is_arr(tr)) {
            size_t i, m; yyjson_val *it;
            yyjson_arr_foreach(tr, i, m, it) {
                Track t; parse_track_ipc(it, &t);
                if (t.id[0]) track_list_push(&ev.tracks, &t);
            }
        }
        yyjson_val *al = yyjson_obj_get(root, "albums");
        if (al && yyjson_is_arr(al)) {
            size_t i, m; yyjson_val *it;
            yyjson_arr_foreach(al, i, m, it) {
                Album a; parse_album_ipc(it, &a);
                if (a.id[0]) album_list_push(&ev.albums, &a);
            }
        }
        push_meta(ipc, &ev);
        yyjson_doc_free(doc);
        return true;
    }

    if (strcmp(kind, "radio_result") == 0) {
        IpcMetaEvent ev = {0};
        ev.kind = IPC_META_RADIO;
        yyjson_val *x;
        if ((x = yyjson_obj_get(root, "seed_uri")) && yyjson_is_str(x)) str_copy(ev.id, sizeof(ev.id), yyjson_get_str(x));
        if ((x = yyjson_obj_get(root, "playlist_uri")) && yyjson_is_str(x)) str_copy(ev.uri, sizeof(ev.uri), yyjson_get_str(x));
        if ((x = yyjson_obj_get(root, "title")) && yyjson_is_str(x)) str_copy(ev.title, sizeof(ev.title), yyjson_get_str(x));
        yyjson_val *tr = yyjson_obj_get(root, "tracks");
        if (tr && yyjson_is_arr(tr)) {
            size_t i, m; yyjson_val *it;
            yyjson_arr_foreach(tr, i, m, it) {
                Track t; parse_track_ipc(it, &t);
                if (t.id[0]) track_list_push(&ev.tracks, &t);
            }
        }
        push_meta(ipc, &ev);
        yyjson_doc_free(doc);
        return true;
    }

    if (strcmp(kind, "lyrics_result") == 0) {
        IpcMetaEvent ev = {0};
        ev.kind = IPC_META_LYRICS;
        yyjson_val *x;
        if ((x = yyjson_obj_get(root, "track_id")) && yyjson_is_str(x)) {
            str_copy(ev.id, sizeof(ev.id), yyjson_get_str(x));
            str_copy(ev.lyrics.track_id, sizeof(ev.lyrics.track_id), yyjson_get_str(x));
        }
        if ((x = yyjson_obj_get(root, "source")) && yyjson_is_str(x))
            str_copy(ev.lyrics.source, sizeof(ev.lyrics.source), yyjson_get_str(x));
        if ((x = yyjson_obj_get(root, "ok")) && yyjson_is_bool(x))
            ev.ok = yyjson_get_bool(x);
        if ((x = yyjson_obj_get(root, "synced")) && yyjson_is_bool(x))
            ev.lyrics.synced = yyjson_get_bool(x);
        yyjson_val *ls = yyjson_obj_get(root, "lines");
        if (ls && yyjson_is_arr(ls)) {
            size_t i, m; yyjson_val *it;
            yyjson_arr_foreach(ls, i, m, it) {
                yyjson_val *msv = yyjson_obj_get(it, "start_ms");
                yyjson_val *wv = yyjson_obj_get(it, "words");
                uint32_t ms = (msv && yyjson_is_int(msv)) ? (uint32_t)yyjson_get_uint(msv) : 0;
                const char *w = (wv && yyjson_is_str(wv)) ? yyjson_get_str(wv) : "";
                lyric_doc_push(&ev.lyrics, ms, w);
            }
        }
        push_meta(ipc, &ev);
        yyjson_doc_free(doc);
        return true;
    }

    if (strcmp(kind, "error") == 0) {
        IpcMetaEvent ev = {0};
        ev.kind = IPC_META_ERROR;
        yyjson_val *x = yyjson_obj_get(root, "error");
        if (x && yyjson_is_str(x)) str_copy(ev.error, sizeof(ev.error), yyjson_get_str(x));
        push_meta(ipc, &ev);
        yyjson_doc_free(doc);
        return true;
    }

    if (strcmp(kind, "state") != 0) {
        yyjson_doc_free(doc);
        return false;
    }

    st->daemon_connected = true;
    yyjson_val *v;
    if ((v = yyjson_obj_get(root, "connected")) && yyjson_is_bool(v))
        st->spotify_connected = yyjson_get_bool(v);
    if ((v = yyjson_obj_get(root, "mode")) && yyjson_is_str(v)) {
        const char *m = yyjson_get_str(v);
        if (strcmp(m, "playing") == 0) st->mode = PMODE_PLAYING;
        else if (strcmp(m, "paused") == 0) st->mode = PMODE_PAUSED;
        else if (strcmp(m, "loading") == 0) st->mode = PMODE_LOADING;
        else st->mode = PMODE_STOPPED;
    }
    if ((v = yyjson_obj_get(root, "track")) && yyjson_is_obj(v)) {
        parse_track_ipc(v, &st->current);
        st->has_track = st->current.uri[0] != '\0';
    } else {
        st->has_track = false;
        memset(&st->current, 0, sizeof(st->current));
    }
    if ((v = yyjson_obj_get(root, "context_uri")) && yyjson_is_str(v))
        str_copy(st->context_uri, sizeof(st->context_uri), yyjson_get_str(v));
    if ((v = yyjson_obj_get(root, "position_ms")) && yyjson_is_int(v))
        st->position_ms = (uint32_t)yyjson_get_uint(v);
    st->timestamp_ms = mono_ms();
    if ((v = yyjson_obj_get(root, "volume")) && yyjson_is_int(v))
        st->volume = (uint8_t)yyjson_get_uint(v);
    if ((v = yyjson_obj_get(root, "shuffle")) && yyjson_is_bool(v))
        st->shuffle = yyjson_get_bool(v);
    if ((v = yyjson_obj_get(root, "repeat")) && yyjson_is_str(v)) {
        const char *r = yyjson_get_str(v);
        if (strcmp(r, "track") == 0) st->repeat = REP_TRACK;
        else if (strcmp(r, "context") == 0) st->repeat = REP_CONTEXT;
        else st->repeat = REP_OFF;
    }
    if ((v = yyjson_obj_get(root, "can_next")) && yyjson_is_bool(v)) st->can_next = yyjson_get_bool(v);
    if ((v = yyjson_obj_get(root, "can_prev")) && yyjson_is_bool(v)) st->can_prev = yyjson_get_bool(v);
    if ((v = yyjson_obj_get(root, "user_queue_len")) && yyjson_is_int(v))
        st->user_queue_len = (int)yyjson_get_sint(v);
    if ((v = yyjson_obj_get(root, "cache_used_mb")) && yyjson_is_int(v))
        st->cache_used_mb = (uint32_t)yyjson_get_uint(v);
    if ((v = yyjson_obj_get(root, "settings")) && yyjson_is_obj(v)) {
        yyjson_val *s;
        if ((s = yyjson_obj_get(v, "bitrate")) && yyjson_is_int(s)) st->settings.bitrate = (uint16_t)yyjson_get_uint(s);
        if ((s = yyjson_obj_get(v, "normalisation")) && yyjson_is_bool(s)) st->settings.normalisation = yyjson_get_bool(s);
        if ((s = yyjson_obj_get(v, "cache_size_mb")) && yyjson_is_int(s)) st->settings.cache_size_mb = (uint32_t)yyjson_get_uint(s);
        if ((s = yyjson_obj_get(v, "autoplay")) && yyjson_is_bool(s)) st->settings.autoplay = yyjson_get_bool(s);
        if ((s = yyjson_obj_get(v, "idle_exit_secs")) && yyjson_is_int(s)) st->settings.idle_exit_secs = yyjson_get_uint(s);
    }
    if ((v = yyjson_obj_get(root, "error")) && yyjson_is_str(v))
        str_copy(st->error, sizeof(st->error), yyjson_get_str(v));
    else
        st->error[0] = '\0';

    yyjson_val *un = yyjson_obj_get(root, "up_next");
    if (un && yyjson_is_arr(un)) {
        free(st->up_next);
        st->up_next = NULL;
        st->up_next_count = 0;
        size_t n = yyjson_arr_size(un);
        if (n > 0) {
            st->up_next = calloc(n, sizeof(QueueItem));
            if (st->up_next) {
                size_t i, m;
                yyjson_val *item;
                yyjson_arr_foreach(un, i, m, item) {
                    parse_track_ipc(yyjson_obj_get(item, "track"), &st->up_next[st->up_next_count].track);
                    yyjson_val *fu = yyjson_obj_get(item, "from_user");
                    st->up_next[st->up_next_count].from_user = (fu && yyjson_is_bool(fu) && yyjson_get_bool(fu));
                    st->up_next_count++;
                }
            }
        }
    }

    yyjson_doc_free(doc);
    return true;
}

bool ipc_read(DaemonIpc *ipc, PlayerState *st) {
    if (!ipc || ipc->fd < 0) return false;
    bool changed = false;
    for (;;) {
        if (ipc->rx_len + 8192 > ipc->rx_cap) {
            size_t ncap = ipc->rx_cap * 2;
            if (ncap > 4 * 1024 * 1024) break;
            char *p = realloc(ipc->rx_buf, ncap);
            if (!p) break;
            ipc->rx_buf = p;
            ipc->rx_cap = ncap;
        }
        ssize_t n = read(ipc->fd, ipc->rx_buf + ipc->rx_len, ipc->rx_cap - ipc->rx_len - 1);
        if (n > 0) {
            ipc->rx_len += (size_t)n;
            ipc->rx_buf[ipc->rx_len] = '\0';
        } else if (n == 0) {
            close(ipc->fd);
            ipc->fd = -1;
            ipc->spawned_once = false;
            ipc->rx_len = 0;
            st->daemon_connected = false;
            st->mode = PMODE_STOPPED;
            return true;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            close(ipc->fd);
            ipc->fd = -1;
            ipc->spawned_once = false;
            ipc->rx_len = 0;
            st->daemon_connected = false;
            return true;
        }
    }

    char *start = ipc->rx_buf;
    char *nl;
    while ((nl = memchr(start, '\n', (ipc->rx_buf + ipc->rx_len) - start)) != NULL) {
        size_t llen = (size_t)(nl - start);
        if (llen > 0 && apply_line(ipc, start, llen, st)) changed = true;
        start = nl + 1;
    }
    size_t rem = (size_t)((ipc->rx_buf + ipc->rx_len) - start);
    if (rem > 0 && start != ipc->rx_buf) memmove(ipc->rx_buf, start, rem);
    ipc->rx_len = rem;
    return changed;
}

bool ipc_poll_meta(DaemonIpc *ipc, IpcMetaEvent *out) {
    if (!ipc || !out || !ipc->meta_head) return false;
    MetaNode *n = ipc->meta_head;
    ipc->meta_head = n->next;
    if (!ipc->meta_head) ipc->meta_tail = NULL;
    *out = n->ev;
    free(n);
    return true;
}

void ipc_meta_free(IpcMetaEvent *ev) {
    if (!ev) return;
    track_list_free(&ev->tracks);
    album_list_free(&ev->albums);
    lyric_doc_free(&ev->lyrics);
}

uint32_t player_state_live_pos_ms(const PlayerState *st) {
    if (!st || !st->has_track) return 0;
    if (st->mode != PMODE_PLAYING) return st->position_ms;
    uint64_t now = mono_ms();
    uint64_t dt = (now > st->timestamp_ms) ? (now - st->timestamp_ms) : 0;
    uint64_t pos = st->position_ms + dt;
    if (st->current.duration_ms > 0 && pos > st->current.duration_ms)
        pos = st->current.duration_ms;
    return (uint32_t)pos;
}

void player_state_free(PlayerState *st) {
    if (!st) return;
    free(st->up_next);
    st->up_next = NULL;
    st->up_next_count = 0;
}

void ipc_set_token(DaemonIpc *ipc, const char *access_token) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *r = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, r);
    yyjson_mut_obj_add_str(doc, r, "cmd", "set_token");
    yyjson_mut_obj_add_str(doc, r, "access_token", access_token);
    char *s = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    send_json_line(ipc, s);
    free(s);
}

static void send_play_context_internal(DaemonIpc *ipc, const char *context_uri,
                                       const TrackList *tracks, size_t start_idx, bool random_start) {
    if (!tracks || tracks->count == 0) return;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *r = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, r);
    yyjson_mut_obj_add_str(doc, r, "cmd", "play_context");
    yyjson_mut_obj_add_str(doc, r, "context_uri", context_uri ? context_uri : "");
    yyjson_mut_obj_add_uint(doc, r, "start_index", start_idx);
    if (random_start) yyjson_mut_obj_add_bool(doc, r, "random_start", true);
    yyjson_mut_val *arr = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, r, "tracks", arr);
    for (size_t i = 0; i < tracks->count; i++) {
        yyjson_mut_val *to = yyjson_mut_obj(doc);
        add_track_mut(doc, to, &tracks->items[i]);
        yyjson_mut_arr_append(arr, to);
    }
    char *s = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    send_json_line(ipc, s);
    free(s);
}

void ipc_play_context(DaemonIpc *ipc, const char *context_uri, const TrackList *tracks, size_t start_idx) {
    send_play_context_internal(ipc, context_uri, tracks, start_idx, false);
}

void ipc_play_context_shuffled(DaemonIpc *ipc, const char *context_uri, const TrackList *tracks) {
    send_play_context_internal(ipc, context_uri, tracks, 0, true);
}

void ipc_play_track(DaemonIpc *ipc, const Track *track) {
    if (!track) return;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *r = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, r);
    yyjson_mut_obj_add_str(doc, r, "cmd", "play_track");
    yyjson_mut_val *to = yyjson_mut_obj(doc);
    add_track_mut(doc, to, track);
    yyjson_mut_obj_add_val(doc, r, "track", to);
    char *s = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    send_json_line(ipc, s);
    free(s);
}

void ipc_cmd_simple(DaemonIpc *ipc, const char *cmd) {
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"cmd\":\"%s\"}", cmd);
    send_json_line(ipc, buf);
}

void ipc_seek(DaemonIpc *ipc, uint32_t pos_ms) {
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"cmd\":\"seek\",\"position_ms\":%u}", pos_ms);
    send_json_line(ipc, buf);
}

void ipc_set_volume(DaemonIpc *ipc, uint8_t vol_pct) {
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"cmd\":\"set_volume\",\"volume\":%u}", (unsigned)vol_pct);
    send_json_line(ipc, buf);
}

void ipc_set_shuffle(DaemonIpc *ipc, bool enabled) {
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"cmd\":\"set_shuffle\",\"enabled\":%s}", enabled ? "true" : "false");
    send_json_line(ipc, buf);
}

void ipc_set_repeat(DaemonIpc *ipc, RepeatKind mode) {
    const char *ms = (mode == REP_TRACK) ? "track" : (mode == REP_CONTEXT) ? "context" : "off";
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"cmd\":\"set_repeat\",\"mode\":\"%s\"}", ms);
    send_json_line(ipc, buf);
}

void ipc_queue_track(DaemonIpc *ipc, const Track *track, bool play_next) {
    if (!track) return;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *r = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, r);
    yyjson_mut_obj_add_str(doc, r, "cmd", play_next ? "queue_next" : "queue_add");
    yyjson_mut_val *to = yyjson_mut_obj(doc);
    add_track_mut(doc, to, track);
    yyjson_mut_obj_add_val(doc, r, "track", to);
    char *s = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    send_json_line(ipc, s);
    free(s);
}

void ipc_queue_index(DaemonIpc *ipc, const char *cmd, size_t index) {
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"cmd\":\"%s\",\"index\":%zu}", cmd, index);
    send_json_line(ipc, buf);
}

void ipc_get_artist_profile(DaemonIpc *ipc, const char *artist_id) {
    if (!artist_id || !*artist_id) return;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *r = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, r);
    yyjson_mut_obj_add_str(doc, r, "cmd", "get_artist_profile");
    yyjson_mut_obj_add_str(doc, r, "artist_id", artist_id);
    char *s = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    send_json_line(ipc, s);
    free(s);
}

void ipc_get_song_radio(DaemonIpc *ipc, const char *seed_uri, const char *seed_title) {
    if (!seed_uri || !*seed_uri) return;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *r = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, r);
    yyjson_mut_obj_add_str(doc, r, "cmd", "get_song_radio");
    yyjson_mut_obj_add_str(doc, r, "seed_uri", seed_uri);
    yyjson_mut_obj_add_str(doc, r, "seed_title", seed_title ? seed_title : "");
    char *s = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    send_json_line(ipc, s);
    free(s);
}

void ipc_get_lyrics(DaemonIpc *ipc, const char *track_id) {
    if (!track_id || !*track_id) return;
    char buf[128];
    snprintf(buf, sizeof(buf), "{\"cmd\":\"get_lyrics\",\"track_id\":\"%s\"}", track_id);
    send_json_line(ipc, buf);
}

void ipc_update_settings(DaemonIpc *ipc, const DaemonSettings *s) {
    if (!s) return;
    char buf[256];
    snprintf(buf, sizeof(buf),
             "{\"cmd\":\"update_settings\",\"bitrate\":%u,\"normalisation\":%s,"
             "\"cache_size_mb\":%u,\"autoplay\":%s,\"idle_exit_secs\":%llu}",
             (unsigned)s->bitrate, s->normalisation ? "true" : "false",
             (unsigned)s->cache_size_mb, s->autoplay ? "true" : "false",
             (unsigned long long)s->idle_exit_secs);
    send_json_line(ipc, buf);
}

void ipc_get_cache_usage(DaemonIpc *ipc) {
    ipc_cmd_simple(ipc, "get_cache_usage");
}

void ipc_clear_cache(DaemonIpc *ipc) {
    ipc_cmd_simple(ipc, "clear_cache");
}
