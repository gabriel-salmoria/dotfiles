#define _GNU_SOURCE
#include "api.h"
#include <ctype.h>
#include <curl/curl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

typedef enum {
    REQ_SYNC_LIBRARY = 1,
    REQ_FETCH_PLAYLIST,
    REQ_FETCH_ALBUM,
    REQ_FETCH_ALBUM_PLAY,
    REQ_FETCH_ARTIST,
    REQ_SEARCH,
    REQ_TOGGLE_LIKE,
    REQ_TOGGLE_ALBUM,
    REQ_TOGGLE_FOLLOW_ARTIST,
    REQ_TOGGLE_FOLLOW_PL,
    REQ_ADD_TO_PL,
    REQ_REM_FROM_PL,
    REQ_CREATE_PL,
    REQ_RENAME_PL,
    REQ_FETCH_LYRICS,
    REQ_LOGIN,
    REQ_QUIT,
} ReqKind;

typedef struct ApiReq {
    ReqKind kind;
    char id[64];
    char aux[192];
    bool flag;
    int offset;
    Track track;
    Album album;
    Artist artist;
    Playlist playlist;
    struct ApiReq *next;
} ApiReq;

typedef struct ApiEvNode {
    ApiEvent ev;
    struct ApiEvNode *next;
} ApiEvNode;

struct ApiClient {
    Auth *auth;
    SpotDb *db;
    int efd;
    pthread_t thr;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    ApiReq *req_head, *req_tail;
    ApiEvNode *ev_head, *ev_tail;
    int pending_reqs;
    bool busy;
    bool stop;
    char user_id[64];
};

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    int retry_after;
} HttpBuf;

static size_t http_write_cb(void *ptr, size_t size, size_t nmemb, void *ud) {
    size_t n = size * nmemb;
    HttpBuf *hb = ud;
    if (hb->len + n + 1 > hb->cap) {
        size_t ncap = hb->cap ? hb->cap * 2 : 8192;
        while (ncap < hb->len + n + 1) ncap *= 2;
        char *p = realloc(hb->data, ncap);
        if (!p) return 0;
        hb->data = p;
        hb->cap = ncap;
    }
    memcpy(hb->data + hb->len, ptr, n);
    hb->len += n;
    hb->data[hb->len] = '\0';
    return n;
}

static size_t http_header_cb(char *buf, size_t size, size_t nitems, void *ud) {
    size_t n = size * nitems;
    HttpBuf *hb = ud;
    if (n > 12 && strncasecmp(buf, "Retry-After:", 12) == 0) {
        hb->retry_after = atoi(buf + 12);
    }
    return n;
}

static void push_event(ApiClient *api, ApiEvent *ev) {
    ApiEvNode *node = calloc(1, sizeof(ApiEvNode));
    if (!node) { api_event_free(ev); return; }
    node->ev = *ev;
    memset(ev, 0, sizeof(*ev));

    pthread_mutex_lock(&api->mu);
    if (api->ev_tail) api->ev_tail->next = node;
    else api->ev_head = node;
    api->ev_tail = node;
    pthread_mutex_unlock(&api->mu);

    uint64_t one = 1;
    ssize_t _w = write(api->efd, &one, sizeof(one));
    (void)_w;
}

static void push_error(ApiClient *api, const char *msg) {
    ApiEvent ev = {0};
    ev.kind = API_EV_ERROR;
    str_copy(ev.message, sizeof(ev.message), msg);
    push_event(api, &ev);
}

static long spotify_http(ApiClient *api, CURL *c, const char *method, const char *url,
                         const char *body, HttpBuf *out, char *err, size_t err_sz) {
    memset(out, 0, sizeof(*out));
    char token[512];
    if (!auth_get_token(api->auth, token, sizeof(token), err, err_sz)) {
        return -1;
    }

    for (int attempt = 0; attempt < 2; attempt++) {
        free(out->data);
        memset(out, 0, sizeof(*out));

        curl_easy_reset(c);
        curl_easy_setopt(c, CURLOPT_URL, url);
        curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, http_write_cb);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
        curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, http_header_cb);
        curl_easy_setopt(c, CURLOPT_HEADERDATA, out);
        curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
        curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");

        struct curl_slist *hdrs = NULL;
        char auth_hdr[600];
        snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", token);
        hdrs = curl_slist_append(hdrs, auth_hdr);
        if (body) {
            hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
            curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
        } else if (strcmp(method, "PUT") == 0 || strcmp(method, "POST") == 0) {
            hdrs = curl_slist_append(hdrs, "Content-Length: 0");
        }
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);

        CURLcode rc = curl_easy_perform(c);
        long code = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        curl_slist_free_all(hdrs);

        if (rc != CURLE_OK) {
            snprintf(err, err_sz, "Network error: %s", curl_easy_strerror(rc));
            return -1;
        }
        if (code == 401 && attempt == 0) {
            if (!auth_force_refresh(api->auth, token, sizeof(token), err, err_sz))
                return 401;
            continue;
        }
        if (code == 429) {
            if (out->data && strstr(out->data, "QUOTA_EXCEEDED")) {
                str_copy(err, err_sz, "Spotify API quota exceeded — using cached library");
                return 429;
            }
            if (attempt == 0 && out->retry_after > 0 && out->retry_after <= 5) {
                sleep((unsigned)out->retry_after);
                continue;
            }
            snprintf(err, err_sz, "Rate limited by Spotify (retry in %ds)",
                     out->retry_after > 0 ? out->retry_after : 10);
            return 429;
        }
        return code;
    }
    return -1;
}

static yyjson_doc *spotify_get_json(ApiClient *api, CURL *c, const char *url,
                                    long *code_out, char *err, size_t err_sz) {
    HttpBuf hb;
    long code = spotify_http(api, c, "GET", url, NULL, &hb, err, err_sz);
    if (code_out) *code_out = code;
    if (code < 200 || code >= 300 || !hb.data) {
        if (code >= 400 && !err[0]) snprintf(err, err_sz, "Spotify HTTP %ld", code);
        free(hb.data);
        return NULL;
    }
    yyjson_doc *doc = yyjson_read(hb.data, hb.len, 0);
    free(hb.data);
    if (!doc && !err[0]) str_copy(err, err_sz, "Failed to parse Spotify JSON");
    return doc;
}

static const char *jstr(yyjson_val *obj, const char *k) {
    yyjson_val *v = yyjson_obj_get(obj, k);
    return (v && yyjson_is_str(v)) ? yyjson_get_str(v) : "";
}

static int jint(yyjson_val *obj, const char *k) {
    yyjson_val *v = yyjson_obj_get(obj, k);
    return (v && yyjson_is_int(v)) ? (int)yyjson_get_sint(v) : 0;
}

/* Picks ~300px cover image (index 1 when 3 sizes exist, else first). */
static void pick_image_url(yyjson_val *images, char *out, size_t cap) {
    out[0] = '\0';
    if (!images || !yyjson_is_arr(images)) return;
    size_t n = yyjson_arr_size(images);
    if (n == 0) return;
    yyjson_val *best = NULL;
    int best_diff = 100000;
    size_t idx, max;
    yyjson_val *img;
    yyjson_arr_foreach(images, idx, max, img) {
        const char *u = jstr(img, "url");
        if (!*u) continue;
        int w = jint(img, "width");
        int diff = w > 0 ? abs(w - 300) : 500;
        if (!best || diff < best_diff) {
            best = img;
            best_diff = diff;
        }
    }
    if (best) str_copy(out, cap, jstr(best, "url"));
}

