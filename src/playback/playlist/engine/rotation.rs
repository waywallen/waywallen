use std::collections::{HashMap, HashSet};
use std::future::pending;
use std::sync::Arc;
use std::time::Duration;

use tokio::sync::{watch, Mutex};
use tokio::time::{sleep_until, Instant};

use super::{
    ApplyAssignment, ApplyPort, ApplyRequest, ApplySource, Definition, SessionData, SessionTarget,
    TargetId,
};
use crate::wallframe::routing::VideoPlayback;
use crate::wallframe::scheduler::DisplayId;

#[derive(Clone, Copy)]
enum Trigger {
    Interval(Option<Instant>),
    VideoEnd,
}

#[derive(Clone, Copy)]
pub(super) struct Clock {
    selected_at: Instant,
    trigger: Trigger,
}

impl Clock {
    pub(super) fn new(definition: &Definition) -> Self {
        let now = Instant::now();
        Self {
            selected_at: now,
            trigger: Self::interval(now, definition),
        }
    }

    fn interval(from: Instant, definition: &Definition) -> Trigger {
        let secs = definition.interval_secs;
        Trigger::Interval(
            (secs > 0 && !definition.items.is_empty())
                .then(|| from + Duration::from_secs(secs.into())),
        )
    }

    pub(super) fn deadline(&self) -> Option<Instant> {
        match self.trigger {
            Trigger::Interval(deadline) => deadline,
            Trigger::VideoEnd => None,
        }
    }

    pub(super) fn waiting_for_video_end(&self) -> bool {
        matches!(self.trigger, Trigger::VideoEnd)
    }

    fn poll<'a>(
        &mut self,
        definition: &Definition,
        videos: impl Iterator<Item = &'a VideoPlayback>,
        now: Instant,
    ) -> bool {
        let mut waiting = false;
        if definition.advance_on_video_end {
            for video in videos {
                if video
                    .finished_at
                    .is_some_and(|at| at > self.selected_at.into_std())
                {
                    self.selected_at = now;
                    self.trigger = Self::interval(now, definition);
                    return true;
                }
                // An already exhausted, non-looping renderer cannot signal another end.
                waiting |= !video.terminal;
            }
        }
        if waiting {
            self.trigger = Trigger::VideoEnd;
        } else if self.waiting_for_video_end() {
            self.trigger = Self::interval(now, definition);
        }
        if let Some(due) = self.deadline().filter(|due| *due <= now) {
            self.selected_at = now;
            self.trigger = Self::interval(due, definition);
            self.skip_missed(now, definition);
            return true;
        }
        false
    }

    fn skip_missed(&mut self, now: Instant, definition: &Definition) {
        if let Some(due) = self.deadline().filter(|due| *due <= now) {
            let secs = u64::from(definition.interval_secs);
            let periods = now.duration_since(due).as_secs() / secs + 1;
            self.trigger = Trigger::Interval(Some(due + Duration::from_secs(periods * secs)));
        }
    }
}

impl SessionTarget {
    fn videos<'a>(
        &'a self,
        snapshot: &'a HashMap<DisplayId, VideoPlayback>,
    ) -> impl Iterator<Item = &'a VideoPlayback> {
        self.display_ids
            .iter()
            .filter_map(|id| snapshot.get(id))
            .filter(|video| self.current.as_ref() == Some(&video.wallpaper_id))
    }
}

#[derive(Default)]
struct Schedule {
    deadline: Option<Instant>,
    status_changed: bool,
    assignments: Vec<ApplyAssignment>,
}

impl SessionData {
    pub(super) fn reset_clocks(&mut self) {
        self.shared_clock = Clock::new(&self.definition);
        for target in self.targets.values_mut() {
            target.clock = self.shared_clock;
        }
    }

