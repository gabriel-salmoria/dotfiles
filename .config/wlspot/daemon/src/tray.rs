use crate::ipc::{Command, PlayMode};
use crate::player::SharedState;
use std::collections::HashMap;
use std::process::{Command as ProcCmd, Stdio};
use std::sync::Arc;
use tokio::sync::{Mutex, mpsc};
use zbus::interface;
use zbus::{OwnedObjectPath, OwnedVariant, Variant};

type MenuNode = (i32, HashMap<String, OwnedVariant>, Vec<OwnedVariant>);

pub fn open_or_focus_wlspot() {
    // If wlspot is already open on another MangoWM tag, jump straight to it instead of duplicating.
    if let Ok(out) = ProcCmd::new("mmsg")
        .args(["get", "all-clients"])
        .stdin(Stdio::null())
        .stderr(Stdio::null())
        .output()
    {
        if out.status.success() {
            if let Ok(val) = serde_json::from_slice::<serde_json::Value>(&out.stdout) {
                if let Some(clients) = val.get("clients").and_then(|c| c.as_array()) {
                    for cl in clients {
                        if cl.get("appid").and_then(|a| a.as_str()) == Some("wlspot") {
                            if let Some(tag) = cl
                                .get("tags")
                                .and_then(|t| t.as_array())
                                .and_then(|arr| arr.first())
                                .and_then(|v| v.as_u64())
                            {
                                let _ = ProcCmd::new("mmsg")
                                    .args(["dispatch", &format!("view,{tag}")])
                                    .stdin(Stdio::null())
                                    .stdout(Stdio::null())
                                    .stderr(Stdio::null())
                                    .status();
                                return;
                            }
                        }
                    }
                }
            }
        }
    }

    let bin = std::env::var("HOME")
        .map(|h| format!("{h}/.local/bin/wlspot"))
        .unwrap_or_else(|_| "wlspot".to_string());
    let _ = ProcCmd::new(&bin)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn()
        .or_else(|_| {
            ProcCmd::new("wlspot")
                .stdin(Stdio::null())
                .stdout(Stdio::null())
                .stderr(Stdio::null())
                .spawn()
        });
}

fn dist_to_arc(px: f32, py: f32, cx: f32, cy: f32, rad: f32, a_center: f32, a_half: f32) -> f32 {
    let dx = px - cx;
    let dy = cy - py; // upward = 0 rad, clockwise positive
    let ang = dx.atan2(dy);
    let r = (dx * dx + dy * dy).sqrt();
    let d_ang = ang - a_center;
    if d_ang.abs() <= a_half {
        (r - rad).abs()
    } else {
        let clamped = a_center + d_ang.clamp(-a_half, a_half);
        let ex = cx + rad * clamped.sin();
        let ey = cy - rad * clamped.cos();
        ((px - ex).powi(2) + (py - ey).powi(2)).sqrt()
    }
}

/// Renders a crisp 4x4 supersampled 24x24 Void Rose monochrome Spotify-wave badge
/// in big-endian ARGB32 bytes ([A, R, G, B]) for StatusNotifierItem IconPixmap.
fn build_icon_pixmap() -> Vec<u8> {
    const SZ: usize = 24;
    let mut out = vec![0u8; SZ * SZ * 4];
    // Circle at (12, 12) radius 10.0; three concentric curved waves carved inside.
    let cx = 12.0_f32;
    let cy = 12.0_f32;
    let disk_r = 9.8_f32;
    // Arc center shifted slightly left & below so the 3 waves tilt gently clockwise like Spotify.
    let acx = 9.6_f32;
    let acy = 29.8_f32;
    let a0 = 0.13_f32;
    let arcs: [(f32, f32, f32); 3] = [
        (21.6, 0.25, 1.02),
        (17.8, 0.23, 0.94),
        (14.3, 0.20, 0.86),
    ];

    for y in 0..SZ {
        for x in 0..SZ {
            let mut cov = 0u32;
            for sy in 0..4 {
                for sx in 0..4 {
                    let px = x as f32 + (sx as f32 + 0.5) * 0.25;
                    let py = y as f32 + (sy as f32 + 0.5) * 0.25;
                    let dr = ((px - cx).powi(2) + (py - cy).powi(2)).sqrt();
                    if dr <= disk_r {
                        let mut in_wave = false;
                        for &(r, ah, hw) in &arcs {
                            if dist_to_arc(px, py, acx, acy, r, a0, ah) <= hw {
                                in_wave = true;
                                break;
                            }
                        }
                        if !in_wave {
                            cov += 1;
                        }
                    }
                }
            }
            let alpha = ((cov * 255 + 8) / 16) as u8;
            let idx = (y * SZ + x) * 4;
            out[idx] = alpha;
            out[idx + 1] = 0xe4;
            out[idx + 2] = 0xe4;
            out[idx + 3] = 0xe7;
        }
    }
    out
}

pub struct TrayItem {
    icon_bytes: Vec<u8>,
}