static void parse_artists(yyjson_val *artists, char *names_out, size_t ncap,
                          char *first_id, size_t idcap,
                          char *parts_out, size_t pcap,
                          char *ids_out, size_t icap) {
    names_out[0] = '\0';
    first_id[0] = '\0';
    if (parts_out && pcap) parts_out[0] = '\0';
    if (ids_out && icap) ids_out[0] = '\0';
    if (!artists || !yyjson_is_arr(artists)) return;
    size_t idx, max;
    yyjson_val *a;
    size_t pos = 0, ppos = 0, ipos = 0;
    yyjson_arr_foreach(artists, idx, max, a) {
        const char *nm = jstr(a, "name");
        const char *id = jstr(a, "id");
        if (idx == 0 && *id) str_copy(first_id, idcap, id);
        if (!*nm) continue;
        if (pos > 0 && pos + 2 < ncap) {
            names_out[pos++] = ',';
            names_out[pos++] = ' ';
        }
        size_t l = strlen(nm);
        if (pos + l >= ncap) l = ncap - pos - 1;
        memcpy(names_out + pos, nm, l);
        pos += l;
        names_out[pos] = '\0';

        if (parts_out && pcap > 1) {
            if (ppos > 0 && ppos + 1 < pcap) parts_out[ppos++] = '|';
            size_t pl = strlen(nm);
            if (ppos + pl >= pcap) pl = pcap - ppos - 1;
            for (size_t k = 0; k < pl; k++) {
                parts_out[ppos++] = (nm[k] == '|') ? '/' : nm[k];
            }
            parts_out[ppos] = '\0';
        }
        if (ids_out && icap > 1) {
            if (ipos > 0 && ipos + 1 < icap) ids_out[ipos++] = '|';
            size_t il = strlen(id);
            if (ipos + il >= icap) il = icap - ipos - 1;
            memcpy(ids_out + ipos, id, il);
            ipos += il;
            ids_out[ipos] = '\0';
        }
    }
}

static bool parse_track(yyjson_val *v, const Album *fallback_album, Track *t) {
    if (!v || !yyjson_is_obj(v)) return false;
    const char *id = jstr(v, "id");
    const char *uri = jstr(v, "uri");
    const char *type = jstr(v, "type");
    if (!*id || !*uri) return false;
    if (*type && strcmp(type, "track") != 0) return false;
    if (strncmp(uri, "spotify:local:", 14) == 0) return false;

    memset(t, 0, sizeof(*t));
    str_copy(t->id, sizeof(t->id), id);
    str_copy(t->uri, sizeof(t->uri), uri);
    str_copy(t->title, sizeof(t->title), jstr(v, "name"));
    parse_artists(yyjson_obj_get(v, "artists"), t->artist, sizeof(t->artist),
                  t->artist_id, sizeof(t->artist_id),
                  t->artist_parts, sizeof(t->artist_parts),
                  t->artist_ids, sizeof(t->artist_ids));
    t->duration_ms = (uint32_t)jint(v, "duration_ms");
    t->track_number = jint(v, "track_number");

    yyjson_val *alb = yyjson_obj_get(v, "album");
    if (alb && yyjson_is_obj(alb)) {
        str_copy(t->album, sizeof(t->album), jstr(alb, "name"));
        str_copy(t->album_id, sizeof(t->album_id), jstr(alb, "id"));
        pick_image_url(yyjson_obj_get(alb, "images"), t->cover_url, sizeof(t->cover_url));
    } else if (fallback_album) {
        str_copy(t->album, sizeof(t->album), fallback_album->name);
        str_copy(t->album_id, sizeof(t->album_id), fallback_album->id);
        str_copy(t->cover_url, sizeof(t->cover_url), fallback_album->cover_url);
    }
    return true;
}

static bool parse_album(yyjson_val *v, Album *a) {
    if (!v || !yyjson_is_obj(v)) return false;
    const char *id = jstr(v, "id");
    if (!*id) return false;
    memset(a, 0, sizeof(*a));
    str_copy(a->id, sizeof(a->id), id);
    str_copy(a->name, sizeof(a->name), jstr(v, "name"));
    parse_artists(yyjson_obj_get(v, "artists"), a->artist, sizeof(a->artist),
                  a->artist_id, sizeof(a->artist_id),
                  a->artist_parts, sizeof(a->artist_parts),
                  a->artist_ids, sizeof(a->artist_ids));
    pick_image_url(yyjson_obj_get(v, "images"), a->cover_url, sizeof(a->cover_url));
    str_copy(a->release_date, sizeof(a->release_date), jstr(v, "release_date"));
    a->total_tracks = jint(v, "total_tracks");
    return true;
}

static bool parse_artist(yyjson_val *v, Artist *a) {
    if (!v || !yyjson_is_obj(v)) return false;
    const char *id = jstr(v, "id");
    if (!*id) return false;
    memset(a, 0, sizeof(*a));
    str_copy(a->id, sizeof(a->id), id);
    str_copy(a->name, sizeof(a->name), jstr(v, "name"));
    pick_image_url(yyjson_obj_get(v, "images"), a->cover_url, sizeof(a->cover_url));
    return true;
}

static bool parse_playlist(yyjson_val *v, const char *my_uid, Playlist *p) {
    if (!v || !yyjson_is_obj(v)) return false;
    const char *id = jstr(v, "id");
    if (!*id) return false;
    memset(p, 0, sizeof(*p));
    str_copy(p->id, sizeof(p->id), id);
    str_copy(p->name, sizeof(p->name), jstr(v, "name"));
    str_copy(p->snapshot_id, sizeof(p->snapshot_id), jstr(v, "snapshot_id"));
    pick_image_url(yyjson_obj_get(v, "images"), p->cover_url, sizeof(p->cover_url));

    yyjson_val *owner = yyjson_obj_get(v, "owner");
    if (owner && yyjson_is_obj(owner)) {
        str_copy(p->owner_id, sizeof(p->owner_id), jstr(owner, "id"));
        const char *dn = jstr(owner, "display_name");
        str_copy(p->owner, sizeof(p->owner), *dn ? dn : p->owner_id);
        p->owned = (my_uid && *my_uid && strcmp(p->owner_id, my_uid) == 0);
    }
    /* Dec 2026 API uses "items", older responses use "tracks" */
    yyjson_val *cnt_obj = yyjson_obj_get(v, "items");
    if (!cnt_obj || !yyjson_is_obj(cnt_obj)) cnt_obj = yyjson_obj_get(v, "tracks");
    if (cnt_obj && yyjson_is_obj(cnt_obj)) p->total_tracks = jint(cnt_obj, "total");
    return true;
}

