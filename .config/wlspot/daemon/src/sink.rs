use libpulse_binding::{def::BufferAttr, sample, stream::Direction};
use libpulse_simple_binding::Simple;
use librespot_playback::{
    audio_backend::{Sink, SinkError, SinkResult},
    convert::Converter,
    decoder::AudioPacket,
    {NUM_CHANNELS, SAMPLE_RATE},
};
use std::f32::consts::PI;
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, Instant};

/// Shared lock-free control handle allowing `player.rs` to request an immediate
/// PipeWire buffer flush + smooth fade-in on seek without tearing down the stream.
#[derive(Default)]
pub struct SinkControl {
    flush_seq: AtomicU64,
}

impl SinkControl {
    pub fn new() -> Arc<Self> {
        Arc::new(Self {
            flush_seq: AtomicU64::new(0),
        })
    }

    pub fn request_flush(&self) {
        self.flush_seq.fetch_add(1, Ordering::Release);
    }

    fn current_seq(&self) -> u64 {
        self.flush_seq.load(Ordering::Acquire)
    }
}

fn aligned_bytes(ms: u32) -> u32 {
    let bytes_per_sec = SAMPLE_RATE * (NUM_CHANNELS as u32) * 2;
    let frame_bytes = (NUM_CHANNELS as u32) * 2;
    let raw = (bytes_per_sec * ms) / 1000;
    ((raw + frame_bytes - 1) / frame_bytes) * frame_bytes
}

fn frames_for_ms(ms: u32) -> u32 {
    ((SAMPLE_RATE as u64 * ms as u64) / 1000) as u32
}

/// Custom PulseAudio/PipeWire sink tuned for Bluetooth A2DP + filter-chain EQ:
/// - Generous server buffer (`220 ms` tlength / `140 ms` prebuf / `32 ms` minreq > 21.3 ms quantum)
/// - `45 ms` silent lead-in on fresh stream open so suspended EQ/Bluetooth sinks wake cleanly
/// - Smooth raised-cosine fade-in on start, seek flush, or stall recovery
/// - Instant `flush()` on stop/seek (zero stale tail audio)
pub struct SmoothPulseSink {
    sink: Option<Simple>,
    ctrl: Arc<SinkControl>,
    seen_flush_seq: u64,
    app_name: String,
    stream_desc: String,
    fade_pos: u32,
    fade_len: u32,
    last_write: Option<Instant>,
    scratch: Vec<u8>,
}

impl SmoothPulseSink {
    pub fn new(app_name: &str, stream_desc: &str, ctrl: Arc<SinkControl>) -> Self {
        let seen = ctrl.current_seq();
        Self {
            sink: None,
            ctrl,
            seen_flush_seq: seen,
            app_name: app_name.to_string(),
            stream_desc: stream_desc.to_string(),
            fade_pos: 0,
            fade_len: frames_for_ms(20),
            last_write: None,
            scratch: Vec::with_capacity(16384),
        }
    }

    fn write_silence(&mut self, ms: u32) {
        let Some(sink) = self.sink.as_mut() else {
            return;
        };
        let nbytes = aligned_bytes(ms) as usize;
        self.scratch.clear();
        self.scratch.resize(nbytes, 0);
        let _ = sink.write(&self.scratch);
    }
}