    pub(super) fn reschedule_intervals(&mut self) {
        let trigger = Clock::interval(Instant::now(), &self.definition);
        for clock in std::iter::once(&mut self.shared_clock)
            .chain(self.targets.values_mut().map(|target| &mut target.clock))
        {
            if !clock.waiting_for_video_end() {
                clock.trigger = trigger;
            }
        }
    }

    fn schedule(&mut self, snapshot: &HashMap<DisplayId, VideoPlayback>, now: Instant) -> Schedule {
        let mut schedule = Schedule::default();
        if self.targets.is_empty() || self.definition.items.is_empty() {
            return schedule;
        }
        if self.definition.shared_timing() {
            let videos = self
                .targets
                .values()
                .flat_map(|target| target.videos(snapshot));
            let was_waiting = self.shared_clock.waiting_for_video_end();
            if self.shared_clock.poll(&self.definition, videos, now) {
                schedule.assignments = self.step_matching(1, |_| true);
            }
            schedule.status_changed = was_waiting != self.shared_clock.waiting_for_video_end();
            schedule.deadline = self.shared_clock.deadline();
        } else {
            let mut due = HashSet::<TargetId>::new();
            for (id, target) in &mut self.targets {
                let mut clock = target.clock;
                if clock.poll(&self.definition, target.videos(snapshot), now) {
                    due.insert(id.clone());
                }
                schedule.status_changed |=
                    clock.waiting_for_video_end() != target.clock.waiting_for_video_end();
                target.clock = clock;
                if let Some(deadline) = clock.deadline() {
                    schedule.deadline =
                        Some(schedule.deadline.map_or(deadline, |at| at.min(deadline)));
                }
            }
            if !due.is_empty() {
                schedule.assignments = self.step_matching(1, |id| due.contains(id));
            }
        }
        schedule
    }
}

pub(super) async fn run_playlist_rotator(
    data: Arc<Mutex<SessionData>>,
    mut apply: ApplyPort,
    mut changed: watch::Receiver<()>,
    mut shutdown: watch::Receiver<bool>,
) {
    let mut playback = apply.playback.take();
    while !*shutdown.borrow() {
        changed.borrow_and_update();
        let ids = {
            let data = data.lock().await;
            (playback.is_some()
                && data.definition.advance_on_video_end
                && !data.definition.items.is_empty())
            .then(|| data.display_ids())
        };
        let listening = ids.is_some();
        let snapshot = match (&mut playback, ids) {
            (Some(port), Some(ids)) => {
                port.changes.borrow_and_update();
                (port.snapshot)(ids).await
            }
            _ => HashMap::new(),
        };
        let schedule = {
            let mut data = data.lock().await;
            if changed.has_changed().unwrap_or(false)
                || listening
                    && playback
                        .as_ref()
                        .is_some_and(|port| port.changes.has_changed().unwrap_or(false))
            {
                continue;
            }
            data.schedule(&snapshot, Instant::now())
        };
        if !schedule.assignments.is_empty() {
            if let Err(error) = apply
                .apply(ApplyRequest {
                    source: ApplySource::Rotation,
                    assignments: schedule.assignments,
                    first_frame_timeout: None,
                })
                .await
            {
                log::warn!("playlist rotator apply failed: {error:#}");
            }
            let mut data = data.lock().await;
            if data.definition.shared_timing() {
                let SessionData {
                    shared_clock,
                    definition,
                    ..
                } = &mut *data;
                shared_clock.skip_missed(Instant::now(), definition);
            }
            continue;
        }
        if schedule.status_changed {
            if let Some(port) = &playback {
                (port.status_changed)();
            }
        }
        tokio::select! {
            _ = async {
                match schedule.deadline {
                    Some(due) => sleep_until(due).await,
                    None => pending().await,
                }
            } => (),
            result = changed.changed() => if result.is_err() { break; },
            result = async {
                match &mut playback {
                    Some(port) => port.changes.changed().await,
                    None => pending().await,
                }
            }, if listening => if result.is_err() { playback = None; },
            result = shutdown.changed() => if result.is_err() { break; },
        }
    }
}