static void handle_sync_library(ApiClient *api, CURL *c, bool force_full) {
    char err[256] = {0};
    long code = 0;

    if (!force_full) {
        char last_s[32] = {0};
        if (db_get_meta(api->db, "last_sync_at", last_s, sizeof(last_s)) && last_s[0]) {
            int64_t last_t = strtoll(last_s, NULL, 10);
            int64_t now_t = (int64_t)time(NULL);
            if (now_t >= last_t && (now_t - last_t) < 300) {
                TrackList probe = {0};
                db_load_liked(api->db, &probe);
                size_t cnt = probe.count;
                track_list_free(&probe);
                if (cnt > 0) return;
            }
        }
    }

    /* 1. Current user profile */
    yyjson_doc *me = spotify_get_json(api, c, "https://api.spotify.com/v1/me", &code, err, sizeof(err));
    if (!me) {
        push_error(api, err[0] ? err : "Failed to connect to Spotify");
        return;
    }
    yyjson_val *mroot = yyjson_doc_get_root(me);
    str_copy(api->user_id, sizeof(api->user_id), jstr(mroot, "id"));
    if (api->user_id[0]) db_set_meta(api->db, "user_id", api->user_id);
    const char *dn = jstr(mroot, "display_name");
    if (*dn) db_set_meta(api->db, "display_name", dn);
    yyjson_doc_free(me);

    /* 2. Playlists (paginated) */
    PlaylistList pls = {0};
    char url[512] = "https://api.spotify.com/v1/me/playlists?limit=50";
    while (url[0] && pls.count < 500) {
        err[0] = '\0';
        yyjson_doc *d = spotify_get_json(api, c, url, &code, err, sizeof(err));
        if (!d) break;
        yyjson_val *r = yyjson_doc_get_root(d);
        yyjson_val *items = yyjson_obj_get(r, "items");
        size_t i, m;
        yyjson_val *it;
        if (items && yyjson_is_arr(items)) {
            yyjson_arr_foreach(items, i, m, it) {
                Playlist p;
                if (parse_playlist(it, api->user_id, &p)) playlist_list_push(&pls, &p);
            }
        }
        const char *next = jstr(r, "next");
        str_copy(url, sizeof(url), next);
        yyjson_doc_free(d);
    }
    if (pls.count > 0 || code == 200) db_replace_playlists(api->db, &pls);
    playlist_list_free(&pls);

    /* 3. Liked Songs (smart incremental check on page 1 to avoid rate limits!) */
    TrackList cached_liked = {0};
    db_load_liked(api->db, &cached_liked);

    TrackList liked = {0};
    bool liked_unchanged = false;
    str_copy(url, sizeof(url), "https://api.spotify.com/v1/me/tracks?limit=50");
    bool first_page = true;
    while (url[0] && liked.count < 2000) {
        err[0] = '\0';
        yyjson_doc *d = spotify_get_json(api, c, url, &code, err, sizeof(err));
        if (!d) break;
        yyjson_val *r = yyjson_doc_get_root(d);
        int total = jint(r, "total");
        yyjson_val *items = yyjson_obj_get(r, "items");
        size_t i, m;
        yyjson_val *it;
        if (items && yyjson_is_arr(items)) {
            yyjson_arr_foreach(items, i, m, it) {
                yyjson_val *tv = yyjson_obj_get(it, "track");
                if (!tv) tv = yyjson_obj_get(it, "item");
                Track t;
                if (parse_track(tv, NULL, &t)) {
                    t.liked = true;
                    track_list_push(&liked, &t);
                }
            }
        }
        if (first_page && !force_full && cached_liked.count > 0 &&
            cached_liked.items[0].artist_parts[0] != '\0' &&
            (int)cached_liked.count == total && liked.count > 0 &&
            strcmp(liked.items[0].id, cached_liked.items[0].id) == 0) {
            liked_unchanged = true;
            yyjson_doc_free(d);
            break;
        }
        first_page = false;
        str_copy(url, sizeof(url), jstr(r, "next"));
        yyjson_doc_free(d);
    }
    if (!liked_unchanged && (liked.count > 0 || code == 200)) {
        db_replace_liked(api->db, &liked);
    }
    track_list_free(&cached_liked);
    track_list_free(&liked);

    /* 4. Saved Albums */
    AlbumList albs = {0};
    str_copy(url, sizeof(url), "https://api.spotify.com/v1/me/albums?limit=50");
    while (url[0] && albs.count < 500) {
        err[0] = '\0';
        yyjson_doc *d = spotify_get_json(api, c, url, &code, err, sizeof(err));
        if (!d) break;
        yyjson_val *r = yyjson_doc_get_root(d);
        yyjson_val *items = yyjson_obj_get(r, "items");
        size_t i, m;
        yyjson_val *it;
        if (items && yyjson_is_arr(items)) {
            yyjson_arr_foreach(items, i, m, it) {
                Album a;
                if (parse_album(yyjson_obj_get(it, "album"), &a)) {
                    a.saved = true;
                    album_list_push(&albs, &a);
                }
            }
        }
        str_copy(url, sizeof(url), jstr(r, "next"));
        yyjson_doc_free(d);
    }
    if (albs.count > 0 || code == 200) db_replace_albums(api->db, &albs);
    album_list_free(&albs);

    /* 5. Followed Artists */
    ArtistList arts = {0};
    str_copy(url, sizeof(url), "https://api.spotify.com/v1/me/following?type=artist&limit=50");
    while (url[0] && arts.count < 500) {
        err[0] = '\0';
        yyjson_doc *d = spotify_get_json(api, c, url, &code, err, sizeof(err));
        if (!d) break;
        yyjson_val *r = yyjson_doc_get_root(d);
        yyjson_val *ao = yyjson_obj_get(r, "artists");
        if (ao && yyjson_is_obj(ao)) {
            yyjson_val *items = yyjson_obj_get(ao, "items");
            size_t i, m;
            yyjson_val *it;
            if (items && yyjson_is_arr(items)) {
                yyjson_arr_foreach(items, i, m, it) {
                    Artist a;
                    if (parse_artist(it, &a)) {
                        a.followed = true;
                        artist_list_push(&arts, &a);
                    }
                }
            }
            str_copy(url, sizeof(url), jstr(ao, "next"));
        } else {
            url[0] = '\0';
        }
        yyjson_doc_free(d);
    }
    if (arts.count > 0 || code == 200) db_replace_artists(api->db, &arts);
    artist_list_free(&arts);

    /* 6. Recently Played */
    TrackList rec = {0};
    yyjson_doc *rd = spotify_get_json(api, c,
        "https://api.spotify.com/v1/me/player/recently-played?limit=50", &code, err, sizeof(err));
    if (rd) {
        yyjson_val *r = yyjson_doc_get_root(rd);
        yyjson_val *items = yyjson_obj_get(r, "items");
        size_t i, m;
        yyjson_val *it;
        if (items && yyjson_is_arr(items)) {
            yyjson_arr_foreach(items, i, m, it) {
                Track t;
                if (parse_track(yyjson_obj_get(it, "track"), NULL, &t)) {
                    track_list_push(&rec, &t);
                }
            }
        }
        yyjson_doc_free(rd);
        db_replace_recent(api->db, &rec);
    }
    track_list_free(&rec);

    char now_s[32];
    snprintf(now_s, sizeof(now_s), "%lld", (long long)time(NULL));
    db_set_meta(api->db, "last_sync_at", now_s);

    ApiEvent ev = {0};
    ev.kind = API_EV_LIBRARY_SYNCED;
    ev.ok = true;
    push_event(api, &ev);
}