impl Sink for SmoothPulseSink {
    fn start(&mut self) -> SinkResult<()> {
        if self.sink.is_none() {
            let spec = sample::Spec {
                format: sample::Format::S16NE,
                channels: NUM_CHANNELS,
                rate: SAMPLE_RATE,
            };

            // Keep minreq (32 ms) safely above PipeWire's 1024/48000 (21.33 ms) quantum,
            // and prebuf/tlength (140/220 ms) deep enough so waking a suspended Bluetooth
            // A2DP + Parametric EQ filter-chain never starves and re-prebuffers.
            let attr = BufferAttr {
                maxlength: u32::MAX,
                tlength: aligned_bytes(220),
                prebuf: aligned_bytes(140),
                minreq: aligned_bytes(32),
                fragsize: u32::MAX,
            };

            let simple = Simple::new(
                None,
                &self.app_name,
                Direction::Playback,
                None,
                &self.stream_desc,
                &spec,
                None,
                Some(&attr),
            )
            .map_err(|e| SinkError::ConnectionRefused(format!("SmoothPulseSink: {e}")))?;

            self.sink = Some(simple);
            self.seen_flush_seq = self.ctrl.current_seq();
            self.fade_pos = 0;
            self.fade_len = frames_for_ms(20);
            self.last_write = None;

            // Prime 45 ms of digital silence (< 140 ms prebuf, so non-blocking) so
            // suspended EQ + Bluetooth A2DP sinks wake and lock before sample 0 arrives.
            self.write_silence(45);
        }
        Ok(())
    }

    fn stop(&mut self) -> SinkResult<()> {
        if let Some(s) = self.sink.take() {
            // Flush immediately instead of draining stale tail audio on pause/skip.
            let _ = s.flush();
        }
        self.fade_pos = 0;
        self.last_write = None;
        Ok(())
    }

    fn write(&mut self, packet: AudioPacket, converter: &mut Converter) -> SinkResult<()> {
        if self.sink.is_none() {
            return Err(SinkError::NotConnected("SmoothPulseSink not started".into()));
        }

        // Check for an explicit seek flush or a long decode/network stall (>180 ms)
        // that could have caused PipeWire to underrun an already-open stream.
        let cur_seq = self.ctrl.current_seq();
        let seek_requested = cur_seq != self.seen_flush_seq;
        let gap_stalled = self
            .last_write
            .map(|t| t.elapsed() > Duration::from_millis(180))
            .unwrap_or(false);

        if seek_requested || gap_stalled {
            self.seen_flush_seq = cur_seq;
            if let Some(sink) = self.sink.as_mut() {
                let _ = sink.flush();
            }
            if gap_stalled && !seek_requested {
                self.write_silence(25);
            }
            self.fade_pos = 0;
            self.fade_len = frames_for_ms(14);
        }

        let samples_i16: Vec<i16> = match packet {
            AudioPacket::Samples(samples) => {
                if samples.is_empty() {
                    return Ok(());
                }
                converter.f64_to_s16(&samples)
            }
            AudioPacket::Raw(bytes) => {
                if let Some(sink) = self.sink.as_mut() {
                    sink.write(&bytes)
                        .map_err(|e| SinkError::OnWrite(format!("SmoothPulseSink write: {e}")))?;
                }
                self.last_write = Some(Instant::now());
                return Ok(());
            }
        };

        let ch = NUM_CHANNELS as usize;
        self.scratch.clear();
        self.scratch.reserve(samples_i16.len() * 2);

        if self.fade_pos < self.fade_len {
            let denom = self.fade_len.max(1) as f32;
            for frame in samples_i16.chunks(ch) {
                let gain = if self.fade_pos < self.fade_len {
                    self.fade_pos += 1;
                    let t = (self.fade_pos as f32 / denom).min(1.0);
                    0.5 * (1.0 - (PI * t).cos())
                } else {
                    1.0
                };
                for &s in frame {
                    let v = (s as f32 * gain)
                        .round()
                        .clamp(i16::MIN as f32, i16::MAX as f32) as i16;
                    self.scratch.extend_from_slice(&v.to_ne_bytes());
                }
            }
        } else {
            for &s in &samples_i16 {
                self.scratch.extend_from_slice(&s.to_ne_bytes());
            }
        }

        if let Some(sink) = self.sink.as_mut() {
            sink.write(&self.scratch)
                .map_err(|e| SinkError::OnWrite(format!("SmoothPulseSink write: {e}")))?;
        }
        // Record timestamp AFTER blocking write completes so `elapsed()` measures only
        // decode/network gaps outside the sink, never normal PipeWire backpressure.
        self.last_write = Some(Instant::now());
        Ok(())
    }
}
