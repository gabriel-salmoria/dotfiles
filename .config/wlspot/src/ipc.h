#ifndef WLSPOT_IPC_H
#define WLSPOT_IPC_H

#include "model.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    PMODE_STOPPED = 0,
    PMODE_LOADING,
    PMODE_PLAYING,
    PMODE_PAUSED,
} PlayerMode;

typedef enum {
    REP_OFF = 0,
    REP_CONTEXT,
    REP_TRACK,
} RepeatKind;

typedef struct {
    Track track;
    bool from_user;
} QueueItem;

typedef struct {
    uint16_t bitrate;        /* 96 | 160 | 320 */
    bool normalisation;
    uint32_t cache_size_mb;  /* 256 | 512 | 1024 | 2048 */
    bool autoplay;
    uint64_t idle_exit_secs; /* 0 = never, 1 = immediate when paused, 600 = 10m */
} DaemonSettings;

typedef enum {
    IPC_META_NONE = 0,
    IPC_META_ARTIST,
    IPC_META_RADIO,
    IPC_META_LYRICS,
    IPC_META_ERROR,
} IpcMetaKind;

typedef struct {
    IpcMetaKind kind;
    bool ok;
    char id[64];
    char uri[96];
    char title[192];
    char cover_url[160];
    char error[256];
    TrackList tracks;
    AlbumList albums;
    LyricDoc lyrics;
} IpcMetaEvent;

typedef struct {
    bool daemon_connected;
    bool spotify_connected;
    PlayerMode mode;
    bool has_track;
    Track current;
    char context_uri[96];
    uint32_t position_ms;
    uint64_t timestamp_ms; /* monotonic ms captured on receive */
    uint8_t volume;
    bool shuffle;
    RepeatKind repeat;
    bool can_next;
    bool can_prev;
    int user_queue_len;
    QueueItem *up_next;
    size_t up_next_count;
    DaemonSettings settings;
    uint32_t cache_used_mb;
    char error[256];
} PlayerState;

typedef struct DaemonIpc DaemonIpc;

DaemonIpc *ipc_create(void);
void ipc_destroy(DaemonIpc *ipc);

/* Connects to wlspot-d (auto-spawning ~/.local/bin/wlspot-d if not running). */
bool ipc_ensure_connected(DaemonIpc *ipc, bool auto_spawn);
int ipc_get_fd(const DaemonIpc *ipc);
/* Reads available lines; updates PlayerState and queues any metadata/radio events. */
bool ipc_read(DaemonIpc *ipc, PlayerState *st);
bool ipc_poll_meta(DaemonIpc *ipc, IpcMetaEvent *out);
void ipc_meta_free(IpcMetaEvent *ev);

uint32_t player_state_live_pos_ms(const PlayerState *st);
void player_state_free(PlayerState *st);

/* Commands sent to wlspot-d */
void ipc_set_token(DaemonIpc *ipc, const char *access_token);
void ipc_play_context(DaemonIpc *ipc, const char *context_uri, const TrackList *tracks, size_t start_idx);
void ipc_play_context_shuffled(DaemonIpc *ipc, const char *context_uri, const TrackList *tracks);
void ipc_play_track(DaemonIpc *ipc, const Track *track);
void ipc_cmd_simple(DaemonIpc *ipc, const char *cmd);
void ipc_seek(DaemonIpc *ipc, uint32_t pos_ms);
void ipc_set_volume(DaemonIpc *ipc, uint8_t vol_pct);
void ipc_set_shuffle(DaemonIpc *ipc, bool enabled);
void ipc_set_repeat(DaemonIpc *ipc, RepeatKind mode);
void ipc_queue_track(DaemonIpc *ipc, const Track *track, bool play_next);
void ipc_queue_index(DaemonIpc *ipc, const char *cmd, size_t index);
void ipc_get_artist_profile(DaemonIpc *ipc, const char *artist_id);
void ipc_get_song_radio(DaemonIpc *ipc, const char *seed_uri, const char *seed_title);
void ipc_get_lyrics(DaemonIpc *ipc, const char *track_id);
void ipc_update_settings(DaemonIpc *ipc, const DaemonSettings *s);
void ipc_get_cache_usage(DaemonIpc *ipc);
void ipc_clear_cache(DaemonIpc *ipc);

#endif