static void handle_fetch_playlist(ApiClient *api, CURL *c, const char *pl_id,
                                  const char *snap_id, bool force) {
    bool in_lib = db_is_playlist_saved(api->db, pl_id);
    if (in_lib && !force && !db_playlist_needs_sync(api->db, pl_id, snap_id)) {
        ApiEvent ev = {0};
        ev.kind = API_EV_PLAYLIST_TRACKS;
        ev.ok = true;
        str_copy(ev.id, sizeof(ev.id), pl_id);
        db_load_playlist_tracks(api->db, pl_id, &ev.tracks);
        push_event(api, &ev);
        return;
    }

    char err[256] = {0};
    long code = 0;
    Playlist pl_meta = {0};
    if (!in_lib) {
        char murl[512];
        snprintf(murl, sizeof(murl),
                 "https://api.spotify.com/v1/playlists/%s?fields=id,name,owner,images,snapshot_id,tracks.total",
                 pl_id);
        yyjson_doc *md = spotify_get_json(api, c, murl, &code, err, sizeof(err));
        if (md) {
            parse_playlist(yyjson_doc_get_root(md), api->user_id, &pl_meta);
            yyjson_doc_free(md);
        }
        err[0] = '\0';
    }

    TrackList list = {0};
    char url[512];
    /* Dec 2026 migrated endpoint /items, falls back to /tracks only on 404 */
    snprintf(url, sizeof(url), "https://api.spotify.com/v1/playlists/%s/items?limit=100", pl_id);
    bool tried_legacy = false;

    while (url[0] && list.count < 2000) {
        err[0] = '\0';
        yyjson_doc *d = spotify_get_json(api, c, url, &code, err, sizeof(err));
        if (!d) {
            if (code == 404 && !tried_legacy && list.count == 0) {
                tried_legacy = true;
                snprintf(url, sizeof(url),
                         "https://api.spotify.com/v1/playlists/%s/tracks?limit=100", pl_id);
                continue;
            }
            if (list.count == 0) {
                /* Fall back to cached playlist tracks if offline/403 */
                if (in_lib) db_load_playlist_tracks(api->db, pl_id, &list);
                if (list.count == 0) {
                    push_error(api, err[0] ? err : "Failed to load playlist");
                    return;
                }
            }
            break;
        }
        yyjson_val *r = yyjson_doc_get_root(d);
        yyjson_val *items = yyjson_obj_get(r, "items");
        size_t i, m;
        yyjson_val *it;
        if (items && yyjson_is_arr(items)) {
            yyjson_arr_foreach(items, i, m, it) {
                yyjson_val *tv = yyjson_obj_get(it, "item");
                if (!tv || yyjson_is_null(tv)) tv = yyjson_obj_get(it, "track");
                Track t;
                if (parse_track(tv, NULL, &t)) track_list_push(&list, &t);
            }
        }
        str_copy(url, sizeof(url), jstr(r, "next"));
        yyjson_doc_free(d);
    }

    db_mark_liked_flags(api->db, &list);
    if (in_lib) db_replace_playlist_tracks(api->db, pl_id, snap_id, &list);

    ApiEvent ev = {0};
    ev.kind = API_EV_PLAYLIST_TRACKS;
    ev.ok = true;
    str_copy(ev.id, sizeof(ev.id), pl_id);
    ev.playlist = pl_meta;
    ev.tracks = list;
    push_event(api, &ev);
}

static void handle_fetch_album(ApiClient *api, CURL *c, const char *album_id, bool play_now) {
    char url[512], err[256] = {0};
    long code = 0;
    snprintf(url, sizeof(url), "https://api.spotify.com/v1/albums/%s", album_id);
    yyjson_doc *d = spotify_get_json(api, c, url, &code, err, sizeof(err));
    if (!d) {
        push_error(api, err[0] ? err : "Failed to load album");
        return;
    }
    yyjson_val *r = yyjson_doc_get_root(d);
    ApiEvent ev = {0};
    ev.kind = play_now ? API_EV_ALBUM_PLAY : API_EV_ALBUM_DETAIL;
    ev.ok = true;
    str_copy(ev.id, sizeof(ev.id), album_id);
    parse_album(r, &ev.album);
    ev.album.saved = db_is_album_saved(api->db, album_id);

    yyjson_val *tracks_obj = yyjson_obj_get(r, "tracks");
    char next_url[512] = {0};
    if (tracks_obj && yyjson_is_obj(tracks_obj)) {
        yyjson_val *items = yyjson_obj_get(tracks_obj, "items");
        size_t i, m;
        yyjson_val *it;
        if (items && yyjson_is_arr(items)) {
            yyjson_arr_foreach(items, i, m, it) {
                Track t;
                if (parse_track(it, &ev.album, &t)) track_list_push(&ev.tracks, &t);
            }
        }
        str_copy(next_url, sizeof(next_url), jstr(tracks_obj, "next"));
    }
    yyjson_doc_free(d);

    while (next_url[0] && ev.tracks.count < 500) {
        yyjson_doc *nd = spotify_get_json(api, c, next_url, &code, err, sizeof(err));
        if (!nd) break;
        yyjson_val *nr = yyjson_doc_get_root(nd);
        yyjson_val *items = yyjson_obj_get(nr, "items");
        size_t i, m;
        yyjson_val *it;
        if (items && yyjson_is_arr(items)) {
            yyjson_arr_foreach(items, i, m, it) {
                Track t;
                if (parse_track(it, &ev.album, &t)) track_list_push(&ev.tracks, &t);
            }
        }
        str_copy(next_url, sizeof(next_url), jstr(nr, "next"));
        yyjson_doc_free(nd);
    }

    db_mark_liked_flags(api->db, &ev.tracks);
    push_event(api, &ev);
}

static void handle_fetch_artist(ApiClient *api, CURL *c, const char *artist_id) {
    char url[512], err[256] = {0};
    long code = 0;
    ApiEvent ev = {0};
    ev.kind = API_EV_ARTIST_DETAIL;
    ev.ok = true;
    str_copy(ev.id, sizeof(ev.id), artist_id);

    snprintf(url, sizeof(url), "https://api.spotify.com/v1/artists/%s", artist_id);
    yyjson_doc *d = spotify_get_json(api, c, url, &code, err, sizeof(err));
    if (!d) {
        push_error(api, err[0] ? err : "Failed to load artist");
        return;
    }
    parse_artist(yyjson_doc_get_root(d), &ev.artist);
    yyjson_doc_free(d);

    /* Artist albums (2026 Personal Tier caps limit=10; paginate cleanly up to 30) */
    snprintf(url, sizeof(url),
             "https://api.spotify.com/v1/artists/%s/albums?include_groups=album,single&limit=10",
             artist_id);
    for (int page = 0; page < 3 && url[0]; page++) {
        err[0] = '\0';
        yyjson_doc *ad = spotify_get_json(api, c, url, &code, err, sizeof(err));
        if (!ad) break;
        yyjson_val *ar = yyjson_doc_get_root(ad);
        yyjson_val *items = yyjson_obj_get(ar, "items");
        size_t i, m;
        yyjson_val *it;
        if (items && yyjson_is_arr(items)) {
            yyjson_arr_foreach(items, i, m, it) {
                Album a;
                if (parse_album(it, &a)) {
                    a.saved = db_is_album_saved(api->db, a.id);
                    album_list_push(&ev.albums, &a);
                }
            }
        }
        str_copy(url, sizeof(url), jstr(ar, "next"));
        yyjson_doc_free(ad);
    }

    /* Try top-tracks gracefully (may return 403 on Personal Tier 2026) */
    snprintf(url, sizeof(url), "https://api.spotify.com/v1/artists/%s/top-tracks", artist_id);
    err[0] = '\0';
    yyjson_doc *td = spotify_get_json(api, c, url, &code, err, sizeof(err));
    if (td) {
        yyjson_val *tracks = yyjson_obj_get(yyjson_doc_get_root(td), "tracks");
        size_t i, m;
        yyjson_val *it;
        if (tracks && yyjson_is_arr(tracks)) {
            yyjson_arr_foreach(tracks, i, m, it) {
                Track t;
                if (parse_track(it, NULL, &t)) track_list_push(&ev.tracks, &t);
            }
        }
        yyjson_doc_free(td);
    }
    /* If Personal Tier blocks top-tracks, surface user's cached tracks by this artist */
    if (ev.tracks.count == 0 && ev.artist.name[0]) {
        db_search_local(api->db, ev.artist.name, &ev.tracks, NULL, NULL, NULL);
    } else {
        db_mark_liked_flags(api->db, &ev.tracks);
    }

    push_event(api, &ev);
}

