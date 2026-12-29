use crate::ipc::{Command, PlayMode};
use crate::player::{MprisSignal, SharedState};
use crate::queue::RepeatMode;
use std::collections::HashMap;
use std::num::NonZeroUsize;
use std::pin::Pin;
use std::sync::Arc;
use tokio::sync::{Mutex, broadcast, mpsc, watch};
use zbus::export::futures_core::Stream;
use zbus::interface;
use zbus::object_server::SignalEmitter;
use zbus::{MatchRule, MessageStream, ObjectPath, OwnedVariant, Variant};

struct MprisRoot {
    cmd_tx: mpsc::UnboundedSender<Command>,
}

#[interface(name = "org.mpris.MediaPlayer2")]
impl MprisRoot {
    fn raise(&self) {
        std::thread::spawn(crate::tray::open_or_focus_wlspot);
    }

    fn quit(&self) {
        let _ = self.cmd_tx.send(Command::Shutdown);
    }

    #[zbus(property)]
    fn can_quit(&self) -> bool {
        true
    }

    #[zbus(property)]
    fn can_raise(&self) -> bool {
        true
    }

    #[zbus(property)]
    fn has_track_list(&self) -> bool {
        false
    }

    #[zbus(property)]
    fn identity(&self) -> &str {
        "wlspot"
    }

    #[zbus(property)]
    fn desktop_entry(&self) -> &str {
        "wlspot"
    }

    #[zbus(property)]
    fn supported_uri_schemes(&self) -> Vec<&str> {
        vec!["spotify"]
    }

    #[zbus(property)]
    fn supported_mime_types(&self) -> Vec<&str> {
        Vec::new()
    }
}

struct MprisPlayer {
    state: Arc<Mutex<SharedState>>,
    cmd_tx: mpsc::UnboundedSender<Command>,
}

fn build_metadata(st: &SharedState) -> HashMap<String, OwnedVariant> {
    let mut map: HashMap<String, OwnedVariant> = HashMap::new();
    let Some(t) = st.queue.current.as_ref() else {
        return map;
    };
    let clean_id: String = t
        .uri
        .chars()
        .map(|c| if c.is_ascii_alphanumeric() { c } else { '_' })
        .collect();
    let path_str = format!("/org/wlspot/track/{clean_id}");
    if let Ok(op) = ObjectPath::try_from(path_str) {
        if let Ok(v) = OwnedVariant::try_from(Variant::ObjectPath(op)) {
            map.insert("mpris:trackid".into(), v);
        }
    }
    if let Ok(v) = OwnedVariant::try_from(Variant::I64(t.duration_ms as i64 * 1000)) {
        map.insert("mpris:length".into(), v);
    }
    if !t.cover_url.is_empty() {
        if let Ok(v) = OwnedVariant::try_from(Variant::from(t.cover_url.as_str())) {
            map.insert("mpris:artUrl".into(), v);
        }
    }
    if let Ok(v) = OwnedVariant::try_from(Variant::from(t.title.as_str())) {
        map.insert("xesam:title".into(), v);
    }
    if !t.album.is_empty() {
        if let Ok(v) = OwnedVariant::try_from(Variant::from(t.album.as_str())) {
            map.insert("xesam:album".into(), v);
        }
    }
    let artists: Vec<String> = if !t.artist_parts.is_empty() {
        t.artist_parts
            .split('|')
            .filter(|s| !s.is_empty())
            .map(|s| s.to_string())
            .collect()
    } else if !t.artist.is_empty() {
        vec![t.artist.clone()]
    } else {
        Vec::new()
    };
    if let Ok(v) = OwnedVariant::try_from(Variant::from(artists)) {
        map.insert("xesam:artist".into(), v);
    }
    map
}

#[interface(name = "org.mpris.MediaPlayer2.Player")]
impl MprisPlayer {
    fn next(&self) {
        let _ = self.cmd_tx.send(Command::Next);
    }

    fn previous(&self) {
        let _ = self.cmd_tx.send(Command::Prev);
    }

    fn pause(&self) {
        let _ = self.cmd_tx.send(Command::Pause);
    }

    fn play_pause(&self) {
        let _ = self.cmd_tx.send(Command::Toggle);
    }

    fn stop(&self) {
        let _ = self.cmd_tx.send(Command::Stop);
    }

    fn play(&self) {
        let _ = self.cmd_tx.send(Command::Play);
    }