impl TrayItem {
    pub fn new() -> Self {
        Self {
            icon_bytes: build_icon_pixmap(),
        }
    }
}

#[interface(name = "org.kde.StatusNotifierItem")]
impl TrayItem {
    fn activate(&self, _x: i32, _y: i32) {
        std::thread::spawn(open_or_focus_wlspot);
    }

    fn secondary_activate(&self, _x: i32, _y: i32) {}

    fn context_menu(&self, _x: i32, _y: i32) {}

    fn scroll(&self, _delta: i32, _orientation: &str) {}

    #[zbus(property)]
    fn category(&self) -> &str {
        "ApplicationStatus"
    }

    #[zbus(property)]
    fn id(&self) -> &str {
        "wlspot"
    }

    #[zbus(property)]
    fn title(&self) -> &str {
        "wlspot"
    }

    #[zbus(property)]
    fn status(&self) -> &str {
        "Active"
    }

    #[zbus(property)]
    fn icon_name(&self) -> &str {
        ""
    }

    #[zbus(property)]
    fn icon_theme_path(&self) -> &str {
        ""
    }

    #[zbus(property)]
    fn icon_pixmap(&self) -> Vec<(i32, i32, Vec<u8>)> {
        vec![(24, 24, self.icon_bytes.clone())]
    }

    #[zbus(property)]
    fn item_is_menu(&self) -> bool {
        false
    }

    #[zbus(property)]
    fn menu(&self) -> OwnedObjectPath {
        OwnedObjectPath::try_from("/MenuBar").expect("valid object path")
    }
}

pub struct TrayMenu {
    state: Arc<Mutex<SharedState>>,
    cmd_tx: mpsc::UnboundedSender<Command>,
}

impl TrayMenu {
    pub fn new(state: Arc<Mutex<SharedState>>, cmd_tx: mpsc::UnboundedSender<Command>) -> Self {
        Self { state, cmd_tx }
    }
}

fn make_item(id: i32, label: &str, enabled: bool) -> OwnedVariant {
    let mut props: HashMap<String, OwnedVariant> = HashMap::new();
    if let Ok(v) = OwnedVariant::try_from(Variant::from(label)) {
        props.insert("label".into(), v);
    }
    if !enabled {
        if let Ok(v) = OwnedVariant::try_from(Variant::from(false)) {
            props.insert("enabled".into(), v);
        }
    }
    let node: MenuNode = (id, props, Vec::new());
    OwnedVariant::try_from(Variant::from(node)).expect("menu node variant")
}

fn make_sep(id: i32) -> OwnedVariant {
    let mut props: HashMap<String, OwnedVariant> = HashMap::new();
    if let Ok(v) = OwnedVariant::try_from(Variant::from("separator")) {
        props.insert("type".into(), v);
    }
    let node: MenuNode = (id, props, Vec::new());
    OwnedVariant::try_from(Variant::from(node)).expect("sep node variant")
}

#[interface(name = "com.canonical.dbusmenu")]
impl TrayMenu {
    fn about_to_show(&self, _id: i32) -> bool {
        false
    }

    async fn get_layout(
        &self,
        _parent_id: i32,
        _recursion_depth: i32,
        _property_names: Vec<String>,
    ) -> (u32, MenuNode) {
        let (playing, can_next, can_prev) = {
            let g = self.state.lock().await;
            (
                matches!(g.mode, PlayMode::Playing | PlayMode::Loading),
                g.queue.can_next(),
                g.queue.can_prev(),
            )
        };
        let children = vec![
            make_item(1, "Open wlspot", true),
            make_sep(2),
            make_item(3, if playing { "Pause" } else { "Play" }, true),
            make_item(4, "Next", can_next),
            make_item(5, "Previous", can_prev),
            make_sep(6),
            make_item(7, "Quit", true),
        ];
        (1, (0, HashMap::new(), children))
    }

    fn event(&self, id: i32, event_id: &str, _data: Variant<'_>, _timestamp: u32) {
        if event_id != "clicked" {
            return;
        }
        match id {
            1 => {
                std::thread::spawn(open_or_focus_wlspot);
            }
            3 => {
                let _ = self.cmd_tx.send(Command::Toggle);
            }
            4 => {
                let _ = self.cmd_tx.send(Command::Next);
            }
            5 => {
                let _ = self.cmd_tx.send(Command::Prev);
            }
            7 => {
                let _ = self.cmd_tx.send(Command::Shutdown);
            }
            _ => {}
        }
    }

    #[zbus(property)]
    fn version(&self) -> u32 {
        3
    }

    #[zbus(property)]
    fn status(&self) -> &str {
        "normal"
    }
}

pub async fn register_with_watcher(conn: &zbus::Connection) {
    let _ = conn
        .call_method(
            Some("org.kde.StatusNotifierWatcher"),
            "/StatusNotifierWatcher",
            Some("org.kde.StatusNotifierWatcher"),
            "RegisterStatusNotifierItem",
            &("/StatusNotifierItem",),
        )
        .await;
}