static void handle_search(ApiClient *api, CURL *c, const char *query, int offset) {
    char *esc = curl_easy_escape(c, query, 0);
    if (!esc) return;
    char url[768], err[256] = {0};
    /* Personal Tier 2026 caps search limit to 10 items per type */
    snprintf(url, sizeof(url),
             "https://api.spotify.com/v1/search?q=%s&type=track,album,artist,playlist&limit=10&offset=%d",
             esc, offset);
    curl_free(esc);

    long code = 0;
    yyjson_doc *d = spotify_get_json(api, c, url, &code, err, sizeof(err));
    if (!d) {
        push_error(api, err[0] ? err : "Search failed");
        return;
    }
    yyjson_val *r = yyjson_doc_get_root(d);
    ApiEvent ev = {0};
    ev.kind = API_EV_SEARCH_RESULTS;
    ev.ok = true;
    ev.offset = offset;
    str_copy(ev.title, sizeof(ev.title), query);

    yyjson_val *to = yyjson_obj_get(r, "tracks");
    if (to && yyjson_is_obj(to)) {
        ev.has_more = jstr(to, "next")[0] != '\0';
        yyjson_val *items = yyjson_obj_get(to, "items");
        size_t i, m;
        yyjson_val *it;
        if (items && yyjson_is_arr(items)) {
            yyjson_arr_foreach(items, i, m, it) {
                Track t;
                if (parse_track(it, NULL, &t)) track_list_push(&ev.tracks, &t);
            }
        }
    }
    yyjson_val *ao = yyjson_obj_get(r, "albums");
    if (ao && yyjson_is_obj(ao)) {
        yyjson_val *items = yyjson_obj_get(ao, "items");
        size_t i, m;
        yyjson_val *it;
        if (items && yyjson_is_arr(items)) {
            yyjson_arr_foreach(items, i, m, it) {
                Album a;
                if (parse_album(it, &a)) {
                    a.saved = db_is_album_saved(api->db, a.id);
                    album_list_push(&ev.albums, &a);
                }
            }
        }
    }
    yyjson_val *aro = yyjson_obj_get(r, "artists");
    if (aro && yyjson_is_obj(aro)) {
        yyjson_val *items = yyjson_obj_get(aro, "items");
        size_t i, m;
        yyjson_val *it;
        if (items && yyjson_is_arr(items)) {
            yyjson_arr_foreach(items, i, m, it) {
                Artist a;
                if (parse_artist(it, &a)) artist_list_push(&ev.artists, &a);
            }
        }
    }
    yyjson_val *po = yyjson_obj_get(r, "playlists");
    if (po && yyjson_is_obj(po)) {
        yyjson_val *items = yyjson_obj_get(po, "items");
        size_t i, m;
        yyjson_val *it;
        if (items && yyjson_is_arr(items)) {
            yyjson_arr_foreach(items, i, m, it) {
                Playlist p;
                if (parse_playlist(it, api->user_id, &p)) playlist_list_push(&ev.playlists, &p);
            }
        }
    }
    yyjson_doc_free(d);

    db_mark_liked_flags(api->db, &ev.tracks);
    push_event(api, &ev);
}

static void handle_toggle_like(ApiClient *api, CURL *c, const Track *track, bool save) {
    char url[512], err[256] = {0};
    HttpBuf hb;
    const char *method = save ? "PUT" : "DELETE";
    /* Dec 2026 unified library route */
    char *esc_uri = curl_easy_escape(c, track->uri, 0);
    snprintf(url, sizeof(url), "https://api.spotify.com/v1/me/library?uris=%s",
             esc_uri ? esc_uri : track->uri);
    if (esc_uri) curl_free(esc_uri);

    long code = spotify_http(api, c, method, url, NULL, &hb, err, sizeof(err));
    free(hb.data);
    if (code == 404 || code == 400) {
        snprintf(url, sizeof(url), "https://api.spotify.com/v1/me/tracks?ids=%s", track->id);
        err[0] = '\0';
        code = spotify_http(api, c, method, url, NULL, &hb, err, sizeof(err));
        free(hb.data);
    }

    bool ok = (code >= 200 && code < 300);
    if (ok) db_set_track_liked(api->db, track, save);
    else push_error(api, err[0] ? err : "Failed to update Liked Songs");

    ApiEvent ev = {0};
    ev.kind = API_EV_LIKE_UPDATED;
    ev.ok = ok;
    ev.flag = save;
    str_copy(ev.id, sizeof(ev.id), track->id);
    push_event(api, &ev);
}

static void handle_toggle_album(ApiClient *api, CURL *c, const Album *album, bool save) {
    char url[512], uri[80], err[256] = {0};
    HttpBuf hb;
    const char *method = save ? "PUT" : "DELETE";
    snprintf(uri, sizeof(uri), "spotify:album:%s", album->id);
    char *esc_uri = curl_easy_escape(c, uri, 0);
    snprintf(url, sizeof(url), "https://api.spotify.com/v1/me/library?uris=%s",
             esc_uri ? esc_uri : uri);
    if (esc_uri) curl_free(esc_uri);

    long code = spotify_http(api, c, method, url, NULL, &hb, err, sizeof(err));
    free(hb.data);
    if (code == 404 || code == 400) {
        snprintf(url, sizeof(url), "https://api.spotify.com/v1/me/albums?ids=%s", album->id);
        err[0] = '\0';
        code = spotify_http(api, c, method, url, NULL, &hb, err, sizeof(err));
        free(hb.data);
    }

    bool ok = (code >= 200 && code < 300);
    if (ok) db_set_album_saved(api->db, album, save);
    else push_error(api, err[0] ? err : "Failed to update saved albums");

    ApiEvent ev = {0};
    ev.kind = API_EV_ALBUM_SAVED_UPDATED;
    ev.ok = ok;
    ev.flag = save;
    str_copy(ev.id, sizeof(ev.id), album->id);
    push_event(api, &ev);
}

static void handle_toggle_follow_artist(ApiClient *api, CURL *c, const Artist *artist, bool follow) {
    char url[512], uri[80], err[256] = {0};
    HttpBuf hb;
    const char *method = follow ? "PUT" : "DELETE";
    snprintf(uri, sizeof(uri), "spotify:artist:%s", artist->id);
    char *esc_uri = curl_easy_escape(c, uri, 0);
    snprintf(url, sizeof(url), "https://api.spotify.com/v1/me/library?uris=%s",
             esc_uri ? esc_uri : uri);
    if (esc_uri) curl_free(esc_uri);

    long code = spotify_http(api, c, method, url, NULL, &hb, err, sizeof(err));
    free(hb.data);
    if (code == 404 || code == 400) {
        snprintf(url, sizeof(url), "https://api.spotify.com/v1/me/following?type=artist&ids=%s", artist->id);
        err[0] = '\0';
        code = spotify_http(api, c, method, url, NULL, &hb, err, sizeof(err));
        free(hb.data);
    }

    bool ok = (code >= 200 && code < 300);
    if (ok) db_set_artist_followed(api->db, artist, follow);
    else push_error(api, err[0] ? err : "Failed to update followed artists");

    ApiEvent ev = {0};
    ev.kind = API_EV_ARTIST_FOLLOW_UPDATED;
    ev.ok = ok;
    ev.flag = follow;
    str_copy(ev.id, sizeof(ev.id), artist->id);
    push_event(api, &ev);
}

static void handle_toggle_follow_playlist(ApiClient *api, CURL *c, const Playlist *pl, bool follow) {
    char url[512], uri[80], err[256] = {0};
    HttpBuf hb;
    const char *method = follow ? "PUT" : "DELETE";
    snprintf(uri, sizeof(uri), "spotify:playlist:%s", pl->id);
    char *esc_uri = curl_easy_escape(c, uri, 0);
    snprintf(url, sizeof(url), "https://api.spotify.com/v1/me/library?uris=%s",
             esc_uri ? esc_uri : uri);
    if (esc_uri) curl_free(esc_uri);

    long code = spotify_http(api, c, method, url, NULL, &hb, err, sizeof(err));
    free(hb.data);
    if (code == 404 || code == 400) {
        snprintf(url, sizeof(url), "https://api.spotify.com/v1/playlists/%s/followers", pl->id);
        err[0] = '\0';
        code = spotify_http(api, c, method, url, follow ? "{\"public\":false}" : NULL, &hb, err, sizeof(err));
        free(hb.data);
    }

    bool ok = (code >= 200 && code < 300);
    if (ok) db_set_playlist_saved(api->db, pl, follow);
    else push_error(api, err[0] ? err : "Failed to update playlist library");

    ApiEvent ev = {0};
    ev.kind = API_EV_PLAYLIST_FOLLOW_UPDATED;
    ev.ok = ok;
    ev.flag = follow;
    str_copy(ev.id, sizeof(ev.id), pl->id);
    push_event(api, &ev);
}

