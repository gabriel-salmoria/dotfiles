use crate::ipc::{Command, DaemonSettings, PlayMode, StateSnapshot};
use crate::meta;
use crate::queue::{PlayQueue, RepeatMode, SavedQueueState, TrackMeta};
use crate::sink::{SinkControl, SmoothPulseSink};
use librespot_core::{
    authentication::Credentials,
    cache::Cache,
    config::SessionConfig,
    session::Session,
    spotify_uri::SpotifyUri,
};
use librespot_playback::{
    config::{Bitrate, PlayerConfig, VolumeCtrl},
    mixer::{Mixer, MixerConfig, softmixer::SoftMixer},
    player::{Player, PlayerEvent},
};
use std::fs;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};
use tokio::sync::{Mutex, Notify, broadcast, mpsc, watch};

unsafe extern "C" {
    fn malloc_trim(pad: usize) -> i32;
}

pub fn trim_heap() {
    // SAFETY: glibc malloc_trim(0) is thread-safe and returns unused free pages to the OS.
    unsafe {
        let _ = malloc_trim(0);
    }
}

pub fn now_unix_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

pub struct SharedState {
    pub mode: PlayMode,
    pub connected: bool,
    pub position_ms: u32,
    pub timestamp_ms: u64,
    pub volume: u8,
    pub queue: PlayQueue,
    pub settings: DaemonSettings,
    pub cache_used_mb: u32,
    pub error: Option<String>,
    pub last_active: Instant,
}

impl SharedState {
    pub fn live_position_ms(&self) -> u32 {
        let dur = self
            .queue
            .current
            .as_ref()
            .map(|t| t.duration_ms)
            .unwrap_or(0);
        if self.mode == PlayMode::Playing {
            let elapsed = now_unix_ms().saturating_sub(self.timestamp_ms) as u32;
            let pos = self.position_ms.saturating_add(elapsed);
            if dur > 0 { pos.min(dur) } else { pos }
        } else {
            self.position_ms
        }
    }

    pub fn snapshot(&self, include_queue: bool) -> StateSnapshot {
        StateSnapshot {
            kind: "state",
            mode: self.mode,
            connected: self.connected,
            track: self.queue.current.clone(),
            context_uri: self.queue.context_uri.clone(),
            position_ms: self.live_position_ms(),
            timestamp_ms: now_unix_ms(),
            volume: self.volume,
            shuffle: self.queue.shuffle,
            repeat: self.queue.repeat,
            can_next: self.queue.can_next()
                || (self.settings.autoplay && self.queue.current.is_some()),
            can_prev: self.queue.can_prev(),
            user_queue_len: self.queue.user_queue.len(),
            up_next: if include_queue {
                Some(self.queue.up_next_snapshot(40))
            } else {
                None
            },
            settings: self.settings.clone(),
            cache_used_mb: self.cache_used_mb,
            error: self.error.clone(),
        }
    }
}

pub struct EngineHandle {
    pub cmd_tx: mpsc::UnboundedSender<Command>,
    pub state: Arc<Mutex<SharedState>>,
    pub events_tx: broadcast::Sender<String>,
    pub mpris_tx: broadcast::Sender<MprisSignal>,
    pub shutdown_tx: watch::Sender<bool>,
    pub idle_notify: Arc<Notify>,
}

#[derive(Clone, Debug)]
pub enum MprisSignal {
    StateChanged,
    Seeked(i64),
}

pub fn cache_root() -> PathBuf {
    if let Ok(xdg) = std::env::var("XDG_CACHE_HOME") {
        if !xdg.is_empty() {
            return PathBuf::from(xdg).join("wlspot");
        }
    }
    let home = std::env::var("HOME").unwrap_or_else(|_| "/tmp".into());
    PathBuf::from(home).join(".cache").join("wlspot")
}

fn config_path() -> PathBuf {
    if let Ok(xdg) = std::env::var("XDG_CONFIG_HOME") {
        if !xdg.is_empty() {
            return PathBuf::from(xdg).join("wlspot/config.toml");
        }
    }
    let home = std::env::var("HOME").unwrap_or_else(|_| "/tmp".into());
    PathBuf::from(home).join(".config/wlspot/config.toml")
}

pub fn load_settings() -> DaemonSettings {
    let mut s = DaemonSettings::default();
    let Ok(text) = fs::read_to_string(config_path()) else {
        return s;
    };
    for line in text.lines() {
        let l = line.trim();
        if l.is_empty() || l.starts_with('#') {
            continue;
        }
        let Some((k, v)) = l.split_once('=') else {
            continue;
        };
        let k = k.trim();
        let v = v.trim().trim_matches('"');
        match k {
            "bitrate" => {
                if let Ok(n) = v.parse::<u16>() {
                    if matches!(n, 96 | 160 | 320) {
                        s.bitrate = n;
                    }
                }
            }
            "normalisation" => {
                if let Ok(b) = v.parse::<bool>() {
                    s.normalisation = b;
                }
            }
            "cache_size_mb" => {
                if let Ok(n) = v.parse::<u32>() {
                    s.cache_size_mb = n.clamp(64, 8192);
                }
            }
            "autoplay" => {
                if let Ok(b) = v.parse::<bool>() {
                    s.autoplay = b;
                }
            }
            "idle_exit_secs" => {
                if let Ok(n) = v.parse::<u64>() {
                    s.idle_exit_secs = n;
                }
            }
            _ => {}
        }
    }
    s
}

pub fn save_settings(s: &DaemonSettings) {
    let path = config_path();
    let mut preserved = Vec::new();
    if let Ok(text) = fs::read_to_string(&path) {
        for line in text.lines() {
            let k = line.split('=').next().unwrap_or("").trim();
            if !matches!(
                k,
                "bitrate" | "normalisation" | "cache_size_mb" | "autoplay" | "idle_exit_secs"
            ) {
                preserved.push(line.to_string());
            }
        }
    }
    preserved.push(format!("bitrate = {}", s.bitrate));
    preserved.push(format!("normalisation = {}", s.normalisation));
    preserved.push(format!("cache_size_mb = {}", s.cache_size_mb));
    preserved.push(format!("autoplay = {}", s.autoplay));
    preserved.push(format!("idle_exit_secs = {}", s.idle_exit_secs));
    if let Some(p) = path.parent() {
        let _ = fs::create_dir_all(p);
    }
    let _ = fs::write(path, preserved.join("\n") + "\n");
}

