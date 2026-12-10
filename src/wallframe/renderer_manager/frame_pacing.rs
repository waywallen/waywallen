//! Frame-interval statistics for a single renderer.
//!
//! The reader thread already sees every `FrameReady`, so the daemon can
//! timestamp arrivals itself. That makes the numbers available to the control
//! protocol without ptrace, extra IPC traffic, or a test-only build: whatever
//! a benchmark reads is the same cadence the daemon acted on.

use std::collections::VecDeque;
use std::time::Instant;

/// Intervals kept for percentile calculations. At 120 fps this is about 34 s,
/// which covers a full wallpaper loop and several display frames of slack.
pub const FRAME_PACING_WINDOW: usize = 4096;

/// Gaps above this are not frame cadence: they mean the renderer stopped
/// producing (suspend, a stopped renderer, a debugger break). Recording them
/// would turn "the wallpaper was paused" into a fake maximum. Play and pause
/// transitions reset the window already; this covers the paths that have no
/// control message behind them.
pub const MAX_INTERVAL_MS: f64 = 2000.0;

/// Rolling frame-interval statistics for one renderer. All durations are in
/// milliseconds; percentiles are nearest-rank over the current window.
///
/// `window_frames` doubles as the validity flag: at 0 the window holds no
/// interval and every statistic below is a meaningless zero.
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct FramePacingSnapshot {
    /// Every frame recorded since the last reset, including the first one.
    pub frames: u64,
    /// Intervals currently in the window.
    pub window_frames: u32,
    pub mean_ms: f64,
    pub p50_ms: f64,
    pub p95_ms: f64,
    pub p99_ms: f64,
    pub max_ms: f64,
    /// Sum of the intervals in the window, in seconds.
    pub window_secs: f64,
    /// Gaps discarded as discontinuities since the last reset.
    pub dropped_intervals: u64,
}

#[derive(Debug)]
pub struct FramePacing {
    /// Arrival time of the newest frame.
    last: Option<Instant>,
    /// (arrival time, interval since the previous frame) per frame, oldest
    /// first. The arrival time is what lets a snapshot report its own span
    /// after entries fall out of the window.
    intervals: VecDeque<(Instant, f64)>,
    frames: u64,
    dropped: u64,
}

impl Default for FramePacing {
    fn default() -> Self {
        Self::new()
    }
}

impl FramePacing {
    pub fn new() -> Self {
        Self {
            last: None,
            intervals: VecDeque::new(),
            frames: 0,
            dropped: 0,
        }
    }

    /// Record one frame that the renderer delivered, timestamped on arrival.
    pub fn record(&mut self, now: Instant) {
        if let Some(last) = self.last {
            let interval_ms = now.saturating_duration_since(last).as_secs_f64() * 1000.0;
            if interval_ms <= MAX_INTERVAL_MS {
                if self.intervals.len() == FRAME_PACING_WINDOW {
                    self.intervals.pop_front();
                }
                self.intervals.push_back((now, interval_ms));
            } else {
                self.dropped = self.dropped.saturating_add(1);
            }
        }
        self.last = Some(now);
        self.frames = self.frames.saturating_add(1);
    }

    /// Forget every sample. Callers reset when a new buffer generation starts
    /// so two different playback runs never share a window.
    pub fn reset(&mut self) {
        self.last = None;
        self.intervals.clear();
        self.frames = 0;
        self.dropped = 0;
    }

    pub fn snapshot(&self) -> FramePacingSnapshot {
        let mut snapshot = FramePacingSnapshot {
            frames: self.frames,
            window_frames: self.intervals.len() as u32,
            dropped_intervals: self.dropped,
            ..Default::default()
        };
        if self.intervals.is_empty() {
            return snapshot;
        }

        let mut sorted: Vec<f64> = self.intervals.iter().map(|(_, ms)| *ms).collect();
        sorted.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));

        let count = sorted.len();
        let sum: f64 = sorted.iter().sum();
        snapshot.mean_ms = sum / count as f64;
        snapshot.p50_ms = percentile(&sorted, 50.0);
        snapshot.p95_ms = percentile(&sorted, 95.0);
        snapshot.p99_ms = percentile(&sorted, 99.0);
        snapshot.max_ms = *sorted.last().unwrap_or(&0.0);
        // The window covers the sum of its intervals: each sample starts at the
        // previous frame's arrival, and the first frame's arrival is not kept.
        snapshot.window_secs = sum / 1000.0;
        snapshot
    }
}