static void handle_rename_playlist(ApiClient *api, CURL *c, const char *pl_id, const char *name) {
    char url[512], err[256] = {0};
    HttpBuf hb;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *mroot = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, mroot);
    yyjson_mut_obj_add_str(mdoc, mroot, "name", name);
    char *body = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    if (!body) return;

    snprintf(url, sizeof(url), "https://api.spotify.com/v1/playlists/%s", pl_id);
    long code = spotify_http(api, c, "PUT", url, body, &hb, err, sizeof(err));
    free(body);
    free(hb.data);

    bool ok = (code >= 200 && code < 300);
    if (ok) db_rename_playlist(api->db, pl_id, name);
    else push_error(api, err[0] ? err : "Failed to rename playlist");

    ApiEvent ev = {0};
    ev.kind = API_EV_PLAYLIST_RENAMED;
    ev.ok = ok;
    str_copy(ev.id, sizeof(ev.id), pl_id);
    str_copy(ev.title, sizeof(ev.title), name);
    push_event(api, &ev);
}

static void handle_modify_playlist(ApiClient *api, CURL *c, const char *pl_id,
                                   const char *track_uri, bool add) {
    char url[512], body[256], err[256] = {0};
    HttpBuf hb;
    long code;
    if (add) {
        snprintf(url, sizeof(url), "https://api.spotify.com/v1/playlists/%s/items", pl_id);
        snprintf(body, sizeof(body), "{\"uris\":[\"%s\"]}", track_uri);
        code = spotify_http(api, c, "POST", url, body, &hb, err, sizeof(err));
        free(hb.data);
        if (code == 404) {
            snprintf(url, sizeof(url), "https://api.spotify.com/v1/playlists/%s/tracks", pl_id);
            code = spotify_http(api, c, "POST", url, body, &hb, err, sizeof(err));
            free(hb.data);
        }
    } else {
        snprintf(url, sizeof(url), "https://api.spotify.com/v1/playlists/%s/items", pl_id);
        snprintf(body, sizeof(body), "{\"items\":[{\"uri\":\"%s\"}]}", track_uri);
        code = spotify_http(api, c, "DELETE", url, body, &hb, err, sizeof(err));
        free(hb.data);
        if (code == 404 || code == 400) {
            snprintf(url, sizeof(url), "https://api.spotify.com/v1/playlists/%s/tracks", pl_id);
            snprintf(body, sizeof(body), "{\"tracks\":[{\"uri\":\"%s\"}]}", track_uri);
            code = spotify_http(api, c, "DELETE", url, body, &hb, err, sizeof(err));
            free(hb.data);
        }
    }

    bool ok = (code >= 200 && code < 300);
    if (ok) db_invalidate_playlist(api->db, pl_id);
    else push_error(api, err[0] ? err : "Failed to modify playlist");

    ApiEvent ev = {0};
    ev.kind = API_EV_PLAYLIST_MODIFIED;
    ev.ok = ok;
    ev.flag = add;
    str_copy(ev.id, sizeof(ev.id), pl_id);
    push_event(api, &ev);
}

static void handle_create_playlist(ApiClient *api, CURL *c, const char *name) {
    char err[256] = {0};
    HttpBuf hb;

    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *mroot = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, mroot);
    yyjson_mut_obj_add_str(mdoc, mroot, "name", name);
    yyjson_mut_obj_add_bool(mdoc, mroot, "public", false);
    char *body = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    if (!body) return;

    long code = spotify_http(api, c, "POST", "https://api.spotify.com/v1/me/playlists",
                             body, &hb, err, sizeof(err));
    free(body);

    if (code >= 200 && code < 300 && hb.data) {
        yyjson_doc *d = yyjson_read(hb.data, hb.len, 0);
        if (d) {
            ApiEvent ev = {0};
            ev.kind = API_EV_PLAYLIST_CREATED;
            ev.ok = true;
            parse_playlist(yyjson_doc_get_root(d), api->user_id, &ev.playlist);
            ev.playlist.owned = true;
            str_copy(ev.id, sizeof(ev.id), ev.playlist.id);
            yyjson_doc_free(d);
            free(hb.data);
            push_event(api, &ev);
            return;
        }
    }
    free(hb.data);
    push_error(api, err[0] ? err : "Failed to create playlist");
}

static yyjson_doc *lrclib_get_json(CURL *c, const char *url) {
    HttpBuf hb = {0};
    curl_easy_reset(c);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "wlspot/0.2 (https://github.com/voidrose/wlspot)");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, http_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &hb);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    if (rc != CURLE_OK || code != 200 || !hb.data) {
        free(hb.data);
        return NULL;
    }
    yyjson_doc *doc = yyjson_read(hb.data, hb.len, 0);
    free(hb.data);
    return doc;
}

static void parse_lrc_into(const char *lrc, LyricDoc *doc) {
    if (!lrc || !*lrc) return;
    const char *p = lrc;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        while (llen > 0 && (p[llen - 1] == '\r' || p[llen - 1] == ' ' || p[llen - 1] == '\t')) llen--;

        uint32_t times[8];
        int nt = 0;
        const char *q = p;
        const char *end = p + llen;
        while (q < end && *q == '[' && nt < 8) {
            const char *cb = memchr(q, ']', (size_t)(end - q));
            if (!cb) break;
            int mm = -1, ss = -1, frac = 0, fdigits = 0;
            const char *s = q + 1;
            if (isdigit((unsigned char)*s)) {
                mm = 0;
                while (s < cb && isdigit((unsigned char)*s)) { mm = mm * 10 + (*s - '0'); s++; }
                if (s < cb && *s == ':') {
                    s++;
                    if (s < cb && isdigit((unsigned char)*s)) {
                        ss = 0;
                        while (s < cb && isdigit((unsigned char)*s)) { ss = ss * 10 + (*s - '0'); s++; }
                        if (s < cb && (*s == '.' || *s == ':')) {
                            s++;
                            while (s < cb && isdigit((unsigned char)*s) && fdigits < 3) {
                                frac = frac * 10 + (*s - '0');
                                fdigits++;
                                s++;
                            }
                        }
                    }
                }
            }
            if (mm >= 0 && ss >= 0 && s == cb) {
                uint32_t fms = (fdigits == 1) ? (uint32_t)frac * 100
                             : (fdigits == 2) ? (uint32_t)frac * 10
                             : (uint32_t)frac;
                times[nt++] = (uint32_t)mm * 60000U + (uint32_t)ss * 1000U + fms;
            }
            q = cb + 1;
        }
        if (nt > 0) {
            while (q < end && (*q == ' ' || *q == '\t')) q++;
            char txt[256];
            size_t tl = (size_t)(end - q);
            if (tl >= sizeof(txt)) tl = sizeof(txt) - 1;
            memcpy(txt, q, tl);
            txt[tl] = '\0';
            for (int i = 0; i < nt; i++) {
                lyric_doc_push(doc, times[i], txt);
            }
        }
        if (!nl) break;
        p = nl + 1;
    }

    for (size_t i = 1; i < doc->count; i++) {
        LyricLine key = doc->lines[i];
        size_t j = i;
        while (j > 0 && doc->lines[j - 1].start_ms > key.start_ms) {
            doc->lines[j] = doc->lines[j - 1];
            j--;
        }
        doc->lines[j] = key;
    }
}