fn dir_size_bytes(path: &Path) -> u64 {
    let mut total = 0u64;
    let Ok(rd) = fs::read_dir(path) else {
        return 0;
    };
    for ent in rd.flatten() {
        let p = ent.path();
        if let Ok(md) = ent.metadata() {
            if md.is_dir() {
                total += dir_size_bytes(&p);
            } else {
                total += md.len();
            }
        }
    }
    total
}

fn audio_cache_used_mb(root: &Path) -> u32 {
    let bytes = dir_size_bytes(&root.join("librespot/files"));
    ((bytes + 524_288) / 1_048_576) as u32
}

fn spawn_cache_usage_scan(root: PathBuf, cmd_tx: mpsc::UnboundedSender<Command>) {
    tokio::task::spawn_blocking(move || {
        let used_mb = audio_cache_used_mb(&root);
        let _ = cmd_tx.send(Command::CacheUsageReady { used_mb });
    });
}

fn clear_audio_cache(root: &Path) {
    let dir = root.join("librespot/files");
    if let Ok(rd) = fs::read_dir(&dir) {
        for ent in rd.flatten() {
            let p = ent.path();
            if p.is_dir() {
                let _ = fs::remove_dir_all(p);
            } else {
                let _ = fs::remove_file(p);
            }
        }
    }
}

fn load_saved_volume(root: &Path) -> u8 {
    fs::read_to_string(root.join("volume"))
        .ok()
        .and_then(|s| s.trim().parse::<u8>().ok())
        .map(|v| v.min(100))
        .unwrap_or(80)
}

fn save_volume(root: &Path, vol: u8) {
    let _ = fs::create_dir_all(root);
    let _ = fs::write(root.join("volume"), format!("{vol}\n"));
}

fn load_saved_queue_state(root: &Path) -> Option<SavedQueueState> {
    let bytes = fs::read(root.join("state.json")).ok()?;
    serde_json::from_slice(&bytes).ok()
}

fn save_queue_state(root: &Path, saved: &SavedQueueState) {
    let _ = fs::create_dir_all(root);
    let Ok(bytes) = serde_json::to_vec(saved) else {
        return;
    };
    let tmp = root.join("state.json.tmp");
    let dst = root.join("state.json");
    if fs::write(&tmp, &bytes).is_ok() {
        let _ = fs::set_permissions(&tmp, fs::Permissions::from_mode(0o600));
        let _ = fs::rename(&tmp, &dst);
    }
}

fn maybe_import_ncspot_credentials(creds_dir: &Path) {
    let dst = creds_dir.join("credentials.json");
    if dst.exists() {
        return;
    }
    let home = match std::env::var("HOME") {
        Ok(h) => h,
        Err(_) => return,
    };
    let src = PathBuf::from(home).join(".cache/ncspot/librespot/credentials.json");
    if src.exists() {
        let _ = fs::create_dir_all(creds_dir);
        if fs::copy(&src, &dst).is_ok() {
            let _ = fs::set_permissions(&dst, fs::Permissions::from_mode(0o600));
        }
    }
}

fn make_cache(root: &Path, size_mb: u32) -> Option<Cache> {
    let creds_dir = root.join("librespot");
    let audio_dir = creds_dir.join("files");
    let _ = fs::create_dir_all(&audio_dir);
    maybe_import_ncspot_credentials(&creds_dir);
    Cache::new(
        Some(creds_dir),
        None,
        Some(audio_dir),
        Some(size_mb as u64 * 1024 * 1024),
    )
    .ok()
}

fn vol_pct_to_u16(pct: u8) -> u16 {
    let p = pct.min(100) as u32;
    ((p * 65535 + 50) / 100) as u16
}

fn bitrate_from_u16(b: u16) -> Bitrate {
    match b {
        96 => Bitrate::Bitrate96,
        160 => Bitrate::Bitrate160,
        _ => Bitrate::Bitrate320,
    }
}

struct ActiveBackend {
    session: Session,
    player: Arc<Player>,
    mixer: SoftMixer,
    sink_ctrl: Arc<SinkControl>,
    ev_rx: librespot_playback::player::PlayerEventChannel,
    has_loaded_track: bool,
    suppress_pause_event: bool,
}

async fn connect_backend(
    root: &Path,
    vol_pct: u8,
    settings: &DaemonSettings,
    explicit_token: Option<&str>,
) -> Result<ActiveBackend, String> {
    let cache = make_cache(root, settings.cache_size_mb);
    let creds = if let Some(tok) = explicit_token {
        Credentials::with_access_token(tok)
    } else if let Some(c) = cache.as_ref().and_then(|c| c.credentials()) {
        c
    } else {
        return Err(
            "No librespot playback credentials found (~/.cache/wlspot/librespot/credentials.json)"
                .to_string(),
        );
    };

    let session_cfg = SessionConfig::default();
    let session = Session::new(session_cfg, cache);
    session
        .connect(creds, true)
        .await
        .map_err(|e| format!("Spotify session connect failed: {e}"))?;

    let mut mixer_cfg = MixerConfig::default();
    mixer_cfg.volume_ctrl = VolumeCtrl::Cubic(40.0);
    let mixer = SoftMixer::open(mixer_cfg).map_err(|e| format!("Mixer error: {e}"))?;
    mixer.set_volume(vol_pct_to_u16(vol_pct));

    let player_cfg = PlayerConfig {
        bitrate: bitrate_from_u16(settings.bitrate),
        gapless: true,
        normalisation: settings.normalisation,
        position_update_interval: None,
        ..PlayerConfig::default()
    };

    let sink_ctrl = SinkControl::new();
    let sink_ctrl_for_builder = sink_ctrl.clone();
    let player = Player::new(
        player_cfg,
        session.clone(),
        mixer.get_soft_volume(),
        move || Box::new(SmoothPulseSink::new("wlspot", "Spotify Playback", sink_ctrl_for_builder)),
    );
    let ev_rx = player.get_player_event_channel();

    // Warm spclient accesspoint + auth/client tokens in background so the first played
    // track doesn't pay ~500-800 ms of serial cold-start token negotiation.
    {
        let warm_sess = session.clone();
        tokio::spawn(async move {
            let _ = tokio::join!(
                warm_sess.spclient().base_url(),
                warm_sess.login5().auth_token(),
                warm_sess.spclient().client_token(),
            );
        });
    }

    Ok(ActiveBackend {
        session,
        player,
        mixer,
        sink_ctrl,
        ev_rx,
        has_loaded_track: false,
        suppress_pause_event: false,
    })
}

