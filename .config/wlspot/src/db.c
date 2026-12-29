#define _GNU_SOURCE
#include "db.h"
#include <limits.h>
#include <pthread.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

struct SpotDb {
    sqlite3 *sq;
    pthread_mutex_t mu;
};

static void mkdir_p(const char *path) {
    char tmp[PATH_MAX];
    str_copy(tmp, sizeof(tmp), path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0700);
}

static const char *SCHEMA_SQL =
    "PRAGMA journal_mode=WAL;"
    "PRAGMA synchronous=NORMAL;"
    "CREATE TABLE IF NOT EXISTS meta ("
    "  k TEXT PRIMARY KEY, v TEXT NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS liked_tracks ("
    "  pos INTEGER NOT NULL, id TEXT PRIMARY KEY, uri TEXT NOT NULL,"
    "  title TEXT NOT NULL, artist TEXT NOT NULL, artist_id TEXT NOT NULL,"
    "  album TEXT NOT NULL, album_id TEXT NOT NULL, cover_url TEXT NOT NULL,"
    "  duration_ms INTEGER NOT NULL"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_liked_pos ON liked_tracks(pos);"
    "CREATE TABLE IF NOT EXISTS albums ("
    "  pos INTEGER NOT NULL, id TEXT PRIMARY KEY, name TEXT NOT NULL,"
    "  artist TEXT NOT NULL, artist_id TEXT NOT NULL, cover_url TEXT NOT NULL,"
    "  release_date TEXT NOT NULL, total_tracks INTEGER NOT NULL"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_albums_pos ON albums(pos);"
    "CREATE TABLE IF NOT EXISTS artists ("
    "  pos INTEGER NOT NULL, id TEXT PRIMARY KEY, name TEXT NOT NULL,"
    "  cover_url TEXT NOT NULL"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_artists_pos ON artists(pos);"
    "CREATE TABLE IF NOT EXISTS playlists ("
    "  pos INTEGER NOT NULL, id TEXT PRIMARY KEY, name TEXT NOT NULL,"
    "  owner TEXT NOT NULL, owner_id TEXT NOT NULL, snapshot_id TEXT NOT NULL,"
    "  cached_snapshot TEXT NOT NULL DEFAULT '', cover_url TEXT NOT NULL,"
    "  total_tracks INTEGER NOT NULL, owned INTEGER NOT NULL"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_playlists_pos ON playlists(pos);"
    "CREATE TABLE IF NOT EXISTS playlist_tracks ("
    "  playlist_id TEXT NOT NULL, pos INTEGER NOT NULL, id TEXT NOT NULL,"
    "  uri TEXT NOT NULL, title TEXT NOT NULL, artist TEXT NOT NULL,"
    "  artist_id TEXT NOT NULL, album TEXT NOT NULL, album_id TEXT NOT NULL,"
    "  cover_url TEXT NOT NULL, duration_ms INTEGER NOT NULL,"
    "  PRIMARY KEY(playlist_id, pos)"
    ");"
    "CREATE TABLE IF NOT EXISTS recent_tracks ("
    "  pos INTEGER PRIMARY KEY, id TEXT NOT NULL, uri TEXT NOT NULL,"
    "  title TEXT NOT NULL, artist TEXT NOT NULL, artist_id TEXT NOT NULL,"
    "  album TEXT NOT NULL, album_id TEXT NOT NULL, cover_url TEXT NOT NULL,"
    "  duration_ms INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS lyrics ("
    "  track_id TEXT PRIMARY KEY, source TEXT NOT NULL,"
    "  synced INTEGER NOT NULL, instrumental INTEGER NOT NULL,"
    "  payload TEXT NOT NULL"
    ");";