static bool extract_lrclib_entry(yyjson_val *obj, const char *track_id, LyricDoc *out) {
    if (!obj || !yyjson_is_obj(obj)) return false;
    const char *synced = jstr(obj, "syncedLyrics");
    const char *plain = jstr(obj, "plainLyrics");
    yyjson_val *iv = yyjson_obj_get(obj, "instrumental");
    bool inst = (iv && yyjson_is_bool(iv) && yyjson_get_bool(iv));
    if (!*synced && !*plain && !inst) return false;

    str_copy(out->track_id, sizeof(out->track_id), track_id);
    str_copy(out->source, sizeof(out->source), "LRCLIB");
    out->instrumental = inst;
    if (*synced) {
        out->synced = true;
        parse_lrc_into(synced, out);
    } else if (*plain) {
        out->synced = false;
        const char *p = plain;
        while (*p) {
            const char *nl = strchr(p, '\n');
            size_t llen = nl ? (size_t)(nl - p) : strlen(p);
            while (llen > 0 && p[llen - 1] == '\r') llen--;
            char line[256];
            if (llen >= sizeof(line)) llen = sizeof(line) - 1;
            memcpy(line, p, llen);
            line[llen] = '\0';
            lyric_doc_push(out, 0, line);
            if (!nl) break;
            p = nl + 1;
        }
    }
    return out->count > 0 || out->instrumental;
}

static void handle_fetch_lyrics(ApiClient *api, CURL *c, const Track *t) {
    ApiEvent ev = {0};
    ev.kind = API_EV_LYRICS;
    str_copy(ev.id, sizeof(ev.id), t->id);
    if (!t->id[0] || !t->title[0]) {
        push_event(api, &ev);
        return;
    }

    ArtistRef refs[MAX_ARTIST_REFS];
    int nrefs = split_artist_refs(t->artist, t->artist_id, t->artist_parts, t->artist_ids, refs, MAX_ARTIST_REFS);
    const char *first_art = (nrefs > 0) ? refs[0].name : t->artist;

    char *et = curl_easy_escape(c, t->title, 0);
    char *ea1 = curl_easy_escape(c, first_art, 0);
    char *ea_full = curl_easy_escape(c, t->artist, 0);
    char *ealb = curl_easy_escape(c, t->album, 0);
    int dur_s = (int)((t->duration_ms + 500) / 1000);
    bool found = false;

    if (et && ea1) {
        char url[1024];
        if (ealb && t->album[0] && dur_s > 0) {
            snprintf(url, sizeof(url),
                     "https://lrclib.net/api/get?track_name=%s&artist_name=%s&album_name=%s&duration=%d",
                     et, ea1, ealb, dur_s);
        } else {
            snprintf(url, sizeof(url),
                     "https://lrclib.net/api/get?track_name=%s&artist_name=%s", et, ea1);
        }
        yyjson_doc *d = lrclib_get_json(c, url);
        if (d) {
            found = extract_lrclib_entry(yyjson_doc_get_root(d), t->id, &ev.lyrics);
            yyjson_doc_free(d);
        }

        if (!found && ea_full && strcmp(first_art, t->artist) != 0) {
            if (ealb && t->album[0] && dur_s > 0) {
                snprintf(url, sizeof(url),
                         "https://lrclib.net/api/get?track_name=%s&artist_name=%s&album_name=%s&duration=%d",
                         et, ea_full, ealb, dur_s);
            } else {
                snprintf(url, sizeof(url),
                         "https://lrclib.net/api/get?track_name=%s&artist_name=%s", et, ea_full);
            }
            d = lrclib_get_json(c, url);
            if (d) {
                found = extract_lrclib_entry(yyjson_doc_get_root(d), t->id, &ev.lyrics);
                yyjson_doc_free(d);
            }
        }

        if (!found) {
            snprintf(url, sizeof(url),
                     "https://lrclib.net/api/search?track_name=%s&artist_name=%s", et, ea1);
            d = lrclib_get_json(c, url);
            if (d) {
                yyjson_val *arr = yyjson_doc_get_root(d);
                if (arr && yyjson_is_arr(arr)) {
                    yyjson_val *best = NULL;
                    int best_score = -10000;
                    size_t i, m;
                    yyjson_val *it;
                    yyjson_arr_foreach(arr, i, m, it) {
                        const char *sy = jstr(it, "syncedLyrics");
                        const char *pl = jstr(it, "plainLyrics");
                        yyjson_val *iv = yyjson_obj_get(it, "instrumental");
                        bool inst = (iv && yyjson_is_bool(iv) && yyjson_get_bool(iv));
                        if (!*sy && !*pl && !inst) continue;
                        yyjson_val *dv = yyjson_obj_get(it, "duration");
                        int d2 = dv ? (int)yyjson_get_num(dv) : 0;
                        int diff = (dur_s > 0 && d2 > 0) ? abs(dur_s - d2) : 0;
                        if (dur_s > 0 && d2 > 0 && diff > 12) continue;
                        int score = (*sy ? 100 : (*pl ? 40 : 10)) - diff * 5;
                        if (score > best_score) {
                            best_score = score;
                            best = it;
                        }
                    }
                    if (best) found = extract_lrclib_entry(best, t->id, &ev.lyrics);
                }
                yyjson_doc_free(d);
            }
        }
    }

    if (et) curl_free(et);
    if (ea1) curl_free(ea1);
    if (ea_full) curl_free(ea_full);
    if (ealb) curl_free(ealb);

    if (found) {
        db_save_lyrics(api->db, &ev.lyrics);
        ev.ok = true;
    } else {
        /* Negative cache ("none", expires in 7d) so un-lyriced tracks don't re-hit network */
        LyricDoc neg = {0};
        str_copy(neg.track_id, sizeof(neg.track_id), t->id);
        str_copy(neg.source, sizeof(neg.source), "none");
        db_save_lyrics(api->db, &neg);
    }
    push_event(api, &ev);
}

static void *api_worker_main(void *arg) {
    ApiClient *api = arg;
    CURL *c = curl_easy_init();

    db_get_meta(api->db, "user_id", api->user_id, sizeof(api->user_id));

    for (;;) {
        pthread_mutex_lock(&api->mu);
        while (!api->req_head && !api->stop) {
            api->busy = false;
            pthread_cond_wait(&api->cv, &api->mu);
        }
        if (api->stop) {
            pthread_mutex_unlock(&api->mu);
            break;
        }
        ApiReq *req = api->req_head;
        api->req_head = req->next;
        if (!api->req_head) api->req_tail = NULL;
        api->pending_reqs--;
        api->busy = true;
        pthread_mutex_unlock(&api->mu);

        switch (req->kind) {
            case REQ_SYNC_LIBRARY:
                handle_sync_library(api, c, req->flag);
                break;
            case REQ_FETCH_PLAYLIST:
                handle_fetch_playlist(api, c, req->id, req->aux, req->flag);
                break;
            case REQ_FETCH_ALBUM:
                handle_fetch_album(api, c, req->id, false);
                break;
            case REQ_FETCH_ALBUM_PLAY:
                handle_fetch_album(api, c, req->id, true);
                break;
            case REQ_FETCH_ARTIST:
                handle_fetch_artist(api, c, req->id);
                break;
            case REQ_SEARCH:
                handle_search(api, c, req->aux, req->offset);
                break;
            case REQ_TOGGLE_LIKE:
                handle_toggle_like(api, c, &req->track, req->flag);
                break;
            case REQ_TOGGLE_ALBUM:
                handle_toggle_album(api, c, &req->album, req->flag);
                break;
            case REQ_TOGGLE_FOLLOW_ARTIST:
                handle_toggle_follow_artist(api, c, &req->artist, req->flag);
                break;
            case REQ_TOGGLE_FOLLOW_PL:
                handle_toggle_follow_playlist(api, c, &req->playlist, req->flag);
                break;
            case REQ_ADD_TO_PL:
                handle_modify_playlist(api, c, req->id, req->aux, true);
                break;
            case REQ_REM_FROM_PL:
                handle_modify_playlist(api, c, req->id, req->aux, false);
                break;
            case REQ_CREATE_PL:
                handle_create_playlist(api, c, req->aux);
                break;
            case REQ_RENAME_PL:
                handle_rename_playlist(api, c, req->id, req->aux);
                break;
            case REQ_FETCH_LYRICS:
                handle_fetch_lyrics(api, c, &req->track);
                break;
            case REQ_LOGIN: {
                char err[256] = {0};
                bool ok = auth_pkce_login(api->auth, err, sizeof(err));
                ApiEvent ev = {0};
                ev.kind = API_EV_AUTH_DONE;
                ev.ok = ok;
                if (!ok) str_copy(ev.message, sizeof(ev.message), err);
                push_event(api, &ev);
                break;
            }
            case REQ_QUIT:
                free(req);
                goto done;
        }
        free(req);
    }

done:
    if (c) curl_easy_cleanup(c);
    return NULL;
}

