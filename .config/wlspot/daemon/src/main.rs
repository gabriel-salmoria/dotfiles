mod ipc;
mod meta;
mod mpris;
mod player;
mod queue;
mod sink;
mod tray;

use ipc::{Command, PlayMode};
use std::fs;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::Duration;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::net::{UnixListener, UnixStream};
use tokio::signal::unix::{SignalKind, signal};
use tokio::sync::broadcast;

fn socket_path() -> PathBuf {
    if let Ok(rt) = std::env::var("XDG_RUNTIME_DIR") {
        if !rt.is_empty() {
            return PathBuf::from(rt).join("wlspot").join("wlspot.sock");
        }
    }
    PathBuf::from("/tmp/wlspot.sock")
}

async fn bind_socket(path: &Path) -> Result<UnixListener, String> {
    if let Some(parent) = path.parent() {
        let _ = fs::create_dir_all(parent);
        let _ = fs::set_permissions(parent, fs::Permissions::from_mode(0o700));
    }
    if path.exists() {
        if UnixStream::connect(path).await.is_ok() {
            return Err("wlspot-d is already running".to_string());
        }
        let _ = fs::remove_file(path);
    }
    let listener = UnixListener::bind(path).map_err(|e| format!("bind {}: {e}", path.display()))?;
    let _ = fs::set_permissions(path, fs::Permissions::from_mode(0o600));
    Ok(listener)
}

fn main() {
    // Configure PipeWire stream metadata, Tokio thread cap, and glibc malloc arenas before spawning threads.
    // SAFETY: No other threads exist yet.
    unsafe {
        std::env::set_var("PULSE_PROP_application.name", "wlspot");
        std::env::set_var("PULSE_PROP_stream.description", "Spotify Playback");
        std::env::set_var("PULSE_PROP_media.role", "music");
        std::env::set_var("TOKIO_WORKER_THREADS", "1");
        std::env::set_var("MALLOC_ARENA_MAX", "2");
    }

    // Keep librespot's internal Player::new() runtime at 1 worker via env while giving our
    // main runtime 2 workers + 4 blocking threads so audio chunk disk I/O, DNS, spclient,
    // and IPC never serialize behind a single thread. Idle wakeups remain 0.
    let rt = tokio::runtime::Builder::new_multi_thread()
        .worker_threads(2)
        .max_blocking_threads(4)
        .thread_keep_alive(Duration::from_secs(3))
        .thread_name("wlspot-d")
        .enable_all()
        .build()
        .expect("Failed to create Tokio runtime");

    rt.block_on(async_main());
}