SpotDb *db_open(void) {
    const char *home = getenv("HOME");
    if (!home) home = "/tmp";
    const char *xdg = getenv("XDG_CACHE_HOME");
    char dir[PATH_MAX], path[PATH_MAX + 32];
    if (xdg && *xdg) snprintf(dir, sizeof(dir), "%s/wlspot", xdg);
    else snprintf(dir, sizeof(dir), "%s/.cache/wlspot", home);
    mkdir_p(dir);
    snprintf(path, sizeof(path), "%s/library.db", dir);

    SpotDb *db = calloc(1, sizeof(SpotDb));
    if (!db) return NULL;
    pthread_mutex_init(&db->mu, NULL);

    if (sqlite3_open(path, &db->sq) != SQLITE_OK) {
        if (db->sq) sqlite3_close(db->sq);
        pthread_mutex_destroy(&db->mu);
        free(db);
        return NULL;
    }
    sqlite3_busy_timeout(db->sq, 2000);
    sqlite3_exec(db->sq, SCHEMA_SQL, NULL, NULL, NULL);
    /* Safe additive schema migration for multi-artist separation on existing caches */
    sqlite3_exec(db->sq, "ALTER TABLE liked_tracks ADD COLUMN artist_parts TEXT NOT NULL DEFAULT '';", NULL, NULL, NULL);
    sqlite3_exec(db->sq, "ALTER TABLE liked_tracks ADD COLUMN artist_ids TEXT NOT NULL DEFAULT '';", NULL, NULL, NULL);
    if (sqlite3_exec(db->sq, "ALTER TABLE playlist_tracks ADD COLUMN artist_parts TEXT NOT NULL DEFAULT '';", NULL, NULL, NULL) == SQLITE_OK) {
        sqlite3_exec(db->sq, "UPDATE playlists SET cached_snapshot='';", NULL, NULL, NULL);
    }
    sqlite3_exec(db->sq, "ALTER TABLE playlist_tracks ADD COLUMN artist_ids TEXT NOT NULL DEFAULT '';", NULL, NULL, NULL);
    sqlite3_exec(db->sq, "ALTER TABLE recent_tracks ADD COLUMN artist_parts TEXT NOT NULL DEFAULT '';", NULL, NULL, NULL);
    sqlite3_exec(db->sq, "ALTER TABLE recent_tracks ADD COLUMN artist_ids TEXT NOT NULL DEFAULT '';", NULL, NULL, NULL);
    sqlite3_exec(db->sq, "ALTER TABLE albums ADD COLUMN artist_parts TEXT NOT NULL DEFAULT '';", NULL, NULL, NULL);
    sqlite3_exec(db->sq, "ALTER TABLE albums ADD COLUMN artist_ids TEXT NOT NULL DEFAULT '';", NULL, NULL, NULL);
    sqlite3_exec(db->sq, "ALTER TABLE lyrics ADD COLUMN updated_at INTEGER NOT NULL DEFAULT 0;", NULL, NULL, NULL);
    return db;
}

void db_close(SpotDb *db) {
    if (!db) return;
    if (db->sq) sqlite3_close(db->sq);
    pthread_mutex_destroy(&db->mu);
    free(db);
}

static void col_str(sqlite3_stmt *st, int col, char *dst, size_t cap) {
    const unsigned char *s = sqlite3_column_text(st, col);
    str_copy(dst, cap, s ? (const char *)s : "");
}