/// Nearest-rank percentile over an ascending slice.
fn percentile(sorted: &[f64], pct: f64) -> f64 {
    if sorted.is_empty() {
        return 0.0;
    }
    let rank = (pct / 100.0 * sorted.len() as f64).ceil() as usize;
    let index = rank.saturating_sub(1).min(sorted.len() - 1);
    sorted[index]
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    fn at(base: Instant, frame: u32, interval_ms: f64) -> Instant {
        base + Duration::from_secs_f64(frame as f64 * interval_ms / 1000.0)
    }

    #[test]
    fn empty_snapshot_is_zeroed() {
        let snapshot = FramePacing::new().snapshot();
        assert_eq!(snapshot, FramePacingSnapshot::default());
    }

    #[test]
    fn a_single_frame_has_no_interval() {
        let base = Instant::now();
        let mut pacing = FramePacing::new();
        pacing.record(base);
        let snapshot = pacing.snapshot();
        assert_eq!(snapshot.frames, 1);
        assert_eq!(snapshot.window_frames, 0);
        assert_eq!(snapshot.p95_ms, 0.0);
        assert_eq!(snapshot.window_secs, 0.0);
    }

    #[test]
    fn steady_cadence_reports_the_interval() {
        let base = Instant::now();
        let mut pacing = FramePacing::new();
        for frame in 0..121 {
            pacing.record(at(base, frame, 1000.0 / 120.0));
        }
        let snapshot = pacing.snapshot();
        assert_eq!(snapshot.frames, 121);
        assert_eq!(snapshot.window_frames, 120);
        assert!((snapshot.p50_ms - 1000.0 / 120.0).abs() < 0.01);
        assert!((snapshot.p95_ms - 1000.0 / 120.0).abs() < 0.01);
        assert!((snapshot.mean_ms - 1000.0 / 120.0).abs() < 0.01);
        // 120 intervals of one frame each: the window covers exactly one second.
        assert!(
            (snapshot.window_secs - 1.0).abs() < 1e-6,
            "{}",
            snapshot.window_secs
        );
    }

    #[test]
    fn one_stall_shows_in_max_but_not_p95() {
        let base = Instant::now();
        let mut pacing = FramePacing::new();
        let mut t = base;
        pacing.record(t);
        for frame in 1..=100u32 {
            // Frame 50 arrives 50 ms late; every other gap is one 120 fps frame.
            t = if frame == 50 {
                t + Duration::from_secs_f64(0.050)
            } else {
                t + Duration::from_secs_f64(0.008_333_3)
            };
            pacing.record(t);
        }
        let snapshot = pacing.snapshot();
        assert_eq!(snapshot.window_frames, 100);
        assert!(snapshot.max_ms > 49.0 && snapshot.max_ms < 51.0);
        assert!(
            snapshot.p95_ms < 10.0,
            "p95 must not follow a single outlier: {}",
            snapshot.p95_ms
        );
    }

    #[test]
    fn window_caps_the_sample_count() {
        let base = Instant::now();
        let mut pacing = FramePacing::new();
        for frame in 0..(FRAME_PACING_WINDOW as u32 + 500) {
            pacing.record(at(base, frame, 8.333));
        }
        let snapshot = pacing.snapshot();
        assert_eq!(snapshot.window_frames, FRAME_PACING_WINDOW as u32);
        assert_eq!(snapshot.frames, FRAME_PACING_WINDOW as u64 + 500);
    }

    #[test]
    fn stopped_renderers_do_not_fake_a_maximum() {
        let base = Instant::now();
        let mut pacing = FramePacing::new();
        let mut t = base;
        for _ in 0..10 {
            pacing.record(t);
            t += Duration::from_secs_f64(0.008_333_3);
        }
        // Five seconds of nothing: a suspended or stopped renderer.
        t += Duration::from_secs(5);
        pacing.record(t);
        for _ in 0..10 {
            t += Duration::from_secs_f64(0.008_333_3);
            pacing.record(t);
        }
        let snapshot = pacing.snapshot();
        assert_eq!(snapshot.frames, 21);
        // 9 intervals before the gap, 10 after it; the 5 s gap itself is dropped.
        assert_eq!(snapshot.window_frames, 19);
        assert_eq!(snapshot.dropped_intervals, 1);
        assert!(
            snapshot.max_ms < 9.0,
            "5 s pause leaked into max: {}",
            snapshot.max_ms
        );
    }

    #[test]
    fn discontinuity_boundary_is_two_seconds() {
        let base = Instant::now();
        let mut pacing = FramePacing::new();
        pacing.record(base);
        pacing.record(base + Duration::from_secs_f64(2.0));
        assert_eq!(pacing.snapshot().window_frames, 1);
        assert_eq!(pacing.snapshot().dropped_intervals, 0);
        pacing.record(base + Duration::from_secs_f64(4.001));
        assert_eq!(pacing.snapshot().window_frames, 1);
        assert_eq!(pacing.snapshot().dropped_intervals, 1);
    }

    #[test]
    fn two_frames_span_one_interval() {
        let base = Instant::now();
        let mut pacing = FramePacing::new();
        pacing.record(base);
        pacing.record(base + Duration::from_secs_f64(0.016_667));
        let snapshot = pacing.snapshot();
        assert_eq!(snapshot.frames, 2);
        assert_eq!(snapshot.window_frames, 1);
        assert!(
            (snapshot.window_secs - 0.016_667).abs() < 1e-6,
            "{}",
            snapshot.window_secs
        );
    }

    #[test]
    fn skew_keeps_p50_p95_p99_ordered() {
        let base = Instant::now();
        let mut pacing = FramePacing::new();
        let mut t = base;
        pacing.record(t);
        // 90 frames at one display frame, 8 late ones at 20 ms, 2 stalls at 40 ms.
        for frame in 0..100u32 {
            let step = if frame < 90 {
                1.0 / 120.0
            } else if frame < 98 {
                0.020
            } else {
                0.040
            };
            t += Duration::from_secs_f64(step);
            pacing.record(t);
        }
        let snapshot = pacing.snapshot();
        assert_eq!(snapshot.window_frames, 100);
        assert!(
            (snapshot.p50_ms - 1000.0 / 120.0).abs() < 0.1,
            "{}",
            snapshot.p50_ms
        );
        assert!((snapshot.p95_ms - 20.0).abs() < 0.1, "{}", snapshot.p95_ms);
        assert!((snapshot.p99_ms - 40.0).abs() < 0.1, "{}", snapshot.p99_ms);
        assert!((snapshot.max_ms - 40.0).abs() < 0.1, "{}", snapshot.max_ms);
    }

    #[test]
    fn reset_drops_every_sample() {
        let base = Instant::now();
        let mut pacing = FramePacing::new();
        for frame in 0..10 {
            pacing.record(at(base, frame, 16.667));
        }
        pacing.reset();
        assert_eq!(pacing.snapshot(), FramePacingSnapshot::default());
        pacing.record(base);
        assert_eq!(pacing.snapshot().frames, 1);
    }

    #[test]
    fn percentile_uses_nearest_rank() {
        let sorted = [1.0, 2.0, 3.0, 4.0, 5.0];
        assert_eq!(percentile(&sorted, 50.0), 3.0);
        assert_eq!(percentile(&sorted, 95.0), 5.0);
        assert_eq!(percentile(&sorted, 0.0), 1.0);
        assert_eq!(percentile(&sorted, 100.0), 5.0);
    }
}
