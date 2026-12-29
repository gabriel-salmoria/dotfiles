#ifndef WLSPOT_API_H
#define WLSPOT_API_H

#include "auth.h"
#include "db.h"
#include "model.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct ApiClient ApiClient;

typedef enum {
    API_EV_NONE = 0,
    API_EV_SYNC_PROGRESS,
    API_EV_LIBRARY_SYNCED,
    API_EV_PLAYLIST_TRACKS,
    API_EV_ALBUM_DETAIL,
    API_EV_ALBUM_PLAY,
    API_EV_ARTIST_DETAIL,
    API_EV_SEARCH_RESULTS,
    API_EV_PLAYLIST_CREATED,
    API_EV_PLAYLIST_RENAMED,
    API_EV_LIKE_UPDATED,
    API_EV_ALBUM_SAVED_UPDATED,
    API_EV_ARTIST_FOLLOW_UPDATED,
    API_EV_PLAYLIST_FOLLOW_UPDATED,
    API_EV_PLAYLIST_MODIFIED,
    API_EV_LYRICS,
    API_EV_AUTH_DONE,
    API_EV_ERROR,
} ApiEventKind;

typedef struct {
    ApiEventKind kind;
    char id[64];
    char title[192];
    char message[256];
    bool ok;
    bool flag;
    int offset;
    bool has_more;
    Album album;
    Artist artist;
    Playlist playlist;
    TrackList tracks;
    AlbumList albums;
    ArtistList artists;
    PlaylistList playlists;
    LyricDoc lyrics;
} ApiEvent;

ApiClient *api_create(Auth *auth, SpotDb *db);
void api_destroy(ApiClient *api);

/* Eventfd readable when at least one ApiEvent is queued; call api_poll_event(). */
int api_get_fd(const ApiClient *api);
bool api_poll_event(ApiClient *api, ApiEvent *out);
void api_event_free(ApiEvent *ev);
bool api_is_busy(const ApiClient *api);

/* Async requests (thread-safe, non-blocking). */
void api_sync_library(ApiClient *api, bool force_full);
void api_fetch_playlist_tracks(ApiClient *api, const char *playlist_id, const char *snapshot_id, bool force);
void api_fetch_album(ApiClient *api, const char *album_id);
void api_fetch_album_play(ApiClient *api, const char *album_id);
void api_fetch_artist(ApiClient *api, const char *artist_id);
void api_search(ApiClient *api, const char *query, int offset);
void api_toggle_like(ApiClient *api, const Track *track, bool save);
void api_toggle_save_album(ApiClient *api, const Album *album, bool save);
void api_toggle_follow_artist(ApiClient *api, const Artist *artist, bool follow);
void api_toggle_follow_playlist(ApiClient *api, const Playlist *playlist, bool follow);
void api_add_to_playlist(ApiClient *api, const char *playlist_id, const char *track_uri);
void api_remove_from_playlist(ApiClient *api, const char *playlist_id, const char *track_uri);
void api_create_playlist(ApiClient *api, const char *name);
void api_rename_playlist(ApiClient *api, const char *playlist_id, const char *name);
void api_fetch_lyrics(ApiClient *api, const Track *track);
void api_start_login(ApiClient *api);

#endif