bool db_get_meta(SpotDb *db, const char *key, char *out, size_t out_sz) {
    if (!db || !key) return false;
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    bool found = false;
    if (sqlite3_prepare_v2(db->sq, "SELECT v FROM meta WHERE k=?", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            col_str(st, 0, out, out_sz);
            found = true;
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return found;
}

bool db_set_meta(SpotDb *db, const char *key, const char *val) {
    if (!db || !key || !val) return false;
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(db->sq, "INSERT OR REPLACE INTO meta(k,v) VALUES(?,?)", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, val, -1, SQLITE_STATIC);
        ok = (sqlite3_step(st) == SQLITE_DONE);
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}

bool db_replace_liked(SpotDb *db, const TrackList *tracks) {
    if (!db || !tracks) return false;
    pthread_mutex_lock(&db->mu);
    sqlite3_exec(db->sq, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
    sqlite3_exec(db->sq, "DELETE FROM liked_tracks;", NULL, NULL, NULL);
    sqlite3_stmt *st = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(db->sq,
            "INSERT OR REPLACE INTO liked_tracks(pos,id,uri,title,artist,artist_id,artist_parts,artist_ids,album,album_id,cover_url,duration_ms) "
            "VALUES(?,?,?,?,?,?,?,?,?,?,?,?)", -1, &st, NULL) == SQLITE_OK) {
        for (size_t i = 0; i < tracks->count; i++) {
            const Track *t = &tracks->items[i];
            sqlite3_reset(st);
            sqlite3_bind_int(st, 1, (int)i);
            sqlite3_bind_text(st, 2, t->id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 3, t->uri, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 4, t->title, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 5, t->artist, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 6, t->artist_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 7, t->artist_parts, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 8, t->artist_ids, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 9, t->album, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 10, t->album_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 11, t->cover_url, -1, SQLITE_STATIC);
            sqlite3_bind_int(st, 12, (int)t->duration_ms);
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
        ok = true;
    }
    sqlite3_exec(db->sq, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL);
    pthread_mutex_unlock(&db->mu);
    return ok;
}

bool db_replace_albums(SpotDb *db, const AlbumList *albums) {
    if (!db || !albums) return false;
    pthread_mutex_lock(&db->mu);
    sqlite3_exec(db->sq, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
    sqlite3_exec(db->sq, "DELETE FROM albums;", NULL, NULL, NULL);
    sqlite3_stmt *st = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(db->sq,
            "INSERT OR REPLACE INTO albums(pos,id,name,artist,artist_id,artist_parts,artist_ids,cover_url,release_date,total_tracks) "
            "VALUES(?,?,?,?,?,?,?,?,?,?)", -1, &st, NULL) == SQLITE_OK) {
        for (size_t i = 0; i < albums->count; i++) {
            const Album *a = &albums->items[i];
            sqlite3_reset(st);
            sqlite3_bind_int(st, 1, (int)i);
            sqlite3_bind_text(st, 2, a->id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 3, a->name, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 4, a->artist, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 5, a->artist_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 6, a->artist_parts, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 7, a->artist_ids, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 8, a->cover_url, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 9, a->release_date, -1, SQLITE_STATIC);
            sqlite3_bind_int(st, 10, a->total_tracks);
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
        ok = true;
    }
    sqlite3_exec(db->sq, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL);
    pthread_mutex_unlock(&db->mu);
    return ok;
}

bool db_replace_artists(SpotDb *db, const ArtistList *artists) {
    if (!db || !artists) return false;
    pthread_mutex_lock(&db->mu);
    sqlite3_exec(db->sq, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
    sqlite3_exec(db->sq, "DELETE FROM artists;", NULL, NULL, NULL);
    sqlite3_stmt *st = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(db->sq,
            "INSERT OR REPLACE INTO artists(pos,id,name,cover_url) VALUES(?,?,?,?)",
            -1, &st, NULL) == SQLITE_OK) {
        for (size_t i = 0; i < artists->count; i++) {
            const Artist *a = &artists->items[i];
            sqlite3_reset(st);
            sqlite3_bind_int(st, 1, (int)i);
            sqlite3_bind_text(st, 2, a->id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 3, a->name, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 4, a->cover_url, -1, SQLITE_STATIC);
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
        ok = true;
    }
    sqlite3_exec(db->sq, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL);
    pthread_mutex_unlock(&db->mu);
    return ok;
}

bool db_replace_playlists(SpotDb *db, const PlaylistList *pls) {
    if (!db || !pls) return false;
    pthread_mutex_lock(&db->mu);
    sqlite3_exec(db->sq, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
    /* Preserve existing cached_snapshot so unchanged playlists don't re-fetch! */
    sqlite3_exec(db->sq, "UPDATE playlists SET pos = -1;", NULL, NULL, NULL);
    sqlite3_stmt *st = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(db->sq,
            "INSERT INTO playlists(pos,id,name,owner,owner_id,snapshot_id,cover_url,total_tracks,owned) "
            "VALUES(?,?,?,?,?,?,?,?,?) "
            "ON CONFLICT(id) DO UPDATE SET "
            "pos=excluded.pos, name=excluded.name, owner=excluded.owner, owner_id=excluded.owner_id, "
            "snapshot_id=excluded.snapshot_id, cover_url=excluded.cover_url, "
            "total_tracks=excluded.total_tracks, owned=excluded.owned",
            -1, &st, NULL) == SQLITE_OK) {
        for (size_t i = 0; i < pls->count; i++) {
            const Playlist *p = &pls->items[i];
            sqlite3_reset(st);
            sqlite3_bind_int(st, 1, (int)i);
            sqlite3_bind_text(st, 2, p->id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 3, p->name, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 4, p->owner, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 5, p->owner_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 6, p->snapshot_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 7, p->cover_url, -1, SQLITE_STATIC);
            sqlite3_bind_int(st, 8, p->total_tracks);
            sqlite3_bind_int(st, 9, p->owned ? 1 : 0);
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
        sqlite3_exec(db->sq, "DELETE FROM playlists WHERE pos = -1;", NULL, NULL, NULL);
        ok = true;
    }
    sqlite3_exec(db->sq, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL);
    pthread_mutex_unlock(&db->mu);
    return ok;
}

bool db_replace_playlist_tracks(SpotDb *db, const char *playlist_id,
                                const char *snapshot_id, const TrackList *tracks) {
    if (!db || !playlist_id || !tracks) return false;
    pthread_mutex_lock(&db->mu);
    sqlite3_exec(db->sq, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
    sqlite3_stmt *del = NULL;
    if (sqlite3_prepare_v2(db->sq, "DELETE FROM playlist_tracks WHERE playlist_id=?", -1, &del, NULL) == SQLITE_OK) {
        sqlite3_bind_text(del, 1, playlist_id, -1, SQLITE_STATIC);
        sqlite3_step(del);
        sqlite3_finalize(del);
    }
    sqlite3_stmt *st = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(db->sq,
            "INSERT INTO playlist_tracks(playlist_id,pos,id,uri,title,artist,artist_id,artist_parts,artist_ids,album,album_id,cover_url,duration_ms) "
            "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)", -1, &st, NULL) == SQLITE_OK) {
        for (size_t i = 0; i < tracks->count; i++) {
            const Track *t = &tracks->items[i];
            sqlite3_reset(st);
            sqlite3_bind_text(st, 1, playlist_id, -1, SQLITE_STATIC);
            sqlite3_bind_int(st, 2, (int)i);
            sqlite3_bind_text(st, 3, t->id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 4, t->uri, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 5, t->title, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 6, t->artist, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 7, t->artist_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 8, t->artist_parts, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 9, t->artist_ids, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 10, t->album, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 11, t->album_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 12, t->cover_url, -1, SQLITE_STATIC);
            sqlite3_bind_int(st, 13, (int)t->duration_ms);
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
        ok = true;
    }
    if (ok && snapshot_id && *snapshot_id) {
        sqlite3_stmt *up = NULL;
        if (sqlite3_prepare_v2(db->sq,
                "UPDATE playlists SET cached_snapshot=?, total_tracks=? WHERE id=?",
                -1, &up, NULL) == SQLITE_OK) {
            sqlite3_bind_text(up, 1, snapshot_id, -1, SQLITE_STATIC);
            sqlite3_bind_int(up, 2, (int)tracks->count);
            sqlite3_bind_text(up, 3, playlist_id, -1, SQLITE_STATIC);
            sqlite3_step(up);
            sqlite3_finalize(up);
        }
    }
    sqlite3_exec(db->sq, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL);
    pthread_mutex_unlock(&db->mu);
    return ok;
}

bool db_replace_recent(SpotDb *db, const TrackList *tracks) {
    if (!db || !tracks) return false;
    pthread_mutex_lock(&db->mu);
    sqlite3_exec(db->sq, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
    sqlite3_exec(db->sq, "DELETE FROM recent_tracks;", NULL, NULL, NULL);
    sqlite3_stmt *st = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(db->sq,
            "INSERT INTO recent_tracks(pos,id,uri,title,artist,artist_id,artist_parts,artist_ids,album,album_id,cover_url,duration_ms) "
            "VALUES(?,?,?,?,?,?,?,?,?,?,?,?)", -1, &st, NULL) == SQLITE_OK) {
        for (size_t i = 0; i < tracks->count; i++) {
            const Track *t = &tracks->items[i];
            sqlite3_reset(st);
            sqlite3_bind_int(st, 1, (int)i);
            sqlite3_bind_text(st, 2, t->id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 3, t->uri, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 4, t->title, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 5, t->artist, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 6, t->artist_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 7, t->artist_parts, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 8, t->artist_ids, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 9, t->album, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 10, t->album_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 11, t->cover_url, -1, SQLITE_STATIC);
            sqlite3_bind_int(st, 12, (int)t->duration_ms);
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
        ok = true;
    }
    sqlite3_exec(db->sq, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL);
    pthread_mutex_unlock(&db->mu);
    return ok;
}

static void read_track_row(sqlite3_stmt *st, Track *t, bool liked_default) {
    memset(t, 0, sizeof(*t));
    col_str(st, 0, t->id, sizeof(t->id));
    col_str(st, 1, t->uri, sizeof(t->uri));
    col_str(st, 2, t->title, sizeof(t->title));
    col_str(st, 3, t->artist, sizeof(t->artist));
    col_str(st, 4, t->artist_id, sizeof(t->artist_id));
    col_str(st, 5, t->artist_parts, sizeof(t->artist_parts));
    col_str(st, 6, t->artist_ids, sizeof(t->artist_ids));
    col_str(st, 7, t->album, sizeof(t->album));
    col_str(st, 8, t->album_id, sizeof(t->album_id));
    col_str(st, 9, t->cover_url, sizeof(t->cover_url));
    t->duration_ms = (uint32_t)sqlite3_column_int(st, 10);
    t->liked = liked_default;
}

bool db_load_liked(SpotDb *db, TrackList *out) {
    if (!db || !out) return false;
    track_list_free(out);
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq,
            "SELECT id,uri,title,artist,artist_id,artist_parts,artist_ids,album,album_id,cover_url,duration_ms "
            "FROM liked_tracks ORDER BY pos ASC", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            Track t;
            read_track_row(st, &t, true);
            track_list_push(out, &t);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return true;
}

bool db_load_albums(SpotDb *db, AlbumList *out) {
    if (!db || !out) return false;
    album_list_free(out);
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq,
            "SELECT id,name,artist,artist_id,artist_parts,artist_ids,cover_url,release_date,total_tracks "
            "FROM albums ORDER BY pos ASC", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            Album a;
            memset(&a, 0, sizeof(a));
            col_str(st, 0, a.id, sizeof(a.id));
            col_str(st, 1, a.name, sizeof(a.name));
            col_str(st, 2, a.artist, sizeof(a.artist));
            col_str(st, 3, a.artist_id, sizeof(a.artist_id));
            col_str(st, 4, a.artist_parts, sizeof(a.artist_parts));
            col_str(st, 5, a.artist_ids, sizeof(a.artist_ids));
            col_str(st, 6, a.cover_url, sizeof(a.cover_url));
            col_str(st, 7, a.release_date, sizeof(a.release_date));
            a.total_tracks = sqlite3_column_int(st, 8);
            a.saved = true;
            album_list_push(out, &a);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return true;
}

bool db_load_artists(SpotDb *db, ArtistList *out) {
    if (!db || !out) return false;
    artist_list_free(out);
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq,
            "SELECT id,name,cover_url FROM artists ORDER BY pos ASC", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            Artist a;
            memset(&a, 0, sizeof(a));
            col_str(st, 0, a.id, sizeof(a.id));
            col_str(st, 1, a.name, sizeof(a.name));
            col_str(st, 2, a.cover_url, sizeof(a.cover_url));
            a.followed = true;
            artist_list_push(out, &a);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return true;
}

bool db_load_playlists(SpotDb *db, PlaylistList *out) {
    if (!db || !out) return false;
    playlist_list_free(out);
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq,
            "SELECT id,name,owner,owner_id,snapshot_id,cover_url,total_tracks,owned "
            "FROM playlists ORDER BY pos ASC", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            Playlist p;
            memset(&p, 0, sizeof(p));
            col_str(st, 0, p.id, sizeof(p.id));
            col_str(st, 1, p.name, sizeof(p.name));
            col_str(st, 2, p.owner, sizeof(p.owner));
            col_str(st, 3, p.owner_id, sizeof(p.owner_id));
            col_str(st, 4, p.snapshot_id, sizeof(p.snapshot_id));
            col_str(st, 5, p.cover_url, sizeof(p.cover_url));
            p.total_tracks = sqlite3_column_int(st, 6);
            p.owned = sqlite3_column_int(st, 7) != 0;
            playlist_list_push(out, &p);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return true;
}

bool db_load_playlist_tracks(SpotDb *db, const char *playlist_id, TrackList *out) {
    if (!db || !playlist_id || !out) return false;
    track_list_free(out);
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq,
            "SELECT pt.id,pt.uri,pt.title,pt.artist,pt.artist_id,pt.artist_parts,pt.artist_ids,pt.album,pt.album_id,pt.cover_url,pt.duration_ms,"
            " (SELECT 1 FROM liked_tracks lt WHERE lt.id=pt.id) "
            "FROM playlist_tracks pt WHERE pt.playlist_id=? ORDER BY pt.pos ASC",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, playlist_id, -1, SQLITE_STATIC);
        while (sqlite3_step(st) == SQLITE_ROW) {
            Track t;
            read_track_row(st, &t, sqlite3_column_int(st, 11) != 0);
            track_list_push(out, &t);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return true;
}

bool db_load_recent(SpotDb *db, TrackList *out) {
    if (!db || !out) return false;
    track_list_free(out);
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq,
            "SELECT rt.id,rt.uri,rt.title,rt.artist,rt.artist_id,rt.artist_parts,rt.artist_ids,rt.album,rt.album_id,rt.cover_url,rt.duration_ms,"
            " (SELECT 1 FROM liked_tracks lt WHERE lt.id=rt.id) "
            "FROM recent_tracks rt ORDER BY rt.pos ASC",
            -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            Track t;
            read_track_row(st, &t, sqlite3_column_int(st, 11) != 0);
            track_list_push(out, &t);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return true;
}

bool db_playlist_needs_sync(SpotDb *db, const char *playlist_id, const char *remote_snapshot) {
    if (!db || !playlist_id) return true;
    pthread_mutex_lock(&db->mu);
    bool needs = true;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq,
            "SELECT cached_snapshot, (SELECT COUNT(*) FROM playlist_tracks WHERE playlist_id=?) "
            "FROM playlists WHERE id=?", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, playlist_id, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, playlist_id, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            const unsigned char *cs = sqlite3_column_text(st, 0);
            int cnt = sqlite3_column_int(st, 1);
            if (cs && remote_snapshot && *remote_snapshot &&
                strcmp((const char *)cs, remote_snapshot) == 0 && cnt >= 0) {
                needs = false;
            }
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return needs;
}

bool db_invalidate_playlist(SpotDb *db, const char *playlist_id) {
    if (!db || !playlist_id) return false;
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(db->sq, "UPDATE playlists SET cached_snapshot='' WHERE id=?", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, playlist_id, -1, SQLITE_STATIC);
        ok = (sqlite3_step(st) == SQLITE_DONE);
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}

bool db_is_liked(SpotDb *db, const char *track_id) {
    if (!db || !track_id || !*track_id) return false;
    pthread_mutex_lock(&db->mu);
    bool found = false;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq, "SELECT 1 FROM liked_tracks WHERE id=?", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, track_id, -1, SQLITE_STATIC);
        found = (sqlite3_step(st) == SQLITE_ROW);
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return found;
}

void db_mark_liked_flags(SpotDb *db, TrackList *tracks) {
    if (!db || !tracks || tracks->count == 0) return;
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq, "SELECT 1 FROM liked_tracks WHERE id=?", -1, &st, NULL) == SQLITE_OK) {
        for (size_t i = 0; i < tracks->count; i++) {
            sqlite3_reset(st);
            sqlite3_bind_text(st, 1, tracks->items[i].id, -1, SQLITE_STATIC);
            tracks->items[i].liked = (sqlite3_step(st) == SQLITE_ROW);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
}

bool db_set_track_liked(SpotDb *db, const Track *t, bool liked) {
    if (!db || !t || !t->id[0]) return false;
    pthread_mutex_lock(&db->mu);
    bool ok = false;
    if (liked) {
        sqlite3_exec(db->sq, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
        sqlite3_exec(db->sq, "UPDATE liked_tracks SET pos = pos + 1;", NULL, NULL, NULL);
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(db->sq,
                "INSERT OR REPLACE INTO liked_tracks(pos,id,uri,title,artist,artist_id,artist_parts,artist_ids,album,album_id,cover_url,duration_ms) "
                "VALUES(0,?,?,?,?,?,?,?,?,?,?,?)", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, t->id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 2, t->uri, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 3, t->title, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 4, t->artist, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 5, t->artist_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 6, t->artist_parts, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 7, t->artist_ids, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 8, t->album, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 9, t->album_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 10, t->cover_url, -1, SQLITE_STATIC);
            sqlite3_bind_int(st, 11, (int)t->duration_ms);
            ok = (sqlite3_step(st) == SQLITE_DONE);
            sqlite3_finalize(st);
        }
        sqlite3_exec(db->sq, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL);
    } else {
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(db->sq, "DELETE FROM liked_tracks WHERE id=?", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, t->id, -1, SQLITE_STATIC);
            ok = (sqlite3_step(st) == SQLITE_DONE);
            sqlite3_finalize(st);
        }
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}

bool db_is_album_saved(SpotDb *db, const char *album_id) {
    if (!db || !album_id || !*album_id) return false;
    pthread_mutex_lock(&db->mu);
    bool found = false;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq, "SELECT 1 FROM albums WHERE id=?", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, album_id, -1, SQLITE_STATIC);
        found = (sqlite3_step(st) == SQLITE_ROW);
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return found;
}

bool db_set_album_saved(SpotDb *db, const Album *a, bool saved) {
    if (!db || !a || !a->id[0]) return false;
    pthread_mutex_lock(&db->mu);
    bool ok = false;
    if (saved) {
        sqlite3_exec(db->sq, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
        sqlite3_exec(db->sq, "UPDATE albums SET pos = pos + 1;", NULL, NULL, NULL);
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(db->sq,
                "INSERT OR REPLACE INTO albums(pos,id,name,artist,artist_id,artist_parts,artist_ids,cover_url,release_date,total_tracks) "
                "VALUES(0,?,?,?,?,?,?,?,?,?)", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, a->id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 2, a->name, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 3, a->artist, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 4, a->artist_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 5, a->artist_parts, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 6, a->artist_ids, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 7, a->cover_url, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 8, a->release_date, -1, SQLITE_STATIC);
            sqlite3_bind_int(st, 9, a->total_tracks);
            ok = (sqlite3_step(st) == SQLITE_DONE);
            sqlite3_finalize(st);
        }
        sqlite3_exec(db->sq, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL);
    } else {
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(db->sq, "DELETE FROM albums WHERE id=?", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, a->id, -1, SQLITE_STATIC);
            ok = (sqlite3_step(st) == SQLITE_DONE);
            sqlite3_finalize(st);
        }
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}

bool db_is_artist_followed(SpotDb *db, const char *artist_id) {
    if (!db || !artist_id || !*artist_id) return false;
    pthread_mutex_lock(&db->mu);
    bool found = false;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq, "SELECT 1 FROM artists WHERE id=?", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, artist_id, -1, SQLITE_STATIC);
        found = (sqlite3_step(st) == SQLITE_ROW);
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return found;
}

bool db_set_artist_followed(SpotDb *db, const Artist *a, bool followed) {
    if (!db || !a || !a->id[0]) return false;
    pthread_mutex_lock(&db->mu);
    bool ok = false;
    if (followed) {
        sqlite3_exec(db->sq, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
        sqlite3_exec(db->sq, "UPDATE artists SET pos = pos + 1;", NULL, NULL, NULL);
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(db->sq,
                "INSERT OR REPLACE INTO artists(pos,id,name,cover_url) VALUES(0,?,?,?)",
                -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, a->id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 2, a->name, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 3, a->cover_url, -1, SQLITE_STATIC);
            ok = (sqlite3_step(st) == SQLITE_DONE);
            sqlite3_finalize(st);
        }
        sqlite3_exec(db->sq, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL);
    } else {
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(db->sq, "DELETE FROM artists WHERE id=?", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, a->id, -1, SQLITE_STATIC);
            ok = (sqlite3_step(st) == SQLITE_DONE);
            sqlite3_finalize(st);
        }
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}

bool db_is_playlist_saved(SpotDb *db, const char *playlist_id) {
    if (!db || !playlist_id || !*playlist_id) return false;
    pthread_mutex_lock(&db->mu);
    bool found = false;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq, "SELECT 1 FROM playlists WHERE id=?", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, playlist_id, -1, SQLITE_STATIC);
        found = (sqlite3_step(st) == SQLITE_ROW);
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return found;
}

bool db_set_playlist_saved(SpotDb *db, const Playlist *p, bool saved) {
    if (!db || !p || !p->id[0]) return false;
    pthread_mutex_lock(&db->mu);
    bool ok = false;
    if (saved) {
        sqlite3_exec(db->sq, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
        sqlite3_exec(db->sq, "UPDATE playlists SET pos = pos + 1;", NULL, NULL, NULL);
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(db->sq,
                "INSERT OR REPLACE INTO playlists(pos,id,name,owner,owner_id,snapshot_id,cached_snapshot,cover_url,total_tracks,owned) "
                "VALUES(0,?,?,?,?,?,'',?,?,?)",
                -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, p->id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 2, p->name, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 3, p->owner, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 4, p->owner_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 5, p->snapshot_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 6, p->cover_url, -1, SQLITE_STATIC);
            sqlite3_bind_int(st, 7, p->total_tracks);
            sqlite3_bind_int(st, 8, p->owned ? 1 : 0);
            ok = (sqlite3_step(st) == SQLITE_DONE);
            sqlite3_finalize(st);
        }
        sqlite3_exec(db->sq, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL);
    } else {
        sqlite3_exec(db->sq, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(db->sq, "DELETE FROM playlists WHERE id=?", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, p->id, -1, SQLITE_STATIC);
            ok = (sqlite3_step(st) == SQLITE_DONE);
            sqlite3_finalize(st);
        }
        if (sqlite3_prepare_v2(db->sq, "DELETE FROM playlist_tracks WHERE playlist_id=?", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, p->id, -1, SQLITE_STATIC);
            sqlite3_step(st);
            sqlite3_finalize(st);
        }
        sqlite3_exec(db->sq, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL);
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}

bool db_rename_playlist(SpotDb *db, const char *playlist_id, const char *new_name) {
    if (!db || !playlist_id || !*playlist_id || !new_name || !*new_name) return false;
    pthread_mutex_lock(&db->mu);
    bool ok = false;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db->sq, "UPDATE playlists SET name=? WHERE id=?", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, new_name, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, playlist_id, -1, SQLITE_STATIC);
        ok = (sqlite3_step(st) == SQLITE_DONE);
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}

void db_search_local(SpotDb *db, const char *query,
                     TrackList *tracks, AlbumList *albums,
                     ArtistList *artists, PlaylistList *playlists) {
    if (tracks) track_list_free(tracks);
    if (albums) album_list_free(albums);
    if (artists) artist_list_free(artists);
    if (playlists) playlist_list_free(playlists);
    if (!db || !query || !*query) return;

    char pat[256];
    snprintf(pat, sizeof(pat), "%%%s%%", query);

    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;

    if (tracks && sqlite3_prepare_v2(db->sq,
            "SELECT id,uri,title,artist,artist_id,artist_parts,artist_ids,album,album_id,cover_url,duration_ms FROM ("
            "  SELECT id,uri,title,artist,artist_id,artist_parts,artist_ids,album,album_id,cover_url,duration_ms FROM liked_tracks "
            "  WHERE title LIKE ?1 OR artist LIKE ?1 OR album LIKE ?1 "
            "  UNION "
            "  SELECT id,uri,title,artist,artist_id,artist_parts,artist_ids,album,album_id,cover_url,duration_ms FROM playlist_tracks "
            "  WHERE title LIKE ?1 OR artist LIKE ?1 OR album LIKE ?1 "
            ") GROUP BY id LIMIT 40", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, pat, -1, SQLITE_STATIC);
        while (sqlite3_step(st) == SQLITE_ROW) {
            Track t;
            read_track_row(st, &t, false);
            track_list_push(tracks, &t);
        }
        sqlite3_finalize(st);
    }

    if (albums && sqlite3_prepare_v2(db->sq,
            "SELECT id,name,artist,artist_id,artist_parts,artist_ids,cover_url,release_date,total_tracks FROM albums "
            "WHERE name LIKE ?1 OR artist LIKE ?1 LIMIT 20", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, pat, -1, SQLITE_STATIC);
        while (sqlite3_step(st) == SQLITE_ROW) {
            Album a;
            memset(&a, 0, sizeof(a));
            col_str(st, 0, a.id, sizeof(a.id));
            col_str(st, 1, a.name, sizeof(a.name));
            col_str(st, 2, a.artist, sizeof(a.artist));
            col_str(st, 3, a.artist_id, sizeof(a.artist_id));
            col_str(st, 4, a.artist_parts, sizeof(a.artist_parts));
            col_str(st, 5, a.artist_ids, sizeof(a.artist_ids));
            col_str(st, 6, a.cover_url, sizeof(a.cover_url));
            col_str(st, 7, a.release_date, sizeof(a.release_date));
            a.total_tracks = sqlite3_column_int(st, 8);
            a.saved = true;
            album_list_push(albums, &a);
        }
        sqlite3_finalize(st);
    }

    if (artists && sqlite3_prepare_v2(db->sq,
            "SELECT id,name,cover_url FROM artists WHERE name LIKE ?1 LIMIT 20",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, pat, -1, SQLITE_STATIC);
        while (sqlite3_step(st) == SQLITE_ROW) {
            Artist a;
            memset(&a, 0, sizeof(a));
            col_str(st, 0, a.id, sizeof(a.id));
            col_str(st, 1, a.name, sizeof(a.name));
            col_str(st, 2, a.cover_url, sizeof(a.cover_url));
            a.followed = true;
            artist_list_push(artists, &a);
        }
        sqlite3_finalize(st);
    }

    if (playlists && sqlite3_prepare_v2(db->sq,
            "SELECT id,name,owner,owner_id,snapshot_id,cover_url,total_tracks,owned FROM playlists "
            "WHERE name LIKE ?1 LIMIT 20", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, pat, -1, SQLITE_STATIC);
        while (sqlite3_step(st) == SQLITE_ROW) {
            Playlist p;
            memset(&p, 0, sizeof(p));
            col_str(st, 0, p.id, sizeof(p.id));
            col_str(st, 1, p.name, sizeof(p.name));
            col_str(st, 2, p.owner, sizeof(p.owner));
            col_str(st, 3, p.owner_id, sizeof(p.owner_id));
            col_str(st, 4, p.snapshot_id, sizeof(p.snapshot_id));
            col_str(st, 5, p.cover_url, sizeof(p.cover_url));
            p.total_tracks = sqlite3_column_int(st, 6);
            p.owned = sqlite3_column_int(st, 7) != 0;
            playlist_list_push(playlists, &p);
        }
        sqlite3_finalize(st);
    }

    pthread_mutex_unlock(&db->mu);

    if (tracks) db_mark_liked_flags(db, tracks);
}

bool db_load_lyrics(SpotDb *db, const char *track_id, LyricDoc *out) {
    if (!db || !track_id || !*track_id || !out) return false;
    lyric_doc_free(out);
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    bool found = false;
    if (sqlite3_prepare_v2(db->sq,
            "SELECT source,synced,instrumental,payload,updated_at FROM lyrics WHERE track_id=?",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, track_id, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            char src[32];
            col_str(st, 0, src, sizeof(src));
            int64_t upd = sqlite3_column_int64(st, 4);
            int64_t now = (int64_t)time(NULL);
            /* Negative ("none") entries expire after 7 days so new lyrics get picked up later. */
            if (strcmp(src, "none") == 0 && upd > 0 && (now - upd) > 7 * 86400) {
                found = false;
            } else {
                str_copy(out->track_id, sizeof(out->track_id), track_id);
                str_copy(out->source, sizeof(out->source), src);
                out->synced = sqlite3_column_int(st, 1) != 0;
                out->instrumental = sqlite3_column_int(st, 2) != 0;
                const char *pay = (const char *)sqlite3_column_text(st, 3);
                if (pay) {
                    const char *p = pay;
                    while (*p) {
                        const char *nl = strchr(p, '\n');
                        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
                        const char *tab = memchr(p, '\t', llen);
                        if (tab) {
                            uint32_t ms = (uint32_t)strtoul(p, NULL, 10);
                            size_t tlen = llen - (size_t)(tab - p) - 1;
                            char line[256];
                            if (tlen >= sizeof(line)) tlen = sizeof(line) - 1;
                            memcpy(line, tab + 1, tlen);
                            line[tlen] = '\0';
                            lyric_doc_push(out, ms, line);
                        }
                        if (!nl) break;
                        p = nl + 1;
                    }
                }
                found = true;
            }
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return found;
}

bool db_save_lyrics(SpotDb *db, const LyricDoc *doc) {
    if (!db || !doc || !doc->track_id[0]) return false;
    size_t cap = 256 + doc->count * 48;
    char *buf = malloc(cap);
    if (!buf) return false;
    size_t len = 0;
    buf[0] = '\0';
    for (size_t i = 0; i < doc->count; i++) {
        size_t need = 24 + strlen(doc->lines[i].text) + 4;
        if (len + need >= cap) {
            size_t ncap = (cap + need) * 2;
            char *p = realloc(buf, ncap);
            if (!p) { free(buf); return false; }
            buf = p;
            cap = ncap;
        }
        int w = snprintf(buf + len, cap - len, "%u\t%s\n", doc->lines[i].start_ms, doc->lines[i].text);
        if (w > 0) len += (size_t)w;
    }

    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(db->sq,
            "INSERT OR REPLACE INTO lyrics(track_id,source,synced,instrumental,payload,updated_at) VALUES(?,?,?,?,?,?)",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, doc->track_id, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, doc->source, -1, SQLITE_STATIC);
        sqlite3_bind_int(st, 3, doc->synced ? 1 : 0);
        sqlite3_bind_int(st, 4, doc->instrumental ? 1 : 0);
        sqlite3_bind_text(st, 5, buf, (int)len, SQLITE_STATIC);
        sqlite3_bind_int64(st, 6, (int64_t)time(NULL));
        ok = (sqlite3_step(st) == SQLITE_DONE);
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    free(buf);
    return ok;
}
