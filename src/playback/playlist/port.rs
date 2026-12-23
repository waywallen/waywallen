use std::collections::HashMap;
use std::future::Future;
use std::pin::Pin;
use std::sync::Arc;
use std::time::Duration;

use crate::error::Result;
use crate::wallframe::routing::VideoPlayback;
use crate::wallframe::scheduler::DisplayId;
use tokio::sync::watch;

#[derive(Debug, Clone, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum TargetId {
    Display(DisplayId),
    Canvas(String),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Target {
    pub id: TargetId,
    pub display_ids: Vec<DisplayId>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ApplySource {
    Activation,
    Rotation,
    Jump,
    Step,
    Rebuild,
    Attach,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ApplyAssignment {
    pub entry_id: String,
    pub targets: Vec<TargetId>,
}

#[derive(Debug, Clone)]
pub struct ApplyRequest {
    pub source: ApplySource,
    pub assignments: Vec<ApplyAssignment>,
    pub first_frame_timeout: Option<Duration>,
}

type ApplyFuture = Pin<Box<dyn Future<Output = Result<()>> + Send>>;
type ApplyHandler = dyn Fn(ApplyRequest) -> ApplyFuture + Send + Sync;

type PlaybackFuture = Pin<Box<dyn Future<Output = HashMap<DisplayId, VideoPlayback>> + Send>>;

#[derive(Clone)]
pub(super) struct PlaybackPort {
    pub changes: watch::Receiver<()>,
    pub snapshot: Arc<dyn Fn(Vec<DisplayId>) -> PlaybackFuture + Send + Sync>,
    pub status_changed: Arc<dyn Fn() + Send + Sync>,
}

#[derive(Clone)]
pub struct ApplyPort {
    handler: Arc<ApplyHandler>,
    pub(super) playback: Option<PlaybackPort>,
}

impl ApplyPort {
    pub fn new<F, Fut>(handler: F) -> Self
    where
        F: Fn(ApplyRequest) -> Fut + Send + Sync + 'static,
        Fut: Future<Output = Result<()>> + Send + 'static,
    {
        Self {
            handler: Arc::new(move |request| Box::pin(handler(request))),
            playback: None,
        }
    }

    pub fn with_playback<F, Fut>(
        mut self,
        changes: watch::Receiver<()>,
        snapshot: F,
        status_changed: impl Fn() + Send + Sync + 'static,
    ) -> Self
    where
        F: Fn(Vec<DisplayId>) -> Fut + Send + Sync + 'static,
        Fut: Future<Output = HashMap<DisplayId, VideoPlayback>> + Send + 'static,
    {
        self.playback = Some(PlaybackPort {
            changes,
            snapshot: Arc::new(move |ids| Box::pin(snapshot(ids))),
            status_changed: Arc::new(status_changed),
        });
        self
    }

    pub async fn apply(&self, request: ApplyRequest) -> Result<()> {
        (self.handler)(request).await
    }
}