async fn ensure_backend(
    backend: &mut Option<ActiveBackend>,
    root: &Path,
    state: &Arc<Mutex<SharedState>>,
) -> Result<(), String> {
    let valid = backend
        .as_ref()
        .map(|b| !b.session.is_invalid())
        .unwrap_or(false);
    if valid {
        return Ok(());
    }
    if let Some(old) = backend.take() {
        old.player.stop();
        old.session.shutdown();
    }
    let (vol, cfg) = {
        let g = state.lock().await;
        (g.volume, g.settings.clone())
    };
    match connect_backend(root, vol, &cfg, None).await {
        Ok(b) => {
            *backend = Some(b);
            let mut g = state.lock().await;
            g.connected = true;
            Ok(())
        }
        Err(e) => {
            let mut g = state.lock().await;
            g.connected = false;
            g.error = Some(e.clone());
            Err(e)
        }
    }
}

async fn broadcast_state(
    state: &Arc<Mutex<SharedState>>,
    events_tx: &broadcast::Sender<String>,
    mpris_tx: &broadcast::Sender<MprisSignal>,
    idle_notify: &Arc<Notify>,
    last_queue_rev: &mut u64,
    force_queue: bool,
) {
    let snap = {
        let mut g = state.lock().await;
        let include_q = force_queue || g.queue.rev != *last_queue_rev;
        *last_queue_rev = g.queue.rev;
        let s = g.snapshot(include_q);
        g.error = None;
        s
    };
    if let Ok(line) = serde_json::to_string(&snap) {
        let _ = events_tx.send(line);
    }
    let _ = mpris_tx.send(MprisSignal::StateChanged);
    idle_notify.notify_one();
}

fn load_track_uri(
    backend: &mut ActiveBackend,
    track: &TrackMeta,
    start_playing: bool,
    pos_ms: u32,
    flush_running_sink: bool,
) -> Result<(), String> {
    let uri = SpotifyUri::from_uri(&track.uri)
        .map_err(|e| format!("Invalid Spotify URI {}: {e}", track.uri))?;
    if flush_running_sink && backend.has_loaded_track {
        // Because PlayerConfig::gapless is true, librespot leaves the audio sink open during
        // PlayerState::Loading on manual switches, letting PipeWire underrun and skipping
        // SmoothPulseSink::start() fade-in. Pausing first flushes & closes the sink cleanly
        // without touching PlayerPreload::Ready, while natural EndOfTrack stays 100% gapless.
        backend.suppress_pause_event = true;
        backend.player.pause();
    }
    backend.player.load(uri, start_playing, pos_ms);
    backend.has_loaded_track = true;
    Ok(())
}

fn maybe_preload_next(player: &Player, st: &SharedState, last_preloaded: &mut String) {
    let next_uri = if st.queue.repeat == RepeatMode::Track {
        st.queue.current.as_ref().map(|t| t.uri.clone())
    } else {
        st.queue.peek_next().map(|t| t.uri.clone())
    };
    if let Some(u) = next_uri {
        if u != *last_preloaded {
            if let Ok(sp_uri) = SpotifyUri::from_uri(&u) {
                player.preload(sp_uri);
                *last_preloaded = u;
            }
        }
    }
}

async fn persist_state_now(root: &Path, state: &Arc<Mutex<SharedState>>) {
    let saved = {
        let g = state.lock().await;
        let pos = g.live_position_ms();
        g.queue.to_saved(pos)
    };
    let root_owned = root.to_path_buf();
    let _ = tokio::task::spawn_blocking(move || save_queue_state(&root_owned, &saved)).await;
}