    async fn seek(&self, offset: i64) {
        let cur = self.state.lock().await.live_position_ms() as i64;
        let next = (cur + offset / 1000).max(0) as u32;
        let _ = self.cmd_tx.send(Command::Seek { position_ms: next });
    }

    fn set_position(&self, _track_id: ObjectPath<'_>, position: i64) {
        let pos_ms = (position.max(0) / 1000) as u32;
        let _ = self.cmd_tx.send(Command::Seek { position_ms: pos_ms });
    }

    fn open_uri(&self, _uri: &str) {}

    #[zbus(signal)]
    async fn seeked(emitter: &SignalEmitter<'_>, position: i64) -> zbus::Result<()>;

    #[zbus(property)]
    async fn playback_status(&self) -> String {
        match self.state.lock().await.mode {
            PlayMode::Playing | PlayMode::Loading => "Playing".to_string(),
            PlayMode::Paused => "Paused".to_string(),
            PlayMode::Stopped => "Stopped".to_string(),
        }
    }

    #[zbus(property)]
    async fn loop_status(&self) -> String {
        match self.state.lock().await.queue.repeat {
            RepeatMode::Off => "None".to_string(),
            RepeatMode::Context => "Playlist".to_string(),
            RepeatMode::Track => "Track".to_string(),
        }
    }

    #[zbus(property)]
    fn set_loop_status(&self, status: &str) {
        let mode = match status {
            "Track" => RepeatMode::Track,
            "Playlist" => RepeatMode::Context,
            _ => RepeatMode::Off,
        };
        let _ = self.cmd_tx.send(Command::SetRepeat { mode });
    }

    #[zbus(property)]
    fn rate(&self) -> f64 {
        1.0
    }

    #[zbus(property)]
    fn set_rate(&self, _rate: f64) {}

    #[zbus(property)]
    async fn shuffle(&self) -> bool {
        self.state.lock().await.queue.shuffle
    }

    #[zbus(property)]
    fn set_shuffle(&self, enabled: bool) {
        let _ = self.cmd_tx.send(Command::SetShuffle { enabled });
    }

    #[zbus(property)]
    async fn metadata(&self) -> HashMap<String, OwnedVariant> {
        let g = self.state.lock().await;
        build_metadata(&g)
    }

    #[zbus(property)]
    async fn volume(&self) -> f64 {
        self.state.lock().await.volume as f64 / 100.0
    }

    #[zbus(property)]
    fn set_volume(&self, volume: f64) {
        let pct = (volume.clamp(0.0, 1.0) * 100.0).round() as u8;
        let _ = self.cmd_tx.send(Command::SetVolume { volume: pct });
    }

    #[zbus(property)]
    async fn position(&self) -> i64 {
        self.state.lock().await.live_position_ms() as i64 * 1000
    }

    #[zbus(property)]
    fn minimum_rate(&self) -> f64 {
        1.0
    }

    #[zbus(property)]
    fn maximum_rate(&self) -> f64 {
        1.0
    }

    #[zbus(property)]
    async fn can_go_next(&self) -> bool {
        let g = self.state.lock().await;
        g.queue.can_next() || (g.settings.autoplay && g.queue.current.is_some())
    }

    #[zbus(property)]
    async fn can_go_previous(&self) -> bool {
        self.state.lock().await.queue.can_prev()
    }

    #[zbus(property)]
    fn can_play(&self) -> bool {
        true
    }

    #[zbus(property)]
    fn can_pause(&self) -> bool {
        true
    }

    #[zbus(property)]
    fn can_seek(&self) -> bool {
        true
    }

    #[zbus(property)]
    fn can_control(&self) -> bool {
        true
    }
}

#[derive(Default, PartialEq, Eq)]
struct EmittedMpris {
    status: u8,
    track_uri: String,
    volume: u8,
    shuffle: bool,
    repeat: RepeatMode,
    can_next: bool,
    can_prev: bool,
}

fn capture_emitted(g: &SharedState) -> EmittedMpris {
    let status = match g.mode {
        PlayMode::Playing | PlayMode::Loading => 2,
        PlayMode::Paused => 1,
        PlayMode::Stopped => 0,
    };
    EmittedMpris {
        status,
        track_uri: g
            .queue
            .current
            .as_ref()
            .map(|t| t.uri.clone())
            .unwrap_or_default(),
        volume: g.volume,
        shuffle: g.queue.shuffle,
        repeat: g.queue.repeat,
        can_next: g.queue.can_next() || (g.settings.autoplay && g.queue.current.is_some()),
        can_prev: g.queue.can_prev(),
    }
}

pub fn spawn_mpris(
    state: Arc<Mutex<SharedState>>,
    cmd_tx: mpsc::UnboundedSender<Command>,
    mut mpris_rx: broadcast::Receiver<MprisSignal>,
    mut shutdown_rx: watch::Receiver<bool>,
) {
    tokio::spawn(async move {
        let root = MprisRoot {
            cmd_tx: cmd_tx.clone(),
        };
        let player = MprisPlayer {
            state: state.clone(),
            cmd_tx: cmd_tx.clone(),
        };
        let tray_item = crate::tray::TrayItem::new();
        let tray_menu = crate::tray::TrayMenu::new(state.clone(), cmd_tx);
        let conn = match zbus::connection::Builder::session()
            .name("org.mpris.MediaPlayer2.wlspot")
            .serve_at("/org/mpris/MediaPlayer2", root)
            .serve_at("/org/mpris/MediaPlayer2", player)
            .serve_at("/StatusNotifierItem", tray_item)
            .serve_at("/MenuBar", tray_menu)
            .build()
            .await
        {
            Ok(c) => c,
            Err(e) => {
                eprintln!("wlspot-d: mpris D-Bus init failed: {e}");
                return;
            }
        };

        crate::tray::register_with_watcher(&conn).await;

        // Re-register tray icon automatically if StatusNotifierWatcher (wlbar) restarts.
        let mut sni_stream: Option<MessageStream> = if let Ok(rule) = MatchRule::try_from(
            "type='signal',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.kde.StatusNotifierWatcher'",
        ) {
            MessageStream::for_match_rule(rule, &conn, NonZeroUsize::new(8))
                .await
                .ok()
        } else {
            None
        };

        let iface_ref = match conn
            .object_server()
            .interface::<_, MprisPlayer>("/org/mpris/MediaPlayer2")
            .await
        {
            Ok(r) => r,
            Err(_) => return,
        };

        let mut last = {
            let g = state.lock().await;
            capture_emitted(&g)
        };

        loop {
            let next_sni = async {
                if let Some(s) = sni_stream.as_mut() {
                    std::future::poll_fn(|cx| Pin::new(&mut *s).poll_next(cx)).await
                } else {
                    std::future::pending().await
                }
            };

            tokio::select! {
                _ = shutdown_rx.changed() => {
                    if *shutdown_rx.borrow() {
                        break;
                    }
                }
                maybe_msg = next_sni => {
                    match maybe_msg {
                        Some(Ok(msg)) => {
                            if let Ok((name, _old, new_owner)) = msg.body().deserialize::<(String, String, String)>() {
                                if name == "org.kde.StatusNotifierWatcher" && !new_owner.is_empty() {
                                    crate::tray::register_with_watcher(&conn).await;
                                }
                            }
                        }
                        None => {
                            sni_stream = None;
                        }
                        Some(Err(_)) => {}
                    }
                }
                res = mpris_rx.recv() => {
                    let sig = match res {
                        Ok(s) => s,
                        Err(broadcast::error::RecvError::Lagged(_)) => MprisSignal::StateChanged,
                        Err(broadcast::error::RecvError::Closed) => break,
                    };
                    let emitter = iface_ref.signal_emitter();
                    match sig {
                        MprisSignal::StateChanged => {
                            let cur = {
                                let g = state.lock().await;
                                capture_emitted(&g)
                            };
                            if cur == last {
                                continue;
                            }
                            let iface = iface_ref.get().await;
                            if cur.status != last.status {
                                let _ = iface.playback_status_changed(emitter).await;
                            }
                            if cur.track_uri != last.track_uri {
                                let _ = iface.metadata_changed(emitter).await;
                            }
                            if cur.volume != last.volume {
                                let _ = iface.volume_changed(emitter).await;
                            }
                            if cur.shuffle != last.shuffle {
                                let _ = iface.shuffle_changed(emitter).await;
                            }
                            if cur.repeat != last.repeat {
                                let _ = iface.loop_status_changed(emitter).await;
                            }
                            if cur.can_next != last.can_next {
                                let _ = iface.can_go_next_changed(emitter).await;
                            }
                            if cur.can_prev != last.can_prev {
                                let _ = iface.can_go_previous_changed(emitter).await;
                            }
                            last = cur;
                        }
                        MprisSignal::Seeked(pos_us) => {
                            let _ = MprisPlayer::seeked(emitter, pos_us).await;
                        }
                    }
                }
            }
        }
    });
}
