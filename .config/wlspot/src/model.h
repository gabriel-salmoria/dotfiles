#ifndef WLSPOT_MODEL_H
#define WLSPOT_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char id[32];
    char uri[48];
    char title[192];
    char artist[192];
    char artist_id[32];
    char artist_parts[192];
    char artist_ids[192];
    char album[192];
    char album_id[32];
    char cover_url[160];
    uint32_t duration_ms;
    int track_number;
    bool liked;
} Track;

typedef struct {
    char id[32];
    char name[192];
    char artist[192];
    char artist_id[32];
    char artist_parts[192];
    char artist_ids[192];
    char cover_url[160];
    char release_date[16];
    int total_tracks;
    bool saved;
} Album;

#define MAX_ARTIST_REFS 8
typedef struct {
    char name[96];
    char id[32];
} ArtistRef;

typedef struct {
    uint32_t start_ms;
    char text[256];
} LyricLine;

typedef struct {
    char track_id[32];
    char source[32];
    bool synced;
    bool instrumental;
    LyricLine *lines;
    size_t count;
    size_t cap;
} LyricDoc;

typedef struct {
    char id[32];
    char name[192];
    char cover_url[160];
    bool followed;
} Artist;

typedef struct {
    char id[32];
    char name[192];
    char owner[96];
    char owner_id[64];
    char snapshot_id[96];
    char cover_url[160];
    int total_tracks;
    bool owned;
} Playlist;

typedef struct {
    Track *items;
    size_t count;
    size_t cap;
} TrackList;

typedef struct {
    Album *items;
    size_t count;
    size_t cap;
} AlbumList;

typedef struct {
    Artist *items;
    size_t count;
    size_t cap;
} ArtistList;

typedef struct {
    Playlist *items;
    size_t count;
    size_t cap;
} PlaylistList;

static inline void track_list_free(TrackList *l) {
    free(l->items);
    l->items = NULL;
    l->count = l->cap = 0;
}

static inline bool track_list_push(TrackList *l, const Track *t) {
    if (l->count == l->cap) {
        size_t ncap = l->cap ? l->cap * 2 : 32;
        Track *p = realloc(l->items, ncap * sizeof(Track));
        if (!p) return false;
        l->items = p;
        l->cap = ncap;
    }
    l->items[l->count++] = *t;
    return true;
}

static inline void album_list_free(AlbumList *l) {
    free(l->items);
    l->items = NULL;
    l->count = l->cap = 0;
}

static inline bool album_list_push(AlbumList *l, const Album *a) {
    if (l->count == l->cap) {
        size_t ncap = l->cap ? l->cap * 2 : 32;
        Album *p = realloc(l->items, ncap * sizeof(Album));
        if (!p) return false;
        l->items = p;
        l->cap = ncap;
    }
    l->items[l->count++] = *a;
    return true;
}

static inline void artist_list_free(ArtistList *l) {
    free(l->items);
    l->items = NULL;
    l->count = l->cap = 0;
}

static inline bool artist_list_push(ArtistList *l, const Artist *a) {
    if (l->count == l->cap) {
        size_t ncap = l->cap ? l->cap * 2 : 32;
        Artist *p = realloc(l->items, ncap * sizeof(Artist));
        if (!p) return false;
        l->items = p;
        l->cap = ncap;
    }
    l->items[l->count++] = *a;
    return true;
}

static inline void playlist_list_free(PlaylistList *l) {
    free(l->items);
    l->items = NULL;
    l->count = l->cap = 0;
}

static inline bool playlist_list_push(PlaylistList *l, const Playlist *pl) {
    if (l->count == l->cap) {
        size_t ncap = l->cap ? l->cap * 2 : 16;
        Playlist *p = realloc(l->items, ncap * sizeof(Playlist));
        if (!p) return false;
        l->items = p;
        l->cap = ncap;
    }
    l->items[l->count++] = *pl;
    return true;
}

static inline void str_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static inline void lyric_doc_free(LyricDoc *d) {
    if (!d) return;
    free(d->lines);
    d->lines = NULL;
    d->count = d->cap = 0;
    d->track_id[0] = '\0';
    d->source[0] = '\0';
    d->synced = false;
    d->instrumental = false;
}

static inline bool lyric_doc_push(LyricDoc *d, uint32_t start_ms, const char *text) {
    if (d->count == d->cap) {
        size_t ncap = d->cap ? d->cap * 2 : 64;
        LyricLine *p = realloc(d->lines, ncap * sizeof(LyricLine));
        if (!p) return false;
        d->lines = p;
        d->cap = ncap;
    }
    d->lines[d->count].start_ms = start_ms;
    str_copy(d->lines[d->count].text, sizeof(d->lines[d->count].text), text ? text : "");
    d->count++;
    return true;
}

static inline int split_artist_refs(const char *artist, const char *artist_id,
                                    const char *artist_parts, const char *artist_ids,
                                    ArtistRef *out, int max_out) {
    if (!out || max_out <= 0) return 0;
    if (artist_parts && artist_parts[0]) {
        const char *np = artist_parts;
        const char *ip = artist_ids ? artist_ids : "";
        int n = 0;
        while (*np && n < max_out) {
            const char *ns = strchr(np, '|');
            size_t nl = ns ? (size_t)(ns - np) : strlen(np);
            const char *is = strchr(ip, '|');
            size_t il = is ? (size_t)(is - ip) : strlen(ip);
            if (nl > 0) {
                if (nl >= sizeof(out[n].name)) nl = sizeof(out[n].name) - 1;
                memcpy(out[n].name, np, nl);
                out[n].name[nl] = '\0';
                if (il >= sizeof(out[n].id)) il = sizeof(out[n].id) - 1;
                memcpy(out[n].id, ip, il);
                out[n].id[il] = '\0';
                if (!out[n].id[0] && n == 0 && artist_id && artist_id[0]) {
                    str_copy(out[n].id, sizeof(out[n].id), artist_id);
                }
                n++;
            }
            np = ns ? (ns + 1) : (np + strlen(np));
            ip = is ? (is + 1) : (ip + strlen(ip));
        }
        if (n > 0) return n;
    }
    if (artist && artist[0]) {
        str_copy(out[0].name, sizeof(out[0].name), artist);
        str_copy(out[0].id, sizeof(out[0].id), artist_id ? artist_id : "");
        return 1;
    }
    return 0;
}

#endif