pub fn spawn_engine() -> EngineHandle {
    let root = cache_root();
    let init_vol = load_saved_volume(&root);
    let init_settings = load_settings();

    let mut init_queue = PlayQueue::new();
    let mut init_pos = 0u32;
    let mut init_mode = PlayMode::Stopped;
    if let Some(saved) = load_saved_queue_state(&root) {
        init_pos = saved.position_ms;
        if saved.current.is_some() {
            init_mode = PlayMode::Paused;
        }
        init_queue.restore(saved);
    }

    let state = Arc::new(Mutex::new(SharedState {
        mode: init_mode,
        connected: false,
        position_ms: init_pos,
        timestamp_ms: now_unix_ms(),
        volume: init_vol,
        queue: init_queue,
        settings: init_settings.clone(),
        cache_used_mb: 0,
        error: None,
        last_active: Instant::now(),
    }));

    let (cmd_tx, mut cmd_rx) = mpsc::unbounded_channel::<Command>();
    let (events_tx, _) = broadcast::channel::<String>(64);
    let (mpris_tx, _) = broadcast::channel::<MprisSignal>(32);
    let (shutdown_tx, mut shutdown_rx) = watch::channel(false);
    let idle_notify = Arc::new(Notify::new());

    let st = state.clone();
    let ev_bcast = events_tx.clone();
    let mp_bcast = mpris_tx.clone();
    let sd_tx = shutdown_tx.clone();
    let cmd_self_tx = cmd_tx.clone();
    let idle_n = idle_notify.clone();

    tokio::spawn(async move {
        // Compute initial audio cache size off the async runtime thread.
        spawn_cache_usage_scan(root.clone(), cmd_self_tx.clone());

        let mut last_queue_rev: u64 = 0;
        let mut backend: Option<ActiveBackend> =
            match connect_backend(&root, init_vol, &init_settings, None).await {
                Ok(b) => {
                    st.lock().await.connected = true;
                    Some(b)
                }
                Err(e) => {
                    st.lock().await.error = Some(e);
                    None
                }
            };
        broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;

        let mut consecutive_unavail: u8 = 0;
        let mut last_preloaded_uri = String::new();
        let mut early_preload_due: Option<tokio::time::Instant> = None;
        let mut vol_save_due: Option<tokio::time::Instant> = None;
        let mut pending_vol: Option<u8> = None;

        loop {
            let next_player_ev = async {
                if let Some(b) = backend.as_mut() {
                    b.ev_rx.recv().await
                } else {
                    std::future::pending::<Option<PlayerEvent>>().await
                }
            };

            let early_preload_fut = async {
                if let Some(deadline) = early_preload_due {
                    tokio::time::sleep_until(deadline).await;
                } else {
                    std::future::pending::<()>().await;
                }
            };

            let vol_save_fut = async {
                if let Some(deadline) = vol_save_due {
                    tokio::time::sleep_until(deadline).await;
                } else {
                    std::future::pending::<()>().await;
                }
            };

            tokio::select! {
                _ = shutdown_rx.changed() => {
                    if *shutdown_rx.borrow() {
                        break;
                    }
                }
                _ = early_preload_fut => {
                    early_preload_due = None;
                    if let Some(b) = backend.as_ref() {
                        let g = st.lock().await;
                        if g.mode == PlayMode::Playing {
                            maybe_preload_next(&b.player, &g, &mut last_preloaded_uri);
                        }
                    }
                }
                _ = vol_save_fut => {
                    vol_save_due = None;
                    if let Some(v) = pending_vol.take() {
                        let r = root.clone();
                        tokio::task::spawn_blocking(move || save_volume(&r, v));
                    }
                }
                maybe_cmd = cmd_rx.recv() => {
                    let Some(cmd) = maybe_cmd else { break; };
                    match cmd {
                        Command::GetState => {
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                        }
                        Command::GetCacheUsage => {
                            spawn_cache_usage_scan(root.clone(), cmd_self_tx.clone());
                        }
                        Command::CacheUsageReady { used_mb } => {
                            let changed = {
                                let mut g = st.lock().await;
                                let c = g.cache_used_mb != used_mb;
                                g.cache_used_mb = used_mb;
                                c
                            };
                            if changed {
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                            }
                        }
                        Command::Shutdown => {
                            let _ = sd_tx.send(true);
                            break;
                        }
                        Command::SetToken { access_token } => {
                            let (vol, cfg) = {
                                let g = st.lock().await;
                                (g.volume, g.settings.clone())
                            };
                            if let Some(old) = backend.take() {
                                old.player.stop();
                                old.session.shutdown();
                            }
                            match connect_backend(&root, vol, &cfg, Some(&access_token)).await {
                                Ok(b) => {
                                    backend = Some(b);
                                    let mut g = st.lock().await;
                                    g.connected = true;
                                    g.error = None;
                                }
                                Err(e) => {
                                    let mut g = st.lock().await;
                                    g.connected = false;
                                    g.error = Some(e);
                                }
                            }
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        }
                        Command::UpdateSettings { bitrate, normalisation, cache_size_mb, autoplay, idle_exit_secs } => {
                            let new_cfg = DaemonSettings {
                                bitrate: match bitrate { 96 | 160 | 320 => bitrate, _ => 320 },
                                normalisation,
                                cache_size_mb: cache_size_mb.clamp(64, 8192),
                                autoplay,
                                idle_exit_secs,
                            };
                            save_settings(&new_cfg);
                            let (need_reconnect, vol, was_playing, cur_track, cur_pos) = {
                                let mut g = st.lock().await;
                                let rc = g.settings.bitrate != new_cfg.bitrate
                                    || g.settings.normalisation != new_cfg.normalisation
                                    || g.settings.cache_size_mb != new_cfg.cache_size_mb;
                                g.settings = new_cfg.clone();
                                g.last_active = Instant::now();
                                (rc, g.volume, g.mode == PlayMode::Playing, g.queue.current.clone(), g.live_position_ms())
                            };
                            if need_reconnect {
                                if let Some(old) = backend.take() {
                                    old.player.stop();
                                    old.session.shutdown();
                                }
                                match connect_backend(&root, vol, &new_cfg, None).await {
                                    Ok(mut b) => {
                                        if let Some(t) = cur_track {
                                            let _ = load_track_uri(&mut b, &t, was_playing, cur_pos, false);
                                        }
                                        backend = Some(b);
                                        st.lock().await.connected = true;
                                    }
                                    Err(e) => {
                                        let mut g = st.lock().await;
                                        g.connected = false;
                                        g.error = Some(e);
                                    }
                                }
                                trim_heap();
                            }
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        }
                        Command::ClearCache => {
                            let r = root.clone();
                            let _ = tokio::task::spawn_blocking(move || clear_audio_cache(&r)).await;
                            st.lock().await.cache_used_mb = 0;
                            trim_heap();
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        }
                        Command::GetArtistProfile { artist_id } => {
                            if let Err(e) = ensure_backend(&mut backend, &root, &st).await {
                                let msg = serde_json::json!({"type":"error","error":e});
                                let _ = ev_bcast.send(msg.to_string());
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                continue;
                            }
                            if let Some(b) = backend.as_ref() {
                                st.lock().await.last_active = Instant::now();
                                let sess = b.session.clone();
                                let evtx = ev_bcast.clone();
                                tokio::spawn(async move {
                                    match meta::fetch_artist_profile(&sess, &artist_id).await {
                                        Ok(res) => {
                                            if let Ok(line) = serde_json::to_string(&res) {
                                                let _ = evtx.send(line);
                                            }
                                        }
                                        Err(e) => {
                                            let msg = serde_json::json!({"type":"error","error":e});
                                            let _ = evtx.send(msg.to_string());
                                        }
                                    }
                                });
                            }
                        }
                        Command::GetSongRadio { seed_uri, seed_title } => {
                            if let Err(e) = ensure_backend(&mut backend, &root, &st).await {
                                let msg = serde_json::json!({"type":"error","error":e});
                                let _ = ev_bcast.send(msg.to_string());
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                continue;
                            }
                            if let Some(b) = backend.as_ref() {
                                st.lock().await.last_active = Instant::now();
                                let sess = b.session.clone();
                                let evtx = ev_bcast.clone();
                                tokio::spawn(async move {
                                    match meta::fetch_song_radio(&sess, &seed_uri, &seed_title).await {
                                        Ok(res) => {
                                            if let Ok(line) = serde_json::to_string(&res) {
                                                let _ = evtx.send(line);
                                            }
                                        }
                                        Err(e) => {
                                            let msg = serde_json::json!({"type":"error","error":e});
                                            let _ = evtx.send(msg.to_string());
                                        }
                                    }
                                });
                            }
                        }
                        Command::GetLyrics { track_id } => {
                            if ensure_backend(&mut backend, &root, &st).await.is_ok() {
                                if let Some(b) = backend.as_ref() {
                                    let sess = b.session.clone();
                                    let evtx = ev_bcast.clone();
                                    tokio::spawn(async move {
                                        let res = meta::fetch_lyrics(&sess, &track_id).await;
                                        if let Ok(line) = serde_json::to_string(&res) {
                                            let _ = evtx.send(line);
                                        }
                                    });
                                    continue;
                                }
                            }
                            let res = crate::ipc::LyricsResult {
                                kind: "lyrics_result",
                                track_id,
                                source: "Spotify",
                                ok: false,
                                synced: false,
                                lines: Vec::new(),
                            };
                            if let Ok(line) = serde_json::to_string(&res) {
                                let _ = ev_bcast.send(line);
                            }
                        }
                        Command::AutoplayLoaded { seed_uri, tracks } => {
                            if tracks.is_empty() {
                                let mut g = st.lock().await;
                                g.mode = PlayMode::Stopped;
                                g.position_ms = 0;
                                g.timestamp_ms = now_unix_ms();
                                drop(g);
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                continue;
                            }
                            if ensure_backend(&mut backend, &root, &st).await.is_err() {
                                st.lock().await.mode = PlayMode::Stopped;
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                continue;
                            }
                            let (maybe_track, was_playing) = {
                                let mut g = st.lock().await;
                                g.error = None;
                                g.last_active = Instant::now();
                                let wp = g.mode == PlayMode::Playing;
                                (g.queue.play_context(format!("spotify:station:{seed_uri}"), tracks, 0, false), wp)
                            };
                            if let (Some(track), Some(b)) = (maybe_track, backend.as_mut()) {
                                if let Err(e) = load_track_uri(b, &track, true, 0, was_playing) {
                                    let mut g = st.lock().await;
                                    g.mode = PlayMode::Stopped;
                                    g.error = Some(e);
                                } else {
                                    let mut g = st.lock().await;
                                    g.mode = PlayMode::Loading;
                                    g.position_ms = 0;
                                    g.timestamp_ms = now_unix_ms();
                                }
                            }
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                        }
                        Command::PlayContext { context_uri, tracks, start_index, random_start } => {
                            consecutive_unavail = 0;
                            last_preloaded_uri.clear();
                            early_preload_due = None;
                            if ensure_backend(&mut backend, &root, &st).await.is_err() {
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                continue;
                            }
                            let (maybe_track, was_playing) = {
                                let mut g = st.lock().await;
                                g.error = None;
                                g.last_active = Instant::now();
                                let wp = g.mode == PlayMode::Playing;
                                (g.queue.play_context(context_uri, tracks, start_index, random_start), wp)
                            };
                            if let (Some(track), Some(b)) = (maybe_track, backend.as_mut()) {
                                if let Err(e) = load_track_uri(b, &track, true, 0, was_playing) {
                                    st.lock().await.error = Some(e);
                                } else {
                                    let mut g = st.lock().await;
                                    g.mode = PlayMode::Loading;
                                    g.position_ms = 0;
                                    g.timestamp_ms = now_unix_ms();
                                }
                            }
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                        }
                        Command::PlayTrack { track } => {
                            consecutive_unavail = 0;
                            last_preloaded_uri.clear();
                            early_preload_due = None;
                            if ensure_backend(&mut backend, &root, &st).await.is_err() {
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                continue;
                            }
                            let (t, was_playing) = {
                                let mut g = st.lock().await;
                                g.error = None;
                                g.last_active = Instant::now();
                                let wp = g.mode == PlayMode::Playing;
                                (g.queue.play_single(track), wp)
                            };
                            if let Some(b) = backend.as_mut() {
                                if let Err(e) = load_track_uri(b, &t, true, 0, was_playing) {
                                    st.lock().await.error = Some(e);
                                } else {
                                    let mut g = st.lock().await;
                                    g.mode = PlayMode::Loading;
                                    g.position_ms = 0;
                                    g.timestamp_ms = now_unix_ms();
                                }
                            }
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                        }
                        Command::Play => {
                            if ensure_backend(&mut backend, &root, &st).await.is_err() {
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                continue;
                            }
                            if let Some(b) = backend.as_mut() {
                                let (cur, mode, pos) = {
                                    let mut g = st.lock().await;
                                    g.last_active = Instant::now();
                                    (g.queue.current.clone(), g.mode, g.position_ms)
                                };
                                if let Some(t) = cur {
                                    if !b.has_loaded_track || mode == PlayMode::Stopped {
                                        let start_pos = if mode == PlayMode::Stopped { 0 } else { pos };
                                        if let Err(e) = load_track_uri(b, &t, true, start_pos, false) {
                                            st.lock().await.error = Some(e);
                                        } else {
                                            let mut g = st.lock().await;
                                            g.mode = PlayMode::Loading;
                                            g.timestamp_ms = now_unix_ms();
                                        }
                                        broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                    } else {
                                        b.player.play();
                                    }
                                }
                            }
                        }
                        Command::Pause => {
                            early_preload_due = None;
                            if let Some(b) = backend.as_mut() {
                                b.suppress_pause_event = false;
                                let mut g = st.lock().await;
                                g.position_ms = g.live_position_ms();
                                g.timestamp_ms = now_unix_ms();
                                g.last_active = Instant::now();
                                if b.has_loaded_track {
                                    b.player.pause();
                                } else {
                                    g.mode = PlayMode::Paused;
                                }
                            }
                        }
                        Command::Toggle => {
                            if ensure_backend(&mut backend, &root, &st).await.is_err() {
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                continue;
                            }
                            if let Some(b) = backend.as_mut() {
                                let (mode, cur, pos) = {
                                    let g = st.lock().await;
                                    (g.mode, g.queue.current.clone(), g.position_ms)
                                };
                                match mode {
                                    PlayMode::Playing | PlayMode::Loading => {
                                        early_preload_due = None;
                                        b.suppress_pause_event = false;
                                        let mut g = st.lock().await;
                                        g.position_ms = g.live_position_ms();
                                        g.timestamp_ms = now_unix_ms();
                                        g.last_active = Instant::now();
                                        b.player.pause();
                                    }
                                    PlayMode::Paused => {
                                        st.lock().await.last_active = Instant::now();
                                        if !b.has_loaded_track {
                                            if let Some(t) = cur {
                                                if let Err(e) = load_track_uri(b, &t, true, pos, false) {
                                                    st.lock().await.error = Some(e);
                                                } else {
                                                    let mut g = st.lock().await;
                                                    g.mode = PlayMode::Loading;
                                                    g.timestamp_ms = now_unix_ms();
                                                }
                                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                            }
                                        } else {
                                            b.player.play();
                                        }
                                    }
                                    PlayMode::Stopped => {
                                        if let Some(t) = cur {
                                            st.lock().await.last_active = Instant::now();
                                            if let Err(e) = load_track_uri(b, &t, true, 0, false) {
                                                st.lock().await.error = Some(e);
                                            } else {
                                                let mut g = st.lock().await;
                                                g.mode = PlayMode::Loading;
                                                g.position_ms = 0;
                                                g.timestamp_ms = now_unix_ms();
                                            }
                                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                        }
                                    }
                                }
                            }
                        }
                        Command::Stop => {
                            early_preload_due = None;
                            if let Some(b) = backend.as_mut() {
                                b.suppress_pause_event = false;
                                b.player.stop();
                                b.has_loaded_track = false;
                            }
                            let mut g = st.lock().await;
                            g.mode = PlayMode::Stopped;
                            g.position_ms = 0;
                            g.timestamp_ms = now_unix_ms();
                            g.last_active = Instant::now();
                            drop(g);
                            persist_state_now(&root, &st).await;
                            trim_heap();
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        }
                        Command::Next => {
                            last_preloaded_uri.clear();
                            early_preload_due = None;
                            if ensure_backend(&mut backend, &root, &st).await.is_err() {
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                continue;
                            }
                            let (next, autoplay_seed, recent_uris, was_playing) = {
                                let mut g = st.lock().await;
                                g.last_active = Instant::now();
                                let wp = g.mode == PlayMode::Playing;
                                let cur_uri = g.queue.current.as_ref().map(|t| t.uri.clone());
                                let nxt = g.queue.advance(true);
                                if nxt.is_none() && g.settings.autoplay {
                                    let rec: Vec<String> = g.queue.history.iter().rev().take(5).map(|t| t.uri.clone()).collect();
                                    (None, cur_uri, rec, wp)
                                } else {
                                    (nxt, None, Vec::new(), wp)
                                }
                            };
                            if let (Some(t), Some(b)) = (next, backend.as_mut()) {
                                if let Err(e) = load_track_uri(b, &t, true, 0, was_playing) {
                                    st.lock().await.error = Some(e);
                                } else {
                                    let mut g = st.lock().await;
                                    g.mode = PlayMode::Loading;
                                    g.position_ms = 0;
                                    g.timestamp_ms = now_unix_ms();
                                }
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                            } else if let (Some(seed), Some(b)) = (autoplay_seed, backend.as_ref()) {
                                {
                                    let mut g = st.lock().await;
                                    g.mode = PlayMode::Loading;
                                    g.timestamp_ms = now_unix_ms();
                                }
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                let sess = b.session.clone();
                                let tx = cmd_self_tx.clone();
                                tokio::spawn(async move {
                                    let tracks = meta::fetch_autoplay_tracks(&sess, &seed, &recent_uris).await;
                                    let _ = tx.send(Command::AutoplayLoaded { seed_uri: seed, tracks });
                                });
                            }
                        }
                        Command::Prev => {
                            last_preloaded_uri.clear();
                            early_preload_due = None;
                            if ensure_backend(&mut backend, &root, &st).await.is_err() {
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                continue;
                            }
                            let pos = st.lock().await.live_position_ms();
                            if pos > 3000 {
                                if let Some(b) = backend.as_mut() {
                                    if b.has_loaded_track {
                                        b.sink_ctrl.request_flush();
                                        b.player.seek(0);
                                    }
                                }
                                let mut g = st.lock().await;
                                g.position_ms = 0;
                                g.timestamp_ms = now_unix_ms();
                                g.last_active = Instant::now();
                                drop(g);
                                let _ = mp_bcast.send(MprisSignal::Seeked(0));
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                            } else {
                                let (prev, was_playing) = {
                                    let mut g = st.lock().await;
                                    g.last_active = Instant::now();
                                    let wp = g.mode == PlayMode::Playing;
                                    (g.queue.previous(), wp)
                                };
                                if let (Some(t), Some(b)) = (prev, backend.as_mut()) {
                                    if let Err(e) = load_track_uri(b, &t, true, 0, was_playing) {
                                        st.lock().await.error = Some(e);
                                    } else {
                                        let mut g = st.lock().await;
                                        g.mode = PlayMode::Loading;
                                        g.position_ms = 0;
                                        g.timestamp_ms = now_unix_ms();
                                    }
                                    broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                                }
                            }
                        }
                        Command::Seek { position_ms } => {
                            let clamped = {
                                let mut g = st.lock().await;
                                let dur = g.queue.current.as_ref().map(|t| t.duration_ms).unwrap_or(u32::MAX);
                                let c = position_ms.min(dur);
                                g.position_ms = c;
                                g.timestamp_ms = now_unix_ms();
                                g.last_active = Instant::now();
                                c
                            };
                            if let Some(b) = backend.as_ref() {
                                if b.has_loaded_track {
                                    b.sink_ctrl.request_flush();
                                    b.player.seek(clamped);
                                }
                            }
                            let _ = mp_bcast.send(MprisSignal::Seeked(clamped as i64 * 1000));
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        }
                        Command::SetVolume { volume } => {
                            let v = volume.min(100);
                            if let Some(b) = backend.as_ref() {
                                b.mixer.set_volume(vol_pct_to_u16(v));
                            }
                            let changed = {
                                let mut g = st.lock().await;
                                let c = g.volume != v;
                                g.volume = v;
                                g.last_active = Instant::now();
                                c
                            };
                            if changed {
                                pending_vol = Some(v);
                                vol_save_due = Some(tokio::time::Instant::now() + Duration::from_millis(500));
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                            }
                        }
                        Command::SetShuffle { enabled } => {
                            last_preloaded_uri.clear();
                            let is_playing = {
                                let mut g = st.lock().await;
                                g.queue.set_shuffle(enabled);
                                g.last_active = Instant::now();
                                g.mode == PlayMode::Playing
                            };
                            if is_playing {
                                early_preload_due = Some(tokio::time::Instant::now() + Duration::from_millis(1500));
                            }
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                        }
                        Command::SetRepeat { mode } => {
                            last_preloaded_uri.clear();
                            let is_playing = {
                                let mut g = st.lock().await;
                                g.queue.set_repeat(mode);
                                g.last_active = Instant::now();
                                g.mode == PlayMode::Playing
                            };
                            if is_playing {
                                early_preload_due = Some(tokio::time::Instant::now() + Duration::from_millis(1500));
                            }
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                        }
                        Command::QueueAdd { track } => {
                            {
                                let mut g = st.lock().await;
                                g.queue.queue_add(track);
                                g.last_active = Instant::now();
                            }
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                        }
                        Command::QueueNext { track } => {
                            last_preloaded_uri.clear();
                            let is_playing = {
                                let mut g = st.lock().await;
                                g.queue.queue_next(track);
                                g.last_active = Instant::now();
                                g.mode == PlayMode::Playing
                            };
                            if is_playing {
                                early_preload_due = Some(tokio::time::Instant::now() + Duration::from_millis(1500));
                            }
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                        }
                        Command::QueueRemove { index } => {
                            last_preloaded_uri.clear();
                            let (removed, is_playing) = {
                                let mut g = st.lock().await;
                                g.last_active = Instant::now();
                                (g.queue.remove_up_next(index), g.mode == PlayMode::Playing)
                            };
                            if removed {
                                if is_playing {
                                    early_preload_due = Some(tokio::time::Instant::now() + Duration::from_millis(1500));
                                }
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                            }
                        }
                        Command::QueueJump { index } => {
                            last_preloaded_uri.clear();
                            early_preload_due = None;
                            if ensure_backend(&mut backend, &root, &st).await.is_err() {
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                continue;
                            }
                            let (target, was_playing) = {
                                let mut g = st.lock().await;
                                g.last_active = Instant::now();
                                let wp = g.mode == PlayMode::Playing;
                                (g.queue.jump_up_next(index), wp)
                            };
                            if let (Some(t), Some(b)) = (target, backend.as_mut()) {
                                if let Err(e) = load_track_uri(b, &t, true, 0, was_playing) {
                                    st.lock().await.error = Some(e);
                                } else {
                                    let mut g = st.lock().await;
                                    g.mode = PlayMode::Loading;
                                    g.position_ms = 0;
                                    g.timestamp_ms = now_unix_ms();
                                }
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                            }
                        }
                        Command::QueueClear => {
                            last_preloaded_uri.clear();
                            let is_playing = {
                                let mut g = st.lock().await;
                                g.queue.queue_clear();
                                g.last_active = Instant::now();
                                g.mode == PlayMode::Playing
                            };
                            if is_playing {
                                early_preload_due = Some(tokio::time::Instant::now() + Duration::from_millis(1500));
                            }
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                        }
                    }
                }
                maybe_ev = next_player_ev => {
                    let Some(ev) = maybe_ev else {
                        backend = None;
                        let mut g = st.lock().await;
                        g.connected = false;
                        g.mode = PlayMode::Stopped;
                        drop(g);
                        broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        continue;
                    };
                    match ev {
                        PlayerEvent::Loading { position_ms, .. } => {
                            let mut g = st.lock().await;
                            g.mode = PlayMode::Loading;
                            g.position_ms = position_ms;
                            g.timestamp_ms = now_unix_ms();
                            g.last_active = Instant::now();
                            drop(g);
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        }
                        PlayerEvent::Playing { position_ms, .. } => {
                            if let Some(b) = backend.as_mut() {
                                b.suppress_pause_event = false;
                            }
                            consecutive_unavail = 0;
                            early_preload_due = Some(tokio::time::Instant::now() + Duration::from_secs(3));
                            let mut g = st.lock().await;
                            g.mode = PlayMode::Playing;
                            g.position_ms = position_ms;
                            g.timestamp_ms = now_unix_ms();
                            g.error = None;
                            g.last_active = Instant::now();
                            drop(g);
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        }
                        PlayerEvent::Paused { position_ms, .. } => {
                            if backend
                                .as_mut()
                                .map(|b| std::mem::take(&mut b.suppress_pause_event))
                                .unwrap_or(false)
                            {
                                continue;
                            }
                            early_preload_due = None;
                            let mut g = st.lock().await;
                            g.mode = PlayMode::Paused;
                            g.position_ms = position_ms;
                            g.timestamp_ms = now_unix_ms();
                            g.last_active = Instant::now();
                            drop(g);
                            persist_state_now(&root, &st).await;
                            trim_heap();
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        }
                        PlayerEvent::Stopped { .. } => {
                            if let Some(b) = backend.as_mut() {
                                b.suppress_pause_event = false;
                            }
                            early_preload_due = None;
                            let mut g = st.lock().await;
                            g.mode = PlayMode::Stopped;
                            g.position_ms = 0;
                            g.timestamp_ms = now_unix_ms();
                            g.last_active = Instant::now();
                            drop(g);
                            persist_state_now(&root, &st).await;
                            trim_heap();
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        }
                        PlayerEvent::Seeked { position_ms, .. }
                        | PlayerEvent::PositionCorrection { position_ms, .. } => {
                            let mut g = st.lock().await;
                            g.position_ms = position_ms;
                            g.timestamp_ms = now_unix_ms();
                            drop(g);
                            let _ = mp_bcast.send(MprisSignal::Seeked(position_ms as i64 * 1000));
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        }
                        PlayerEvent::TimeToPreloadNextTrack { .. } => {
                            if let Some(b) = backend.as_ref() {
                                let g = st.lock().await;
                                maybe_preload_next(&b.player, &g, &mut last_preloaded_uri);
                            }
                        }
                        PlayerEvent::EndOfTrack { .. } => {
                            last_preloaded_uri.clear();
                            early_preload_due = None;
                            let (next, autoplay_seed, recent_uris) = {
                                let mut g = st.lock().await;
                                g.last_active = Instant::now();
                                let cur_uri = g.queue.current.as_ref().map(|t| t.uri.clone());
                                let nxt = g.queue.advance(false);
                                if nxt.is_none() && g.settings.autoplay {
                                    let rec: Vec<String> = g.queue.history.iter().rev().take(5).map(|t| t.uri.clone()).collect();
                                    (None, cur_uri, rec)
                                } else {
                                    (nxt, None, Vec::new())
                                }
                            };
                            if let (Some(t), Some(b)) = (next, backend.as_mut()) {
                                if let Err(e) = load_track_uri(b, &t, true, 0, false) {
                                    st.lock().await.error = Some(e);
                                } else {
                                    let mut g = st.lock().await;
                                    g.mode = PlayMode::Loading;
                                    g.position_ms = 0;
                                    g.timestamp_ms = now_unix_ms();
                                }
                            } else if let (Some(seed), Some(b)) = (autoplay_seed, backend.as_ref()) {
                                {
                                    let mut g = st.lock().await;
                                    g.mode = PlayMode::Loading;
                                    g.timestamp_ms = now_unix_ms();
                                }
                                let sess = b.session.clone();
                                let tx = cmd_self_tx.clone();
                                tokio::spawn(async move {
                                    let tracks = meta::fetch_autoplay_tracks(&sess, &seed, &recent_uris).await;
                                    let _ = tx.send(Command::AutoplayLoaded { seed_uri: seed, tracks });
                                });
                            } else {
                                let mut g = st.lock().await;
                                g.mode = PlayMode::Stopped;
                                g.position_ms = 0;
                                g.timestamp_ms = now_unix_ms();
                            }
                            trim_heap();
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                        }
                        PlayerEvent::Unavailable { track_id, .. } => {
                            if let Some(b) = backend.as_mut() {
                                b.suppress_pause_event = false;
                            }
                            consecutive_unavail = consecutive_unavail.saturating_add(1);
                            if consecutive_unavail >= 3 {
                                let mut g = st.lock().await;
                                g.mode = PlayMode::Stopped;
                                g.error = Some("Tracks unavailable — Spotify playback session rejected".to_string());
                                drop(g);
                                broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                                continue;
                            }
                            let next = {
                                let mut g = st.lock().await;
                                g.error = Some(format!("Track unavailable: {}", track_id));
                                g.queue.advance(false)
                            };
                            if let (Some(t), Some(b)) = (next, backend.as_mut()) {
                                let _ = load_track_uri(b, &t, true, 0, false);
                            } else {
                                st.lock().await.mode = PlayMode::Stopped;
                            }
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, true).await;
                        }
                        PlayerEvent::SessionDisconnected { .. } => {
                            st.lock().await.connected = false;
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        }
                        PlayerEvent::SessionConnected { .. } => {
                            st.lock().await.connected = true;
                            broadcast_state(&st, &ev_bcast, &mp_bcast, &idle_n, &mut last_queue_rev, false).await;
                        }
                        _ => {}
                    }
                }
            }
        }

        // Flush pending debounced volume and current queue/position state on clean shutdown.
        if let Some(v) = pending_vol.take() {
            save_volume(&root, v);
        }
        persist_state_now(&root, &st).await;

        if let Some(b) = backend.take() {
            b.player.stop();
            b.session.shutdown();
        }
    });

    EngineHandle {
        cmd_tx,
        state,
        events_tx,
        mpris_tx,
        shutdown_tx,
        idle_notify,
    }
}
