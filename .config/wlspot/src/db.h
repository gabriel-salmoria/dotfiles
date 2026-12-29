#ifndef WLSPOT_DB_H
#define WLSPOT_DB_H

#include "model.h"
#include <stdbool.h>
#include <stddef.h>

typedef struct SpotDb SpotDb;

SpotDb *db_open(void);
void db_close(SpotDb *db);

bool db_get_meta(SpotDb *db, const char *key, char *out, size_t out_sz);
bool db_set_meta(SpotDb *db, const char *key, const char *val);

/* Bulk replace cached library tables inside a transaction. */
bool db_replace_liked(SpotDb *db, const TrackList *tracks);
bool db_replace_albums(SpotDb *db, const AlbumList *albums);
bool db_replace_artists(SpotDb *db, const ArtistList *artists);
bool db_replace_playlists(SpotDb *db, const PlaylistList *pls);
bool db_replace_playlist_tracks(SpotDb *db, const char *playlist_id,
                                const char *snapshot_id, const TrackList *tracks);
bool db_replace_recent(SpotDb *db, const TrackList *tracks);

/* Fast reads from local SQLite cache. */
bool db_load_liked(SpotDb *db, TrackList *out);
bool db_load_albums(SpotDb *db, AlbumList *out);
bool db_load_artists(SpotDb *db, ArtistList *out);
bool db_load_playlists(SpotDb *db, PlaylistList *out);
bool db_load_playlist_tracks(SpotDb *db, const char *playlist_id, TrackList *out);
bool db_load_recent(SpotDb *db, TrackList *out);

bool db_playlist_needs_sync(SpotDb *db, const char *playlist_id, const char *remote_snapshot);
bool db_invalidate_playlist(SpotDb *db, const char *playlist_id);

bool db_is_liked(SpotDb *db, const char *track_id);
void db_mark_liked_flags(SpotDb *db, TrackList *tracks);
bool db_set_track_liked(SpotDb *db, const Track *t, bool liked);

bool db_is_album_saved(SpotDb *db, const char *album_id);
bool db_set_album_saved(SpotDb *db, const Album *a, bool saved);

bool db_is_artist_followed(SpotDb *db, const char *artist_id);
bool db_set_artist_followed(SpotDb *db, const Artist *a, bool followed);

bool db_is_playlist_saved(SpotDb *db, const char *playlist_id);
bool db_set_playlist_saved(SpotDb *db, const Playlist *p, bool saved);
bool db_rename_playlist(SpotDb *db, const char *playlist_id, const char *new_name);

/* Instant local library search (zero network). */
void db_search_local(SpotDb *db, const char *query,
                     TrackList *tracks, AlbumList *albums,
                     ArtistList *artists, PlaylistList *playlists);

/* Persistent local lyrics cache keyed by Spotify track_id. */
bool db_load_lyrics(SpotDb *db, const char *track_id, LyricDoc *out);
bool db_save_lyrics(SpotDb *db, const LyricDoc *doc);

#endif
