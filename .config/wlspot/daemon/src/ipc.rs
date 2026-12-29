use crate::queue::{QueueEntry, RepeatMode, TrackMeta};
use serde::{Deserialize, Serialize};

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct DaemonSettings {
    pub bitrate: u16,        // 96 | 160 | 320
    pub normalisation: bool,
    pub cache_size_mb: u32,  // 256 | 512 | 1024 | 2048
    pub autoplay: bool,
    pub idle_exit_secs: u64, // 0 = never, 1 = immediate when paused, 600 = 10 min
}

impl Default for DaemonSettings {
    fn default() -> Self {
        Self {
            bitrate: 320,
            normalisation: true,
            cache_size_mb: 512,
            autoplay: true,
            idle_exit_secs: 600,
        }
    }
}

#[derive(Debug, Deserialize)]
#[serde(tag = "cmd", rename_all = "snake_case")]
pub enum Command {
    GetState,
    GetCacheUsage,
    SetToken {
        access_token: String,
    },
    PlayContext {
        #[serde(default)]
        context_uri: String,
        tracks: Vec<TrackMeta>,
        #[serde(default)]
        start_index: usize,
        #[serde(default)]
        random_start: bool,
    },
    PlayTrack {
        track: TrackMeta,
    },
    Play,
    Pause,
    Toggle,
    Stop,
    Next,
    Prev,
    Seek {
        position_ms: u32,
    },
    SetVolume {
        volume: u8,
    },
    SetShuffle {
        enabled: bool,
    },
    SetRepeat {
        mode: RepeatMode,
    },
    QueueAdd {
        track: TrackMeta,
    },
    QueueNext {
        track: TrackMeta,
    },
    QueueRemove {
        index: usize,
    },
    QueueJump {
        index: usize,
    },
    QueueClear,
    GetArtistProfile {
        artist_id: String,
    },
    GetSongRadio {
        seed_uri: String,
        #[serde(default)]
        seed_title: String,
    },
    GetLyrics {
        track_id: String,
    },
    UpdateSettings {
        bitrate: u16,
        normalisation: bool,
        cache_size_mb: u32,
        autoplay: bool,
        idle_exit_secs: u64,
    },
    ClearCache,
    Shutdown,
    #[serde(skip)]
    AutoplayLoaded {
        seed_uri: String,
        tracks: Vec<TrackMeta>,
    },
    #[serde(skip)]
    CacheUsageReady {
        used_mb: u32,
    },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum PlayMode {
    Stopped,
    Loading,
    Playing,
    Paused,
}

#[derive(Clone, Debug, Serialize)]
pub struct StateSnapshot {
    #[serde(rename = "type")]
    pub kind: &'static str,
    pub mode: PlayMode,
    pub connected: bool,
    pub track: Option<TrackMeta>,
    pub context_uri: String,
    pub position_ms: u32,
    pub timestamp_ms: u64,
    pub volume: u8,
    pub shuffle: bool,
    pub repeat: RepeatMode,
    pub can_next: bool,
    pub can_prev: bool,
    pub user_queue_len: usize,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub up_next: Option<Vec<QueueEntry>>,
    pub settings: DaemonSettings,
    pub cache_used_mb: u32,
    pub error: Option<String>,
}

#[derive(Clone, Debug, Serialize)]
pub struct AlbumMeta {
    pub id: String,
    pub name: String,
    pub artist: String,
    pub artist_id: String,
    pub artist_parts: String,
    pub artist_ids: String,
    pub cover_url: String,
    pub release_date: String,
    pub total_tracks: i32,
}

#[derive(Clone, Debug, Serialize)]
pub struct ArtistProfileResult {
    #[serde(rename = "type")]
    pub kind: &'static str,
    pub id: String,
    pub name: String,
    pub cover_url: String,
    pub tracks: Vec<TrackMeta>,
    pub albums: Vec<AlbumMeta>,
}

#[derive(Clone, Debug, Serialize)]
pub struct RadioResult {
    #[serde(rename = "type")]
    pub kind: &'static str,
    pub seed_uri: String,
    pub playlist_uri: String,
    pub title: String,
    pub tracks: Vec<TrackMeta>,
}

#[derive(Clone, Debug, Serialize)]
pub struct LyricsLineMeta {
    pub start_ms: u32,
    pub words: String,
}

#[derive(Clone, Debug, Serialize)]
pub struct LyricsResult {
    #[serde(rename = "type")]
    pub kind: &'static str,
    pub track_id: String,
    pub source: &'static str,
    pub ok: bool,
    pub synced: bool,
    pub lines: Vec<LyricsLineMeta>,
}