async fn async_main() {
    let sock_path = socket_path();
    let listener = match bind_socket(&sock_path).await {
        Ok(l) => l,
        Err(e) => {
            eprintln!("wlspot-d: {e}");
            std::process::exit(1);
        }
    };

    let engine = player::spawn_engine();
    mpris::spawn_mpris(
        engine.state.clone(),
        engine.cmd_tx.clone(),
        engine.mpris_tx.subscribe(),
        engine.shutdown_tx.subscribe(),
    );

    let clients = Arc::new(AtomicUsize::new(0));
    let mut shutdown_rx = engine.shutdown_tx.subscribe();

    // Zero-wakeup event-driven idle auto-exit watcher: arms a single one-shot timer ONLY when
    // no GUI client is attached, playback is paused/stopped, and idle_exit_secs > 0.
    {
        let st = engine.state.clone();
        let cl = clients.clone();
        let sd = engine.shutdown_tx.clone();
        let notify = engine.idle_notify.clone();
        let mut sd_rx = engine.shutdown_tx.subscribe();
        tokio::spawn(async move {
            loop {
                let deadline = {
                    if cl.load(Ordering::Relaxed) > 0 {
                        None
                    } else {
                        let g = st.lock().await;
                        let timeout = g.settings.idle_exit_secs;
                        if timeout > 0
                            && g.mode != PlayMode::Playing
                            && g.mode != PlayMode::Loading
                        {
                            let elapsed = g.last_active.elapsed();
                            let target = Duration::from_secs(timeout);
                            if elapsed >= target {
                                let _ = sd.send(true);
                                break;
                            }
                            Some(tokio::time::Instant::now() + (target - elapsed))
                        } else {
                            None
                        }
                    }
                };

                let sleep_fut = async {
                    if let Some(d) = deadline {
                        tokio::time::sleep_until(d).await;
                    } else {
                        std::future::pending::<()>().await;
                    }
                };

                tokio::select! {
                    _ = sd_rx.changed() => {
                        if *sd_rx.borrow() { break; }
                    }
                    _ = notify.notified() => {
                        // State, settings, or client count changed — recompute deadline.
                    }
                    _ = sleep_fut => {
                        // Timer expired; re-check conditions cleanly on next iteration.
                    }
                }
            }
        });
    }

    let mut sigterm = signal(SignalKind::terminate()).ok();
    let mut sigint = signal(SignalKind::interrupt()).ok();

    loop {
        tokio::select! {
            _ = shutdown_rx.changed() => {
                if *shutdown_rx.borrow() {
                    break;
                }
            }
            _ = async {
                if let Some(s) = sigterm.as_mut() { s.recv().await; }
                else { std::future::pending::<()>().await; }
            } => {
                let _ = engine.shutdown_tx.send(true);
                break;
            }
            _ = async {
                if let Some(s) = sigint.as_mut() { s.recv().await; }
                else { std::future::pending::<()>().await; }
            } => {
                let _ = engine.shutdown_tx.send(true);
                break;
            }
            accepted = listener.accept() => {
                let Ok((stream, _)) = accepted else { continue; };
                let cmd_tx = engine.cmd_tx.clone();
                let st = engine.state.clone();
                let mut ev_rx = engine.events_tx.subscribe();
                let mut sd_rx = engine.shutdown_tx.subscribe();
                let cl = clients.clone();
                let idle_n = engine.idle_notify.clone();
                cl.fetch_add(1, Ordering::Relaxed);
                idle_n.notify_one();

                tokio::spawn(async move {
                    let (rd, mut wr) = stream.into_split();
                    if let Ok(mut line) = serde_json::to_string(&st.lock().await.snapshot(true)) {
                        line.push('\n');
                        if wr.write_all(line.as_bytes()).await.is_err() {
                            cl.fetch_sub(1, Ordering::Relaxed);
                            idle_n.notify_one();
                            return;
                        }
                    }

                    let mut lines = BufReader::new(rd).lines();
                    loop {
                        tokio::select! {
                            _ = sd_rx.changed() => {
                                if *sd_rx.borrow() { break; }
                            }
                            line_res = lines.next_line() => {
                                match line_res {
                                    Ok(Some(l)) => {
                                        let trimmed = l.trim();
                                        if trimmed.is_empty() { continue; }
                                        match serde_json::from_str::<Command>(trimmed) {
                                            Ok(cmd) => { let _ = cmd_tx.send(cmd); }
                                            Err(e) => {
                                                let err = serde_json::json!({
                                                    "type": "error",
                                                    "error": format!("bad command: {e}")
                                                });
                                                let _ = wr.write_all(format!("{err}\n").as_bytes()).await;
                                            }
                                        }
                                    }
                                    _ => break,
                                }
                            }
                            ev_res = ev_rx.recv() => {
                                match ev_res {
                                    Ok(mut msg) => {
                                        msg.push('\n');
                                        if wr.write_all(msg.as_bytes()).await.is_err() {
                                            break;
                                        }
                                    }
                                    Err(broadcast::error::RecvError::Lagged(_)) => {
                                        if let Ok(mut line) = serde_json::to_string(&st.lock().await.snapshot(true)) {
                                            line.push('\n');
                                            if wr.write_all(line.as_bytes()).await.is_err() {
                                                break;
                                            }
                                        }
                                    }
                                    Err(broadcast::error::RecvError::Closed) => break,
                                }
                            }
                        }
                    }
                    cl.fetch_sub(1, Ordering::Relaxed);
                    {
                        let mut g = st.lock().await;
                        g.last_active = std::time::Instant::now();
                        if cl.load(Ordering::Relaxed) == 0
                            && g.settings.idle_exit_secs == 1
                            && g.mode != PlayMode::Playing
                            && g.mode != PlayMode::Loading
                        {
                            let _ = cmd_tx.send(Command::Shutdown);
                        }
                    }
                    idle_n.notify_one();
                });
            }
        }
    }

    // Give engine task a brief moment to flush state.json + volume on shutdown.
    tokio::time::sleep(Duration::from_millis(80)).await;
    let _ = fs::remove_file(&sock_path);
}
