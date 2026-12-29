use serde::{Deserialize, Serialize};
use std::collections::VecDeque;
use std::time::{SystemTime, UNIX_EPOCH};

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TrackMeta {
    pub uri: String,
    #[serde(default)]
    pub title: String,
    #[serde(default)]
    pub artist: String,
    #[serde(default)]
    pub album: String,
    #[serde(default)]
    pub album_id: String,
    #[serde(default)]
    pub artist_id: String,
    #[serde(default)]
    pub artist_parts: String,
    #[serde(default)]
    pub artist_ids: String,
    #[serde(default)]
    pub cover_url: String,
    #[serde(default)]
    pub duration_ms: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize, Default)]
#[serde(rename_all = "snake_case")]
pub enum RepeatMode {
    #[default]
    Off,
    Context,
    Track,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct QueueEntry {
    pub track: TrackMeta,
    pub from_user: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct SavedQueueState {
    pub current: Option<TrackMeta>,
    #[serde(default)]
    pub context_uri: String,
    #[serde(default)]
    pub context_tracks: Vec<TrackMeta>,
    #[serde(default)]
    pub order: Vec<usize>,
    #[serde(default)]
    pub order_pos: usize,
    #[serde(default)]
    pub user_queue: Vec<TrackMeta>,
    #[serde(default)]
    pub shuffle: bool,
    #[serde(default)]
    pub repeat: RepeatMode,
    #[serde(default)]
    pub position_ms: u32,
}

pub struct PlayQueue {
    pub context_uri: String,
    pub context_tracks: Vec<TrackMeta>,
    pub order: Vec<usize>,
    pub order_pos: usize,
    pub user_queue: VecDeque<TrackMeta>,
    pub history: Vec<TrackMeta>,
    pub current: Option<TrackMeta>,
    pub shuffle: bool,
    pub repeat: RepeatMode,
    pub rev: u64,
    rng_state: u64,
}

impl PlayQueue {
    pub fn new() -> Self {
        let seed = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_nanos() as u64)
            .unwrap_or(0x9e37_79b9_7f4a_7c15);
        Self {
            context_uri: String::new(),
            context_tracks: Vec::new(),
            order: Vec::new(),
            order_pos: 0,
            user_queue: VecDeque::new(),
            history: Vec::new(),
            current: None,
            shuffle: false,
            repeat: RepeatMode::Off,
            rev: 1,
            rng_state: seed | 1,
        }
    }

    pub fn to_saved(&self, position_ms: u32) -> SavedQueueState {
        // Cap persisted context tracks at 250 around order_pos so state.json stays small & fast.
        let (ctx_tracks, order, order_pos) = if self.context_tracks.len() <= 250 {
            (self.context_tracks.clone(), self.order.clone(), self.order_pos)
        } else {
            let start = self.order_pos.saturating_sub(20);
            let end = (start + 250).min(self.order.len());
            let mut sub_tracks = Vec::with_capacity(end - start);
            let mut sub_order = Vec::with_capacity(end - start);
            for (new_i, &orig_idx) in self.order[start..end].iter().enumerate() {
                if let Some(t) = self.context_tracks.get(orig_idx) {
                    sub_tracks.push(t.clone());
                    sub_order.push(new_i);
                }
            }
            let new_pos = self.order_pos.saturating_sub(start).min(sub_order.len().saturating_sub(1));
            (sub_tracks, sub_order, new_pos)
        };
        SavedQueueState {
            current: self.current.clone(),
            context_uri: self.context_uri.clone(),
            context_tracks: ctx_tracks,
            order,
            order_pos,
            user_queue: self.user_queue.iter().take(64).cloned().collect(),
            shuffle: self.shuffle,
            repeat: self.repeat,
            position_ms,
        }
    }

    pub fn restore(&mut self, saved: SavedQueueState) {
        self.current = saved.current;
        self.context_uri = saved.context_uri;
        self.context_tracks = saved.context_tracks;
        let n = self.context_tracks.len();
        if saved.order.len() == n && saved.order.iter().all(|&i| i < n) {
            self.order = saved.order;
            self.order_pos = if n > 0 { saved.order_pos.min(n - 1) } else { 0 };
        } else {
            self.order = (0..n).collect();
            self.order_pos = if n > 0 { saved.order_pos.min(n - 1) } else { 0 };
        }
        self.user_queue = saved.user_queue.into_iter().collect();
        self.shuffle = saved.shuffle;
        self.repeat = saved.repeat;
        self.rev = self.rev.wrapping_add(1);
    }

    fn next_rand(&mut self) -> u64 {
        let mut x = self.rng_state;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        self.rng_state = x;
        x
    }

    fn rebuild_order(&mut self, pin_track_idx: Option<usize>) {
        let n = self.context_tracks.len();
        self.order = (0..n).collect();
        if n == 0 {
            self.order_pos = 0;
            return;
        }
        if self.shuffle {
            let start = pin_track_idx.unwrap_or(0).min(n - 1);
            self.order.swap(0, start);
            for i in 1..n {
                let rem = n - i;
                let j = i + (self.next_rand() as usize % rem);
                self.order.swap(i, j);
            }
            self.order_pos = 0;
        } else {
            self.order_pos = pin_track_idx.unwrap_or(0).min(n - 1);
        }
    }

    fn push_history(&mut self, track: TrackMeta) {
        if self.history.len() >= 64 {
            self.history.remove(0);
        }
        self.history.push(track);
    }

    pub fn play_context(
        &mut self,
        context_uri: String,
        tracks: Vec<TrackMeta>,
        start_index: usize,
        random_start: bool,
    ) -> Option<TrackMeta> {
        if let Some(prev) = self.current.take() {
            self.push_history(prev);
        }
        self.context_uri = context_uri;
        self.context_tracks = tracks;
        self.rev = self.rev.wrapping_add(1);
        if self.context_tracks.is_empty() {
            self.order.clear();
            self.order_pos = 0;
            return None;
        }
        let n = self.context_tracks.len();
        let idx = if random_start {
            (self.next_rand() as usize) % n
        } else {
            start_index.min(n - 1)
        };
        self.rebuild_order(Some(idx));
        let cur = self.context_tracks[self.order[self.order_pos]].clone();
        self.current = Some(cur.clone());
        Some(cur)
    }

    pub fn play_single(&mut self, track: TrackMeta) -> TrackMeta {
        if let Some(prev) = self.current.take() {
            self.push_history(prev);
        }
        self.context_uri.clear();
        self.context_tracks.clear();
        self.order.clear();
        self.order_pos = 0;
        self.current = Some(track.clone());
        self.rev = self.rev.wrapping_add(1);
        track
    }

    pub fn set_shuffle(&mut self, enabled: bool) {
        if self.shuffle == enabled {
            return;
        }
        self.shuffle = enabled;
        self.rev = self.rev.wrapping_add(1);
        if self.context_tracks.is_empty() {
            return;
        }
        let cur_idx = self.order.get(self.order_pos).copied();
        self.rebuild_order(cur_idx);
    }

    pub fn set_repeat(&mut self, mode: RepeatMode) {
        if self.repeat != mode {
            self.repeat = mode;
            self.rev = self.rev.wrapping_add(1);
        }
    }

    pub fn queue_add(&mut self, track: TrackMeta) {
        self.user_queue.push_back(track);
        self.rev = self.rev.wrapping_add(1);
    }

    pub fn queue_next(&mut self, track: TrackMeta) {
        self.user_queue.push_front(track);
        self.rev = self.rev.wrapping_add(1);
    }

    pub fn queue_clear(&mut self) {
        if !self.user_queue.is_empty() {
            self.user_queue.clear();
            self.rev = self.rev.wrapping_add(1);
        }
    }

    pub fn peek_next(&self) -> Option<&TrackMeta> {
        if let Some(t) = self.user_queue.front() {
            return Some(t);
        }
        if self.order.is_empty() {
            return None;
        }
        if self.order_pos + 1 < self.order.len() {
            return self.context_tracks.get(self.order[self.order_pos + 1]);
        }
        if self.repeat == RepeatMode::Context {
            return self.context_tracks.get(self.order[0]);
        }
        None
    }

    pub fn can_next(&self) -> bool {
        self.repeat == RepeatMode::Track || self.peek_next().is_some()
    }

    pub fn can_prev(&self) -> bool {
        !self.history.is_empty()
            || (!self.order.is_empty()
                && (self.order_pos > 0 || self.repeat == RepeatMode::Context))
            || self.current.is_some()
    }

    pub fn advance(&mut self, manual: bool) -> Option<TrackMeta> {
        if !manual && self.repeat == RepeatMode::Track {
            return self.current.clone();
        }
        if let Some(next_user) = self.user_queue.pop_front() {
            if let Some(prev) = self.current.replace(next_user.clone()) {
                self.push_history(prev);
            }
            self.rev = self.rev.wrapping_add(1);
            return Some(next_user);
        }
        if self.order.is_empty() {
            return None;
        }
        let next_pos = if self.order_pos + 1 < self.order.len() {
            self.order_pos + 1
        } else if self.repeat == RepeatMode::Context {
            0
        } else {
            return None;
        };
        if let Some(prev) = self.current.take() {
            self.push_history(prev);
        }
        self.order_pos = next_pos;
        let next = self.context_tracks[self.order[self.order_pos]].clone();
        self.current = Some(next.clone());
        self.rev = self.rev.wrapping_add(1);
        Some(next)
    }

    pub fn previous(&mut self) -> Option<TrackMeta> {
        if let Some(prev) = self.history.pop() {
            if !self.order.is_empty() && self.order_pos > 0 {
                if let Some(ct) = self.context_tracks.get(self.order[self.order_pos - 1]) {
                    if ct.uri == prev.uri {
                        self.order_pos -= 1;
                    }
                }
            }
            self.current = Some(prev.clone());
            self.rev = self.rev.wrapping_add(1);
            return Some(prev);
        }
        if !self.order.is_empty() {
            if self.order_pos > 0 {
                self.order_pos -= 1;
                let t = self.context_tracks[self.order[self.order_pos]].clone();
                self.current = Some(t.clone());
                self.rev = self.rev.wrapping_add(1);
                return Some(t);
            } else if self.repeat == RepeatMode::Context {
                self.order_pos = self.order.len() - 1;
                let t = self.context_tracks[self.order[self.order_pos]].clone();
                self.current = Some(t.clone());
                self.rev = self.rev.wrapping_add(1);
                return Some(t);
            }
        }
        self.current.clone()
    }

    pub fn remove_up_next(&mut self, index: usize) -> bool {
        if index < self.user_queue.len() {
            self.user_queue.remove(index);
            self.rev = self.rev.wrapping_add(1);
            return true;
        }
        let ctx_off = index - self.user_queue.len();
        let target_order_idx = self.order_pos + 1 + ctx_off;
        if target_order_idx < self.order.len() {
            self.order.remove(target_order_idx);
            self.rev = self.rev.wrapping_add(1);
            return true;
        }
        false
    }

    pub fn jump_up_next(&mut self, index: usize) -> Option<TrackMeta> {
        if index < self.user_queue.len() {
            for _ in 0..index {
                self.user_queue.pop_front();
            }
            if let Some(target) = self.user_queue.pop_front() {
                if let Some(prev) = self.current.replace(target.clone()) {
                    self.push_history(prev);
                }
                self.rev = self.rev.wrapping_add(1);
                return Some(target);
            }
            return None;
        }
        let ctx_off = index - self.user_queue.len();
        let target_order_idx = self.order_pos + 1 + ctx_off;
        if target_order_idx < self.order.len() {
            // Preserve manually added user_queue items instead of wiping them silently.
            if let Some(prev) = self.current.take() {
                self.push_history(prev);
            }
            self.order_pos = target_order_idx;
            let t = self.context_tracks[self.order[self.order_pos]].clone();
            self.current = Some(t.clone());
            self.rev = self.rev.wrapping_add(1);
            return Some(t);
        }
        None
    }

    pub fn up_next_snapshot(&self, limit: usize) -> Vec<QueueEntry> {
        let mut out = Vec::with_capacity(limit.min(64));
        for t in &self.user_queue {
            if out.len() >= limit {
                return out;
            }
            out.push(QueueEntry {
                track: t.clone(),
                from_user: true,
            });
        }
        if !self.order.is_empty() {
            let mut pos = self.order_pos + 1;
            while pos < self.order.len() && out.len() < limit {
                if let Some(t) = self.context_tracks.get(self.order[pos]) {
                    out.push(QueueEntry {
                        track: t.clone(),
                        from_user: false,
                    });
                }
                pos += 1;
            }
        }
        out
    }
}