static void enqueue_req(ApiClient *api, ApiReq *req) {
    if (!api || !req) { free(req); return; }
    pthread_mutex_lock(&api->mu);
    if (api->req_tail) api->req_tail->next = req;
    else api->req_head = req;
    api->req_tail = req;
    api->pending_reqs++;
    pthread_cond_signal(&api->cv);
    pthread_mutex_unlock(&api->mu);
}

ApiClient *api_create(Auth *auth, SpotDb *db) {
    ApiClient *api = calloc(1, sizeof(ApiClient));
    if (!api) return NULL;
    api->auth = auth;
    api->db = db;
    api->efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    pthread_mutex_init(&api->mu, NULL);
    pthread_cond_init(&api->cv, NULL);
    pthread_create(&api->thr, NULL, api_worker_main, api);
    return api;
}

void api_destroy(ApiClient *api) {
    if (!api) return;
    pthread_mutex_lock(&api->mu);
    api->stop = true;
    pthread_cond_signal(&api->cv);
    pthread_mutex_unlock(&api->mu);
    pthread_join(api->thr, NULL);

    while (api->req_head) {
        ApiReq *n = api->req_head->next;
        free(api->req_head);
        api->req_head = n;
    }
    while (api->ev_head) {
        ApiEvNode *n = api->ev_head->next;
        api_event_free(&api->ev_head->ev);
        free(api->ev_head);
        api->ev_head = n;
    }
    if (api->efd >= 0) close(api->efd);
    pthread_cond_destroy(&api->cv);
    pthread_mutex_destroy(&api->mu);
    free(api);
}

int api_get_fd(const ApiClient *api) { return api ? api->efd : -1; }

bool api_is_busy(const ApiClient *api) {
    if (!api) return false;
    return api->busy || api->pending_reqs > 0;
}

bool api_poll_event(ApiClient *api, ApiEvent *out) {
    if (!api || !out) return false;
    uint64_t val;
    ssize_t _r = read(api->efd, &val, sizeof(val));
    (void)_r;

    pthread_mutex_lock(&api->mu);
    ApiEvNode *n = api->ev_head;
    if (n) {
        api->ev_head = n->next;
        if (!api->ev_head) api->ev_tail = NULL;
    }
    pthread_mutex_unlock(&api->mu);

    if (!n) return false;
    *out = n->ev;
    free(n);
    return true;
}

void api_event_free(ApiEvent *ev) {
    if (!ev) return;
    track_list_free(&ev->tracks);
    album_list_free(&ev->albums);
    artist_list_free(&ev->artists);
    playlist_list_free(&ev->playlists);
    lyric_doc_free(&ev->lyrics);
}

void api_sync_library(ApiClient *api, bool force_full) {
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_SYNC_LIBRARY;
    r->flag = force_full;
    enqueue_req(api, r);
}

void api_fetch_playlist_tracks(ApiClient *api, const char *playlist_id,
                               const char *snapshot_id, bool force) {
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_FETCH_PLAYLIST;
    str_copy(r->id, sizeof(r->id), playlist_id);
    str_copy(r->aux, sizeof(r->aux), snapshot_id);
    r->flag = force;
    enqueue_req(api, r);
}

void api_fetch_album(ApiClient *api, const char *album_id) {
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_FETCH_ALBUM;
    str_copy(r->id, sizeof(r->id), album_id);
    enqueue_req(api, r);
}

void api_fetch_album_play(ApiClient *api, const char *album_id) {
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_FETCH_ALBUM_PLAY;
    str_copy(r->id, sizeof(r->id), album_id);
    enqueue_req(api, r);
}

void api_fetch_artist(ApiClient *api, const char *artist_id) {
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_FETCH_ARTIST;
    str_copy(r->id, sizeof(r->id), artist_id);
    enqueue_req(api, r);
}

void api_search(ApiClient *api, const char *query, int offset) {
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_SEARCH;
    str_copy(r->aux, sizeof(r->aux), query);
    r->offset = offset;
    enqueue_req(api, r);
}

void api_toggle_like(ApiClient *api, const Track *track, bool save) {
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_TOGGLE_LIKE;
    r->track = *track;
    r->flag = save;
    enqueue_req(api, r);
}

void api_toggle_save_album(ApiClient *api, const Album *album, bool save) {
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_TOGGLE_ALBUM;
    r->album = *album;
    r->flag = save;
    enqueue_req(api, r);
}

void api_toggle_follow_artist(ApiClient *api, const Artist *artist, bool follow) {
    if (!api || !artist || !artist->id[0]) return;
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_TOGGLE_FOLLOW_ARTIST;
    r->artist = *artist;
    r->flag = follow;
    enqueue_req(api, r);
}

void api_toggle_follow_playlist(ApiClient *api, const Playlist *playlist, bool follow) {
    if (!api || !playlist || !playlist->id[0]) return;
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_TOGGLE_FOLLOW_PL;
    r->playlist = *playlist;
    r->flag = follow;
    enqueue_req(api, r);
}

void api_add_to_playlist(ApiClient *api, const char *playlist_id, const char *track_uri) {
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_ADD_TO_PL;
    str_copy(r->id, sizeof(r->id), playlist_id);
    str_copy(r->aux, sizeof(r->aux), track_uri);
    enqueue_req(api, r);
}

void api_remove_from_playlist(ApiClient *api, const char *playlist_id, const char *track_uri) {
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_REM_FROM_PL;
    str_copy(r->id, sizeof(r->id), playlist_id);
    str_copy(r->aux, sizeof(r->aux), track_uri);
    enqueue_req(api, r);
}

void api_create_playlist(ApiClient *api, const char *name) {
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_CREATE_PL;
    str_copy(r->aux, sizeof(r->aux), name);
    enqueue_req(api, r);
}

void api_rename_playlist(ApiClient *api, const char *playlist_id, const char *name) {
    if (!api || !playlist_id || !*playlist_id || !name || !*name) return;
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_RENAME_PL;
    str_copy(r->id, sizeof(r->id), playlist_id);
    str_copy(r->aux, sizeof(r->aux), name);
    enqueue_req(api, r);
}

void api_fetch_lyrics(ApiClient *api, const Track *track) {
    if (!api || !track || !track->id[0]) return;
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_FETCH_LYRICS;
    r->track = *track;
    enqueue_req(api, r);
}

void api_start_login(ApiClient *api) {
    ApiReq *r = calloc(1, sizeof(ApiReq));
    r->kind = REQ_LOGIN;
    enqueue_req(api, r);
}
