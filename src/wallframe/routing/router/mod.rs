use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::future::Future;
use std::pin::Pin;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use tokio::sync::{
    broadcast, broadcast::error::RecvError, mpsc, watch, Mutex as TokioMutex, Notify,
};
use tokio::task::JoinHandle;

/// Grace period an orphan renderer keeps running before it is killed.
/// Only granted to the last renderer while the daemon has zero displays.
const ORPHAN_REAP_TIMEOUT: Duration = Duration::from_secs(5);
const RESUME_RETRY_INITIAL: Duration = Duration::from_millis(100);
const RESUME_RETRY_SECOND: Duration = Duration::from_secs(2);
const RESUME_RETRY_THIRD: Duration = Duration::from_secs(5);
const RESUME_RETRY_MAX: Duration = Duration::from_secs(10);
const RUNTIME_WAITING_SOFT: Duration = Duration::from_secs(2);
const RUNTIME_PROGRESS_HARD: Duration = Duration::from_secs(10);
const RUNTIME_HEALTH_POLL: Duration = Duration::from_millis(500);

use crate::catalog::properties::{WallpaperDisplayOverrides, WallpaperLayoutOverride};
use crate::plugin::renderer_registry::RendererActivityMode;
use crate::settings::{
    AutoReplayPolicy, ColorAdjustments, PauseEffectConfig as StoredPauseEffectConfig,
    PauseEffectKind, ResolvedLayout, SettingsStore, TransitionConfig, TransitionKind,
};
use crate::wallframe::display::color::{color_transform, ColorTransform, IDENTITY};
use crate::wallframe::display::layout::FillMode;
use crate::wallframe::display::placement::{CanvasRect, CanvasSize};
use crate::wallframe::ipc::proto::{
    ControlMsg, ControlTransition, EventMsg, RENDERER_STATE_FIELD_CLEAR_COLOR,
    RENDERER_STATE_FIELD_RUNTIME_TAGS,
};
use crate::wallframe::renderer_manager::{
    DrmNode, PublishedPool, RendererHandle, RendererId, RendererManager, RendererRuntimeTag,
};
use crate::wallframe::scheduler::{
    CompositionConfig, DisplayId, DisplayInfo, DisplayMetrics, DisplayRole,
};

use super::auto_replay;
use super::table::{Link, LinkDstRect, LinkId, LinkProjection, LinkSrcRect, RoutingTable};
use super::window_observation;

mod auto_policy;
mod composition;
mod consumption;
mod deadline;
mod display_sync;
mod lifecycle;
mod render_size;
mod slot;
mod snapshot;

pub use composition::{
    ActiveRenderer, ApplyAssignment, ApplyReceipt, AssignmentActivation, AssignmentTarget,
};
use slot::{
    PendingRendererStart, RendererLifecycleEvent, RendererSlot, RendererStartCause,
    RendererTransition,
};
pub use slot::{RendererActivity, RendererExitSnapshot, RendererLifecycleState};
use snapshot::project_link;

/// Wire-translated event streamed from router to a display endpoint.
/// The endpoint owns translation to the on-the-wire `Event`.
pub enum DisplayOutEvent {
    SetWindowObservationConfig(window_observation::Config),
    SetColorTransform(ColorTransform),
    /// Bind this exact immutable pool using the display-local generation.
    Bind {
        renderer: Arc<RendererHandle>,
        pool: Arc<PublishedPool>,
        buffer_generation: u64,
        initial_config: CompositionConfig,
        content_token: ContentToken,
        presentation_config_generation: u64,
    },
    /// Retire the named buffer pool generation.
    Unbind {
        buffer_generation: u64,
    },
    /// Update composition geometry / clear color.
    SetCompositionConfig(CompositionConfig),
    /// Replace persistent presentation config and its current dynamic result.
    SetPresentationSnapshot(PresentationSnapshot),
    /// Update high-frequency presentation state for the current config.
    SetPresentationState(PresentationState),
    /// A frame is ready on `renderer` at `buffer_index` for the named
    /// generation. The endpoint pulls the matching sync_fd from the handle.
    Frame {
        renderer: Arc<RendererHandle>,
        buffer_generation: u64,
        buffer_index: u32,
        seq: u64,
        consumption: DisplayConsumptionPermit,
        member: Option<crate::wallframe::sync::FrameConsumerMember>,
    },
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct ContentToken(u64);

impl ContentToken {
    pub(crate) fn new(value: u64) -> Self {
        assert_ne!(value, 0, "display content token must be non-zero");
        Self(value)
    }

    pub fn get(self) -> u64 {
        self.0
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Hash)]
enum ContentIdentity {
    Wallpaper(String),
    Renderer(RendererId),
}

pub const PAUSE_EFFECT_CAP_BLUR: u32 = 1 << 0;
pub const PAUSE_EFFECT_CAPS_KNOWN: u32 = PAUSE_EFFECT_CAP_BLUR;
pub const TRANSITION_CAP_FADE: u32 = 1 << 0;
pub const TRANSITION_CAP_WIPE: u32 = 1 << 1;
pub const TRANSITION_CAP_GROW: u32 = 1 << 2;
pub const TRANSITION_CAPS_KNOWN: u32 =
    TRANSITION_CAP_FADE | TRANSITION_CAP_WIPE | TRANSITION_CAP_GROW;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ConsumerImportFailureKind {
    Unsupported,
    ResourceExhausted,
    BackendFailure,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ConsumerImportFailureOutcome {
    Retry { fourcc: u32, modifier: u64 },
    Stale,
    Terminal,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct BlurEffectConfig {
    pub radius: u32,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PauseEffectConfig {
    pub kind: PauseEffectKind,
    pub blur: BlurEffectConfig,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PauseEffectState {
    pub active: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PresentationConfig {
    pub generation: u64,
    pub pause_effect: PauseEffectConfig,
    pub transition: TransitionConfig,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PresentationState {
    pub generation: u64,
    pub config_generation: u64,
    pub pause_effect: PauseEffectState,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PresentationSnapshot {
    pub config: PresentationConfig,
    pub state: PresentationState,
}

#[derive(Clone)]
pub struct DisplayConsumptionPermit {
    current: Arc<AtomicU64>,
    epoch: u64,
}

impl DisplayConsumptionPermit {
    pub fn is_current(&self) -> bool {
        self.current.load(Ordering::Acquire) == self.epoch
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ResumeControl {
    Play { fade_ms: u32 },
    Unmute { fade_ms: u32 },
}

impl ResumeControl {
    fn from_message(message: &ControlMsg) -> Option<Self> {
        match message {
            ControlMsg::Play { transition } => Some(Self::Play {
                fade_ms: transition.fade_ms,
            }),
            ControlMsg::Unmute { transition } => Some(Self::Unmute {
                fade_ms: transition.fade_ms,
            }),
            _ => None,
        }
    }

    fn into_message(self) -> ControlMsg {
        match self {
            Self::Play { fade_ms } => ControlMsg::Play {
                transition: ControlTransition { fade_ms },
            },
            Self::Unmute { fade_ms } => ControlMsg::Unmute {
                transition: ControlTransition { fade_ms },
            },
        }
    }

    fn label(self) -> &'static str {
        match self {
            Self::Play { .. } => "play",
            Self::Unmute { .. } => "unmute",
        }
    }
}

fn lifecycle_control_label(message: &ControlMsg) -> &'static str {
    match message {
        ControlMsg::Pause { .. } => "pause",
        ControlMsg::Play { .. } => "play",
        ControlMsg::Mute { .. } => "mute",
        ControlMsg::Unmute { .. } => "unmute",
        _ => "control",
    }
}

#[derive(Debug, Clone, Copy)]
struct ResumeRetry {
    control: ResumeControl,
    failures: u32,
    generation: u64,
}

fn resume_retry_delay(failures: u32) -> Duration {
    match failures {
        0 | 1 => RESUME_RETRY_INITIAL,
        2 => RESUME_RETRY_SECOND,
        3 => RESUME_RETRY_THIRD,
        _ => RESUME_RETRY_MAX,
    }
}

/// Initial-registration payload from `display::endpoint::do_handshake`.
pub struct DisplayRegistration {
    pub role: DisplayRole,
    pub window_observation_caps: Option<u32>,
    pub name: String,
    /// Stable identifier persisted by the consumer (e.g. UUID4 stored in
    /// the shell extension config). Used as the settings key when present.
    pub instance_id: Option<String>,
    pub metrics: DisplayMetrics,
    pub pause_effect_caps: u32,
    pub transition_caps: u32,
    pub supports_color_transform: bool,
    pub consumer_caps: crate::wallframe::dma::negotiate::PeerCaps,
    pub window_state_flags: u32,
}

/// Returned from `register_display` — the assigned id plus the rx end
/// of the dispatcher's per-display channel.
pub struct DisplayHandle {
    pub id: DisplayId,
    pub session_id: crate::wallframe::sync::DisplaySessionId,
    pub presentation: PresentationSnapshot,
    pub rx: mpsc::UnboundedReceiver<DisplayOutEvent>,
}

/// Read-only view of a single (renderer → display) link for UI
/// consumers. Subset of `table::Link` that hides table-internal ids.
#[derive(Debug, Clone)]
pub struct DisplayLinkSnapshot {
    pub renderer_id: RendererId,
    pub z_order: i32,
    pub active: bool,
}

/// Transport-agnostic router event. The WebSocket API subscribes and
/// translates these into wire events.
#[derive(Debug, Clone)]
pub enum RouterEvent {
    /// A single display was added or its fields changed (links, size).
    /// Receivers should upsert by `snap.id`.
    DisplayUpsert(DisplaySnapshot),
    /// A display was unregistered. Receivers should drop the entry.
    DisplayRemoved(DisplayId),
    /// A batch mutation affected many displays — send the whole list
    /// as a single replace instead of N upserts.
    DisplaysReplace(Vec<DisplaySnapshot>),
    CanvasesReplace(CanvasCollectionSnapshot),
    /// A renderer was added or its runtime fields changed (status, fps).
    /// Receivers should upsert by `snap.id`.
    RendererUpsert(RendererSnapshot),
    /// A renderer was unregistered. Receivers should drop the entry.
    RendererRemoved(RendererId),
    /// A batch mutation affected many renderers — send the whole list
    /// as a single replace.
    RenderersReplace(Vec<RendererSnapshot>),
    /// A single library was added or its fields changed.
    LibraryUpsert(LibrarySnapshot),
    /// A library was removed.
    LibraryRemoved(i64),
    /// A batch mutation affected many libraries.
    LibrariesReplace(Vec<LibrarySnapshot>),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub enum WallpaperPresentationState {
    Stopped,
    Paused,
    Starting,
    Playing,
}

#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord)]
pub enum WallpaperPresentationTarget {
    Display(DisplayId),
    Canvas(String),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct WallpaperPresentationInfo {
    pub wallpaper_id: String,
    pub targets: Vec<WallpaperPresentationTarget>,
    pub state: WallpaperPresentationState,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct VideoPlayback {
    pub wallpaper_id: String,
    /// The most recent completion observed since this display joined the renderer.
    pub finished_at: Option<Instant>,
    /// A stopped video can be reused by a new display after its last completion.
    pub terminal: bool,
}

/// Read-only view of a registered library.
#[derive(Debug, Clone)]
pub struct LibrarySnapshot {
    pub settings: HashMap<String, String>,
    pub id: i64,
    pub name: String,
    pub path: String,
    pub plugin_name: String,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ManualLifecycleState {
    pub paused: bool,
    pub muted: bool,
    pub stopped: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub enum RuntimeConditionKind {
    Loading,
    Waiting,
    Hang,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub enum RuntimeConditionOrigin {
    Renderer,
    Display,
    Release,
}

#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord)]
pub struct RuntimeCondition {
    pub kind: RuntimeConditionKind,
    pub origin: RuntimeConditionOrigin,
    pub reason: String,
    pub related_renderer_id: Option<RendererId>,
    pub related_display_id: Option<DisplayId>,
}

/// Read-only view of a registered renderer. Returned from
/// `Router::snapshot_renderers`; mirrors UI-visible renderer fields.
#[derive(Debug, Clone)]
pub struct RendererSnapshot {
    pub id: RendererId,
    pub wp_type: String,
    pub name: String,
    pub state: RendererLifecycleState,
    pub pid: u32,
    pub drm_render_major: u32,
    pub drm_render_minor: u32,
    pub texture_width: u32,
    pub texture_height: u32,
    pub runtime_tags: Vec<RendererRuntimeTag>,
    pub conditions: Vec<RuntimeCondition>,
    /// Arrival cadence of the frames this renderer delivered. Zeroed until the
    /// first frame arrives.
    pub frame_pacing: crate::wallframe::renderer_manager::FramePacingSnapshot,
}

/// Read-only view of a registered display. Returned from
/// `Router::snapshot_displays`; carries metadata from DisplayInfo.
#[derive(Debug, Clone)]
pub struct DisplaySnapshot {
    pub role: DisplayRole,
    pub supports_color_transform: bool,
    pub window_observation_caps: Option<u32>,
    pub unsupported_window_exclusions: u32,
    pub id: DisplayId,
    pub manual_paused: bool,
    pub effective_paused: bool,
    pub name: String,
    /// Stable per-display key advertised by v4 consumers, used as the
    /// settings store key for layout overrides.
    pub instance_id: Option<String>,
    pub settings_key: String,
    pub width: u32,
    pub height: u32,
    pub refresh_mhz: u32,
    pub links: Vec<DisplayLinkSnapshot>,
    pub drm_render_major: u32,
    pub drm_render_minor: u32,
    pub display_layout: ResolvedLayout,
    pub effective_layout: ResolvedLayout,
    pub effective_layout_source: LayoutSource,
    pub canvas_id: Option<String>,
    pub canvas_rect: Option<CanvasRect>,
    pub canvas_overlap_count: u32,
    pub selectable_target: bool,
    pub conditions: Vec<RuntimeCondition>,
}

#[derive(Debug, Clone)]
pub struct CanvasMemberSnapshot {
    pub settings_key: String,
    pub rect: CanvasRect,
    pub effective_rect: CanvasRect,
    pub display_ids: Vec<DisplayId>,
    pub minimum_scale_to: Option<CanvasSize>,
    pub aspect_locked: bool,
}

#[derive(Debug, Clone)]
pub struct CanvasSnapshot {
    pub id: String,
    pub name: String,
    pub members: Vec<CanvasMemberSnapshot>,
    pub extent: Option<CanvasRect>,
    pub layout_override: Option<crate::settings::CanvasLayoutPrefs>,
    pub effective_layout: ResolvedLayout,
    pub wallpaper_id: Option<String>,
    pub revision: u64,
}

#[derive(Debug, Clone)]
pub struct CanvasCollectionSnapshot {
    pub canvases: Vec<CanvasSnapshot>,
    pub revision: u64,
}

#[derive(Debug, Clone, PartialEq, Eq, Hash)]
pub enum ConfigTargetId {
    Display(DisplayId),
    Canvas(String),
}

#[derive(Debug, Clone)]
pub struct ResolvedConfigMember {
    pub display_id: DisplayId,
    pub rect: Option<CanvasRect>,
}

#[derive(Debug, Clone)]
pub struct ResolvedConfigTarget {
    pub id: ConfigTargetId,
    pub members: Vec<ResolvedConfigMember>,
    pub extent: Option<CanvasRect>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LayoutSource {
    Global,
    Display,
    Wallpaper,
    Canvas,
}

#[derive(Clone)]
struct DisplayBinding {
    renderer: Arc<RendererHandle>,
    pool: Arc<PublishedPool>,
    wire_generation: u64,
    content_token: ContentToken,
    awaiting_initial_frame: bool,
    // Delivery only. A color change must never create playback demand.
    awaiting_color_frame: bool,
    // A cached bind replay can precede its queued FrameReady event.
    last_frame_seq: Option<u64>,
}

struct DisplayState {
    window_observation: window_observation::State,
    info: DisplayInfo,
    session_id: crate::wallframe::sync::DisplaySessionId,
    /// DRM render-node id of the consumer's GPU. Compared against
    /// `RendererHandle::gpu` during DMA-BUF negotiation.
    gpu: DrmNode,
    tx: mpsc::UnboundedSender<DisplayOutEvent>,
    binding: Option<DisplayBinding>,
    next_wire_buffer_generation: u64,
    consumer_caps: crate::wallframe::dma::negotiate::PeerCaps,
    failed_binding_generation: Option<u64>,
    pause_effect_caps: u32,
    transition_caps: u32,
    /// Last published matrix, or None for clients without the capability.
    color_transform: Option<ColorTransform>,
    presentation: PresentationSnapshot,
    accepted: bool,
    /// Per-display auto replay machine driven by display facts and
    /// the resolved rule policy.
    auto_replay: auto_replay::State,
    consumption_epoch: Arc<AtomicU64>,
    manual_paused: bool,
    auto_paused: bool,
    global_paused: bool,
    resume_frame_requested: bool,
    published_pause: Option<(bool, bool)>,
}

#[derive(Clone)]
struct ReleaseWaitFact {
    consumer: crate::wallframe::sync::FrameConsumerIdentity,
    state: crate::wallframe::sync::ReleaseWaitState,
    since: Instant,
}

impl DisplayState {
    fn send_colors(&mut self, matrix: ColorTransform) -> bool {
        let Some(current) = self.color_transform.as_mut() else {
            return false;
        };
        if *current == matrix {
            return false;
        }
        *current = matrix;
        let _ = self.tx.send(DisplayOutEvent::SetColorTransform(matrix));
        true
    }

    fn consumption_permit(&self) -> DisplayConsumptionPermit {
        DisplayConsumptionPermit {
            current: Arc::clone(&self.consumption_epoch),
            epoch: self.consumption_epoch.load(Ordering::Acquire),
        }
    }

    fn invalidate_consumption(&self) {
        self.consumption_epoch.fetch_add(1, Ordering::AcqRel);
    }
}

fn evaluate_renderer_conditions(
    now: Instant,
    renderer_id: &str,
    activity: RendererActivity,
    has_audience: bool,
    activity_mode: RendererActivityMode,
    progress: crate::wallframe::renderer_manager::RendererProgressSnapshot,
    release_waits: impl Iterator<Item = ReleaseWaitFact>,
    poisoned: Option<&crate::wallframe::sync::FrameConsumerIdentity>,
) -> Vec<RuntimeCondition> {
    let mut conditions = Vec::new();
    if progress.first_frame_at.is_none() {
        conditions.push(RuntimeCondition {
            kind: RuntimeConditionKind::Loading,
            origin: RuntimeConditionOrigin::Renderer,
            reason: "first_frame".to_owned(),
            related_renderer_id: Some(renderer_id.to_owned()),
            related_display_id: None,
        });
    }

    let oldest_wait = release_waits.min_by_key(|wait| wait.since);
    if let Some(wait) = oldest_wait {
        let _state = wait.state;
        let age = now.saturating_duration_since(wait.since);
        if age >= RUNTIME_WAITING_SOFT {
            conditions.push(RuntimeCondition {
                kind: RuntimeConditionKind::Waiting,
                origin: RuntimeConditionOrigin::Release,
                reason: "consumer_release".to_owned(),
                related_renderer_id: Some(renderer_id.to_owned()),
                related_display_id: Some(wait.consumer.display_id),
            });
        }
        if age >= RUNTIME_PROGRESS_HARD {
            conditions.push(RuntimeCondition {
                kind: RuntimeConditionKind::Hang,
                origin: RuntimeConditionOrigin::Release,
                reason: "consumer_release".to_owned(),
                related_renderer_id: Some(renderer_id.to_owned()),
                related_display_id: Some(wait.consumer.display_id),
            });
        }
    }

    if activity_mode == RendererActivityMode::Continuous
        && activity == RendererActivity::Playing
        && has_audience
    {
        let last_progress = progress
            .last_frame_at
            .or(progress.bind_at)
            .unwrap_or(progress.registered_at);
        if now.saturating_duration_since(last_progress) >= RUNTIME_PROGRESS_HARD {
            conditions.push(RuntimeCondition {
                kind: RuntimeConditionKind::Hang,
                origin: RuntimeConditionOrigin::Renderer,
                reason: "frame_progress".to_owned(),
                related_renderer_id: Some(renderer_id.to_owned()),
                related_display_id: None,
            });
        }
    }

    if let Some(consumer) = poisoned {
        conditions.push(RuntimeCondition {
            kind: RuntimeConditionKind::Hang,
            origin: RuntimeConditionOrigin::Release,
            reason: "generation_poisoned".to_owned(),
            related_renderer_id: Some(renderer_id.to_owned()),
            related_display_id: Some(consumer.display_id),
        });
    }
    conditions.sort();
    conditions.dedup();
    conditions
}

struct Inner {
    table: RoutingTable,
    renderer_slots: HashMap<RendererId, RendererSlot>,
    displays: HashMap<DisplayId, DisplayState>,
    disconnected_assignments: HashMap<String, RendererId>,
    ambiguous_display_keys: HashSet<String>,
    renderer_tasks: HashMap<RendererId, JoinHandle<()>>,
    renderer_manual_paused: HashSet<RendererId>,
    resume_retries: HashMap<RendererId, ResumeRetry>,
    resume_retry_tasks: HashMap<RendererId, JoinHandle<()>>,
    next_start_token: u64,
    next_resume_retry_generation: u64,
    global_auto_replay: auto_replay::State,
    auto_effects: auto_replay::Effects,
    auto_stopped_renderers: HashSet<RendererId>,
    /// Set when the screen-saver / lock-screen is active.
    session_locked: bool,
    /// Set when the current login session is inactive.
    session_inactive: bool,
    /// Set when GameMode is active.
    gamemode: bool,
    on_battery: bool,
    /// User-requested global pause state. This shares the same
    /// daemon-owned lifecycle path as auto replay.
    manual_paused: bool,
    manual_muted: bool,
    manual_stopped: bool,
    other_playback_active: bool,
    /// Pending orphan-reap timers, keyed by renderer id. Inserted by
    /// `mark_orphan` and cleared by `cancel_orphan_timer`.
    orphan_timers: HashMap<RendererId, JoinHandle<()>>,
    /// Per-renderer set of (display_id, buffer_generation) pairs we've
    /// emitted `Unbind` for and are waiting to be acked.
    unbind_acks_pending: HashMap<RendererId, HashSet<(DisplayId, u64)>>,
    wallpaper_layout_overrides: HashMap<RendererId, WallpaperLayoutOverride>,
    release_waits: HashMap<
        RendererId,
        HashMap<crate::wallframe::sync::FrameConsumerIdentity, ReleaseWaitFact>,
    >,
    generation_poisoned: HashMap<RendererId, crate::wallframe::sync::FrameConsumerIdentity>,
    renderer_conditions: HashMap<RendererId, Vec<RuntimeCondition>>,
    display_conditions: HashMap<DisplayId, Vec<RuntimeCondition>>,
    generation_recoveries: HashSet<RendererId>,
    next_display_id: u64,
    next_display_session_id: crate::wallframe::sync::DisplaySessionId,
    next_config_generation: u64,
    content_tokens: HashMap<ContentIdentity, ContentToken>,
    next_content_token: u64,
}

impl Inner {
    fn renderer_ids_by_wallpaper(&self, wallpaper_id: &str) -> Vec<RendererId> {
        let mut ids = self
            .renderer_slots
            .iter()
            .filter(|(_, slot)| slot.wallpaper_id.as_deref() == Some(wallpaper_id))
            .map(|(id, _)| id.clone())
            .collect::<Vec<_>>();
        ids.sort();
        ids
    }

    // A replacement starts unassigned. Snapshot both groups after startup so
    // edits made while the renderer was starting survive the handover.
    fn inherit_wallpaper_settings(&mut self, old_id: &str, new_id: &str) {
        let Some(old) = self.renderer_slots.get(old_id) else {
            return;
        };
        let (wallpaper_id, colors) = (old.wallpaper_id.clone(), old.wallpaper_colors);
        let Some(new) = self.renderer_slots.get_mut(new_id) else {
            return;
        };
        new.wallpaper_id = wallpaper_id;
        new.wallpaper_colors = colors;
        if let Some(layout) = self.wallpaper_layout_overrides.get(old_id).copied() {
            self.wallpaper_layout_overrides
                .insert(new_id.to_owned(), layout);
        } else {
            self.wallpaper_layout_overrides.remove(new_id);
        }
    }

    fn auto_stops_renderer(&self, renderer_id: &str) -> bool {
        self.auto_effects.stop
            || self
                .table
                .links_for_renderer(renderer_id)
                .iter()
                .any(|link| {
                    self.displays
                        .get(&link.display_id)
                        .is_some_and(|display| display.auto_replay.effects().stop_local)
                })
    }

    fn content_token_for_renderer(&mut self, renderer_id: &str) -> ContentToken {
        let identity = self
            .renderer_slots
            .get(renderer_id)
            .and_then(|slot| slot.wallpaper_id.clone())
            .map(ContentIdentity::Wallpaper)
            .unwrap_or_else(|| ContentIdentity::Renderer(renderer_id.to_owned()));
        if let Some(token) = self.content_tokens.get(&identity) {
            return *token;
        }
        self.next_content_token = self
            .next_content_token
            .checked_add(1)
            .expect("display content token exhausted");
        let token = ContentToken::new(self.next_content_token);
        self.content_tokens.insert(identity, token);
        token
    }
}

pub struct Router {
    inner: TokioMutex<Inner>,
    lifecycle_lock: TokioMutex<()>,
    /// Renderer manager used for pause/play lifecycle control.
    mgr: Arc<RendererManager>,
    /// Fan-out channel for `RouterEvent`s. Always present; `send` errors
    /// when there are no subscribers are logged at debug and ignored.
    events_tx: broadcast::Sender<RouterEvent>,
    playback_tx: watch::Sender<()>,
    /// Settings store used to resolve per-display fillmode/align when
    /// computing composition config. Set once at startup.
    settings: std::sync::OnceLock<Arc<SettingsStore>>,
    /// Wakes any task currently inside `await_unbind_acks_for` whenever
    /// `record_ack_unbind` mutates `unbind_acks_pending`.
    unbind_ack_notify: Notify,
    deadlines: deadline::DeadlineScheduler,
    render_size_lock: tokio::sync::Mutex<()>,
}

impl Router {
    pub async fn spawn_renderer(
        self: &Arc<Self>,
        request: crate::wallframe::renderer_manager::SpawnRequest,
    ) -> crate::error::Result<RendererId> {
        self.spawn_unassigned_renderer(request).await
    }

    pub async fn forward_pointer_motion(
        &self,
        display_id: DisplayId,
        renderer_id: &str,
        event: crate::wallframe::ipc::proto::PointerMotion,
    ) -> crate::error::Result<()> {
        self.mgr
            .send_display_pointer_motion(renderer_id, display_id, event)
            .await
    }

    pub async fn forward_pointer_button(
        &self,
        renderer_id: &str,
        event: crate::wallframe::ipc::proto::PointerButton,
    ) -> crate::error::Result<()> {
        self.mgr.send_pointer_button(renderer_id, event).await
    }

    pub async fn forward_pointer_axis(
        &self,
        renderer_id: &str,
        event: crate::wallframe::ipc::proto::PointerAxis,
    ) -> crate::error::Result<()> {
        self.mgr.send_pointer_axis(renderer_id, event).await
    }

    pub fn new(mgr: Arc<RendererManager>) -> Arc<Self> {
        let (events_tx, _) = broadcast::channel(128);
        let (playback_tx, _) = watch::channel(());
        let (deadlines, mut deadline_events) = deadline::DeadlineScheduler::start();
        let router = Arc::new(Self {
            inner: TokioMutex::new(Inner {
                table: RoutingTable::with_binding_changes(playback_tx.clone()),
                renderer_slots: HashMap::new(),
                displays: HashMap::new(),
                disconnected_assignments: HashMap::new(),
                ambiguous_display_keys: HashSet::new(),
                renderer_tasks: HashMap::new(),
                renderer_manual_paused: HashSet::new(),
                resume_retries: HashMap::new(),
                resume_retry_tasks: HashMap::new(),
                next_start_token: 0,
                next_resume_retry_generation: 0,
                orphan_timers: HashMap::new(),
                unbind_acks_pending: HashMap::new(),
                wallpaper_layout_overrides: HashMap::new(),
                release_waits: HashMap::new(),
                generation_poisoned: HashMap::new(),
                renderer_conditions: HashMap::new(),
                display_conditions: HashMap::new(),
                generation_recoveries: HashSet::new(),
                next_display_id: 0,
                next_display_session_id: 0,
                next_config_generation: 0,
                content_tokens: HashMap::new(),
                next_content_token: 0,
                global_auto_replay: auto_replay::State::new(),
                auto_effects: auto_replay::Effects::default(),
                auto_stopped_renderers: HashSet::new(),
                session_locked: false,
                session_inactive: false,
                gamemode: false,
                on_battery: false,
                manual_paused: false,
                manual_muted: false,
                manual_stopped: false,
                other_playback_active: false,
            }),
            lifecycle_lock: TokioMutex::new(()),
            mgr,
            events_tx,
            playback_tx,
            settings: std::sync::OnceLock::new(),
            unbind_ack_notify: Notify::new(),
            deadlines,
            render_size_lock: tokio::sync::Mutex::new(()),
        });
        let weak = Arc::downgrade(&router);
        tokio::spawn(async move {
            while let Some(event) = deadline_events.recv().await {
                let Some(router) = weak.upgrade() else {
                    return;
                };
                router.on_deadline_reached(event).await;
            }
        });
        router
    }

    pub fn start_process_exit_listener(
        self: &Arc<Self>,
        mut exits: tokio::sync::mpsc::UnboundedReceiver<
            crate::wallframe::renderer_manager::RendererProcessExit,
        >,
    ) {
        let router = Arc::downgrade(self);
        tokio::spawn(async move {
            while let Some(exit) = exits.recv().await {
                let Some(router) = router.upgrade() else {
                    return;
                };
                router.on_renderer_process_exit(exit).await;
            }
        });
    }

    /// Wire the daemon's `SettingsStore` so `sync_display` can resolve
    /// per-display layout when projecting composition config.
    pub fn attach_settings(self: &Arc<Self>, settings: Arc<SettingsStore>) {
        if self.settings.set(settings).is_err() {
            log::warn!("router: attach_settings called twice; ignoring second call");
        }
    }

    /// Resolve effective layout for a display, defaulting to identity
    /// when settings have not been attached.
    fn resolved_layout(&self, info: &DisplayInfo) -> ResolvedLayout {
        let Some(s) = self.settings.get() else {
            return ResolvedLayout {
                fillmode: FillMode::default(),
                location: Default::default(),
                rotation: Default::default(),
                flip: Default::default(),
            };
        };
        if let Some(iid) = info.instance_id.as_deref() {
            if info.role == DisplayRole::LockScreen || s.display_prefs(iid).is_some() {
                return s.resolved_layout(iid);
            }
            // No instance_id-keyed entry yet — fall back to the legacy
            // name-keyed entry so old config keeps working.
        }
        s.resolved_layout(&info.name)
    }

    fn resolved_layout_default(&self) -> ResolvedLayout {
        ResolvedLayout {
            fillmode: FillMode::default(),
            location: Default::default(),
            rotation: Default::default(),
            flip: Default::default(),
        }
    }

    fn resolved_layout_for_renderer(
        &self,
        info: &DisplayInfo,
        renderer_id: &str,
        inner: &Inner,
    ) -> ResolvedLayout {
        inner
            .wallpaper_layout_overrides
            .get(renderer_id)
            .copied()
            .unwrap_or_default()
            .apply_to(self.resolved_layout(info))
    }

    fn display_layout_source(&self, info: &DisplayInfo) -> LayoutSource {
        let Some(s) = self.settings.get() else {
            return LayoutSource::Global;
        };
        let prefs = if let Some(iid) = info.instance_id.as_deref() {
            s.display_prefs(iid).or_else(|| {
                (info.role == DisplayRole::Desktop)
                    .then(|| s.display_prefs(&info.name))
                    .flatten()
            })
        } else {
            s.display_prefs(&info.name)
        };
        if prefs.as_ref().is_some_and(|p| {
            p.fillmode.is_some()
                || p.location.is_some()
                || p.align.is_some()
                || p.rotation.is_some()
                || p.flip.is_some()
        }) {
            LayoutSource::Display
        } else {
            LayoutSource::Global
        }
    }

    fn canvas_for_info(
        &self,
        info: &DisplayInfo,
    ) -> Option<(String, crate::settings::CanvasPrefs)> {
        self.settings
            .get()?
            .canvas_for_member(Self::settings_key_for(info))
    }

    fn effective_canvas(
        inner: &Inner,
        mut canvas: crate::settings::CanvasPrefs,
    ) -> crate::settings::CanvasPrefs {
        for (key, member) in &mut canvas.members {
            if let Some(actual) = Self::canvas_member_minimum_scale_to_locked(inner, key) {
                match crate::settings::reconcile_canvas_member_runtime_size(
                    member.rect.size(),
                    actual,
                    member.aspect_locked,
                ) {
                    Ok(size) => {
                        member.rect.width = size.width;
                        member.rect.height = size.height;
                    }
                    Err(error) => {
                        log::warn!("canvas member '{key}' runtime size is invalid: {error}")
                    }
                }
            }
        }
        canvas
    }

    fn canvas_id_for_link(link: &Link) -> Option<String> {
        match &link.projection {
            LinkProjection::Independent => None,
            LinkProjection::Canvas { canvas_id, .. } => Some(canvas_id.clone()),
        }
    }

    fn canvas_layout_for_link(link: &Link) -> Option<ResolvedLayout> {
        match &link.projection {
            LinkProjection::Independent => None,
            LinkProjection::Canvas { layout, .. } => Some(*layout),
        }
    }

    fn refresh_canvas_locked(&self, inner: &mut Inner, canvas_id: &str) -> Vec<DisplayId> {
        let links = inner
            .table
            .all_links()
            .into_iter()
            .filter(|link| Self::canvas_id_for_link(link).as_deref() == Some(canvas_id))
            .collect::<Vec<_>>();
        let Some(settings) = self.settings.get() else {
            return Vec::new();
        };
        let Some(canvas) = settings.canvas(canvas_id) else {
            for link in &links {
                inner.table.set_projection_independent(link.id);
            }
            return links.into_iter().map(|link| link.display_id).collect();
        };
        let canvas = Self::effective_canvas(inner, canvas);
        let extent = crate::wallframe::display::placement::union(
            canvas.members.values().map(|member| member.rect),
        );
        let mut affected = Vec::new();
        for link in links {
            let Some(info) = inner
                .displays
                .get(&link.display_id)
                .map(|display| &display.info)
            else {
                continue;
            };
            let key = Self::settings_key_for(info);
            match (extent, canvas.members.get(key)) {
                (Some(extent), Some(member)) => {
                    let inherited = inner
                        .wallpaper_layout_overrides
                        .get(&link.renderer_id)
                        .copied()
                        .unwrap_or_default()
                        .apply_to(settings.resolved_global_layout());
                    let layout = settings.resolved_canvas_layout(canvas_id, inherited);
                    inner.table.update_canvas_projection(
                        link.id,
                        canvas_id.to_string(),
                        extent,
                        member.rect,
                        layout,
                    );
                }
                _ => {
                    inner.table.set_projection_independent(link.id);
                }
            }
            affected.push(link.display_id);
        }
        affected
    }

    pub async fn canvas_configs_changed(
        self: &Arc<Self>,
        canvas_ids: impl IntoIterator<Item = String>,
    ) {
        let mut affected = {
            let mut inner = self.inner.lock().await;
            canvas_ids
                .into_iter()
                .flat_map(|canvas_id| self.refresh_canvas_locked(&mut inner, &canvas_id))
                .collect::<Vec<_>>()
        };
        affected.sort_unstable();
        affected.dedup();
        self.resync_display_compositions(affected).await;
        self.emit(RouterEvent::DisplaysReplace(self.snapshot_displays().await));
        self.emit(RouterEvent::CanvasesReplace(self.snapshot_canvases().await));
    }

    pub async fn publish_canvas_snapshot(self: &Arc<Self>) {
        self.emit(RouterEvent::CanvasesReplace(self.snapshot_canvases().await));
    }

    /// Settings TOML key used for this display's persistent prefs.
    /// Prefers stable `instance_id`; falls back to display name.
    fn settings_key_for(info: &DisplayInfo) -> &str {
        info.instance_id.as_deref().unwrap_or(&info.name)
    }

    fn resolved_auto_replay(&self, info: &DisplayInfo) -> AutoReplayPolicy {
        let Some(s) = self.settings.get() else {
            return AutoReplayPolicy::default();
        };
        let key = info
            .instance_id
            .as_deref()
            .filter(|iid| info.role == DisplayRole::LockScreen || s.display_prefs(iid).is_some())
            .unwrap_or(&info.name);
        let mut policy = s.resolved_auto_replay(key);
        if info.role == DisplayRole::LockScreen {
            policy.window_exclusions = Default::default();
        }
        policy
    }

    fn resolved_pause_effect(&self, pause_effect_caps: u32) -> PauseEffectConfig {
        let stored = self
            .settings
            .get()
            .map(|settings| settings.global().pause_effect)
            .unwrap_or_else(StoredPauseEffectConfig::default)
            .effective();
        let kind = if stored.kind == PauseEffectKind::Blur
            && pause_effect_caps & PAUSE_EFFECT_CAP_BLUR != 0
        {
            PauseEffectKind::Blur
        } else {
            PauseEffectKind::None
        };
        PauseEffectConfig {
            kind,
            blur: BlurEffectConfig {
                radius: if kind == PauseEffectKind::Blur {
                    stored.blur.radius
                } else {
                    crate::settings::DEFAULT_BLUR_EFFECT_RADIUS
                },
            },
        }
    }

    fn resolved_transition(&self, transition_caps: u32) -> TransitionConfig {
        let stored = self
            .settings
            .get()
            .map(|settings| settings.global().transition)
            .unwrap_or_default()
            .effective();
        let supported = |kind| {
            let cap = match kind {
                TransitionKind::None => return true,
                TransitionKind::Fade => TRANSITION_CAP_FADE,
                TransitionKind::Wipe => TRANSITION_CAP_WIPE,
                TransitionKind::Grow => TRANSITION_CAP_GROW,
            };
            transition_caps & cap != 0
        };
        // A consumer that cannot draw the configured shape still gets a fade.
        let kind = if supported(stored.kind) {
            stored.kind
        } else if supported(TransitionKind::Fade) {
            TransitionKind::Fade
        } else {
            TransitionKind::None
        };
        TransitionConfig { kind, ..stored }
    }

    fn pause_effect_active(inner: &Inner, display: &DisplayState, kind: PauseEffectKind) -> bool {
        if kind == PauseEffectKind::None {
            return false;
        }
        let Some(binding) = display.binding.as_ref() else {
            return false;
        };
        display.display_paused()
            || inner
                .renderer_slots
                .get(&binding.renderer.id)
                .is_some_and(|slot| slot.state.activity() == Some(RendererActivity::Paused))
    }

    fn resolved_audio_fade_ms(&self) -> u32 {
        self.settings
            .get()
            .map(|s| s.global().effective_audio_fade_ms())
            .unwrap_or(crate::settings::DEFAULT_AUDIO_FADE_MS)
    }

    /// Set or clear per-display layout fields. `None` for a field
    /// means "no change"; explicit clear flags unset persisted fields.
    pub async fn set_display_layout(
        self: &Arc<Self>,
        display_id: Option<DisplayId>,
        display_name: String,
        new_fillmode: Option<crate::wallframe::display::layout::FillMode>,
        new_location: Option<crate::wallframe::display::layout::Location>,
        new_align: Option<crate::wallframe::display::layout::Align>,
        new_rotation: Option<crate::wallframe::display::layout::Rotation>,
        clear_fillmode: bool,
        clear_align: bool,
        clear_rotation: bool,
        new_flip: Option<crate::wallframe::display::layout::Flip>,
        clear_flip: bool,
    ) -> Option<DisplayId> {
        let Some(settings) = self.settings.get().cloned() else {
            log::warn!(
                "router: set_display_layout({display_name}) called before settings attached"
            );
            return None;
        };
        let Some((target_id, key)) = self
            .resolve_display_mutation_target(display_id, &display_name, "set_display_layout")
            .await
        else {
            return None;
        };
        settings.update(|s| {
            let entry = s.displays.entry(key.clone()).or_default();
            if clear_fillmode {
                entry.fillmode = None;
            }
            if let Some(v) = new_fillmode {
                entry.fillmode = Some(v);
            }
            if clear_align {
                entry.location = None;
                entry.align = None;
            }
            if let Some(v) = new_location {
                entry.location = Some(v);
                entry.align = None;
            }
            if let Some(v) = new_align {
                if new_location.is_none() {
                    entry.align = Some(v);
                    entry.location = None;
                }
            }
            if clear_rotation {
                entry.rotation = None;
            }
            if let Some(v) = new_rotation {
                entry.rotation = Some(v);
            }
            if clear_flip {
                entry.flip = None;
            } else if let Some(v) = new_flip {
                entry.flip = Some(v);
            }
            // Prune empty entry to keep the on-disk file tidy.
            if entry.is_empty() {
                s.displays.remove(&key);
            }
        });
        self.resync_display_composition(target_id).await;
        if let Some(snap) = self.snapshot_display(target_id).await {
            self.emit(RouterEvent::DisplayUpsert(snap));
        }
        Some(target_id)
    }

    pub async fn set_canvas_layout(
        self: &Arc<Self>,
        canvas_id: &str,
        new_fillmode: Option<crate::wallframe::display::layout::FillMode>,
        new_location: Option<crate::wallframe::display::layout::Location>,
        new_rotation: Option<crate::wallframe::display::layout::Rotation>,
        clear_fillmode: bool,
        clear_location: bool,
        clear_rotation: bool,
        new_flip: Option<crate::wallframe::display::layout::Flip>,
        clear_flip: bool,
    ) -> crate::error::Result<()> {
        let settings = self.settings.get().ok_or_else(|| {
            crate::error::Error::FailedPrecondition("settings are not attached".to_string())
        })?;
        let mut layout = settings
            .canvas(canvas_id)
            .ok_or_else(|| crate::error::Error::CanvasNotFound(canvas_id.to_string()))?
            .layout
            .unwrap_or_default();
        if clear_fillmode {
            layout.fillmode = None;
        }
        if let Some(fillmode) = new_fillmode {
            layout.fillmode = Some(fillmode);
        }
        if clear_location {
            layout.location = None;
        }
        if let Some(location) = new_location {
            layout.location = Some(location);
        }
        if clear_rotation {
            layout.rotation = None;
        }
        if let Some(rotation) = new_rotation {
            layout.rotation = Some(rotation);
        }
        if clear_flip {
            layout.flip = None;
        } else if let Some(flip) = new_flip {
            layout.flip = Some(flip);
        }
        let layout = (!layout.is_empty()).then_some(layout);
        if settings.set_canvas_layout(canvas_id, layout)? {
            self.canvas_configs_changed([canvas_id.to_string()]).await;
        }
        Ok(())
    }

    pub async fn set_display_alias(
        self: &Arc<Self>,
        display_id: Option<DisplayId>,
        display_name: String,
        new_alias: Option<String>,
        clear: bool,
    ) -> Option<DisplayId> {
        let Some(settings) = self.settings.get().cloned() else {
            log::warn!("router: set_display_alias({display_name}) called before settings attached");
            return None;
        };
        let Some((target_id, key)) = self
            .resolve_display_mutation_target(display_id, &display_name, "set_display_alias")
            .await
        else {
            return None;
        };
        settings.update(|s| {
            let entry = s.displays.entry(key.clone()).or_default();
            if clear {
                entry.alias = None;
            }
            if let Some(v) = new_alias {
                let trimmed = v.trim();
                entry.alias = if trimmed.is_empty() {
                    None
                } else {
                    Some(trimmed.to_string())
                };
            }
            if entry.is_empty() {
                s.displays.remove(&key);
            }
        });
        if let Some(snap) = self.snapshot_display(target_id).await {
            self.emit(RouterEvent::DisplayUpsert(snap));
        }
        Some(target_id)
    }

    /// Re-emit composition config before asking each affected renderer
    /// for one current frame. Each display's outbound channel preserves
    /// this order.
    async fn resync_display_compositions(
        self: &Arc<Self>,
        display_ids: impl IntoIterator<Item = DisplayId>,
    ) {
        let display_ids: HashSet<DisplayId> = display_ids.into_iter().collect();
        let mut renderer_requests: HashMap<String, u64> = HashMap::new();
        let mut inner = self.inner.lock().await;
        for display_id in display_ids {
            if !inner.displays.contains_key(&display_id) {
                continue;
            }
            let display_links = inner.table.links_for_display(display_id);
            let target = display_links.into_iter().find(|l| l.enabled).and_then(|l| {
                let binding = inner.displays.get(&display_id)?.binding.as_ref()?;
                (binding.renderer.id == l.renderer_id).then(|| {
                    (
                        l,
                        Arc::clone(&binding.pool),
                        binding.wire_generation,
                        binding.renderer.id.clone(),
                    )
                })
            });
            let Some((link, pool, buffer_generation, renderer_id)) = target else {
                continue;
            };
            inner.next_config_generation += 1;
            let cfg_gen = inner.next_config_generation;
            let info = inner.displays.get(&display_id).unwrap().info.clone();
            let layout = self.resolved_layout_for_renderer(&info, &link.renderer_id, &inner);
            let reference = inner
                .table
                .get_renderer(&renderer_id)
                .and_then(|handle| handle.render_target_capabilities())
                .map(|caps| caps.reference);
            let cfg = project_link(
                &link,
                &pool,
                &info,
                cfg_gen,
                buffer_generation,
                &layout,
                reference,
            );
            if let Some(state) = inner.displays.get(&display_id) {
                if state
                    .tx
                    .send(DisplayOutEvent::SetCompositionConfig(cfg))
                    .is_ok()
                {
                    renderer_requests
                        .entry(renderer_id)
                        .and_modify(|generation| *generation = (*generation).max(cfg_gen))
                        .or_insert(cfg_gen);
                }
            }
        }
        drop(inner);

        for (renderer_id, config_generation) in renderer_requests {
            if let Err(error) = self.mgr.request_frame(&renderer_id).await {
                log::warn!(
                    "router: request current frame from renderer {renderer_id} after composition config generation {config_generation}: {error}"
                );
            }
        }
        self.reconcile_render_targets().await;
    }

    async fn resync_display_composition(self: &Arc<Self>, display_id: DisplayId) {
        self.resync_display_compositions([display_id]).await;
    }

    async fn resolve_display_mutation_target(
        self: &Arc<Self>,
        display_id: Option<DisplayId>,
        display_name: &str,
        op: &str,
    ) -> Option<(DisplayId, String)> {
        let inner = self.inner.lock().await;
        let Some(display_id) = display_id else {
            log::warn!("router: {op}: missing display_id for {display_name}");
            return None;
        };
        let Some(state) = inner.displays.get(&display_id) else {
            log::warn!("router: {op}: display_id={display_id} not registered");
            return None;
        };
        Some((display_id, Self::settings_key_for(&state.info).to_string()))
    }

    /// Re-emit composition config for every registered display. Called from
    /// the control surface after global layout settings change.
    pub async fn resync_all_compositions(self: &Arc<Self>) {
        let ids: Vec<DisplayId> = {
            let mut inner = self.inner.lock().await;
            let canvas_ids = inner
                .table
                .all_links()
                .iter()
                .filter_map(Self::canvas_id_for_link)
                .collect::<HashSet<_>>();
            for canvas_id in canvas_ids {
                self.refresh_canvas_locked(&mut inner, &canvas_id);
            }
            inner.displays.keys().copied().collect()
        };
        self.resync_display_compositions(ids).await;
    }

    /// Push a DisplaysReplace router event after a settings-only
    /// change so subscribed UIs refresh effective layout fields.
    pub fn emit_displays_replace_for_settings_change(self: &Arc<Self>, snap: Vec<DisplaySnapshot>) {
        self.emit(RouterEvent::DisplaysReplace(snap));
    }

    // ---------------------------------------------------------------
    // Renderer lifecycle

    pub async fn register_renderer(self: &Arc<Self>, handle: Arc<RendererHandle>) {
        let _ = self.register_renderer_current(handle, None).await;
    }

    async fn register_renderer_current(
        self: &Arc<Self>,
        handle: Arc<RendererHandle>,
        expected_start: Option<(u64, u64, u64)>,
    ) -> bool {
        let id = handle.id.clone();
        let task = {
            let mut events = handle.events();
            let mut release_events = handle.take_release_events();
            if release_events.is_none() {
                log::warn!("router: renderer {id} release event receiver already taken");
            }
            let router = Arc::clone(self);
            let rid = id.clone();
            tokio::spawn(async move {
                let mut health_tick = tokio::time::interval(RUNTIME_HEALTH_POLL);
                health_tick.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
                loop {
                    tokio::select! {
                        event = events.recv() => {
                            match event {
                                Ok(event) => match event.message {
                                    EventMsg::BindBuffers { .. } if event.pool_generation.is_some() => {
                                        router.on_renderer_bind(&rid).await;
                                    }
                                    EventMsg::FrameReady { frame } => {
                                        if let Some(buffer_generation) = event.pool_generation {
                                            router
                                                .on_renderer_frame(
                                                    &rid,
                                                    buffer_generation,
                                                    frame.image_index,
                                                    frame.sequence,
                                                    frame.release_point,
                                                )
                                                .await;
                                        }
                                    }
                                    EventMsg::RenderTargetResult { .. } => {
                                        router.on_renderer_bind(&rid).await;
                                        router.reconcile_buffer_flags().await;
                                    }
                                    EventMsg::FormatCaps { .. } | EventMsg::RenderTargetCapabilities { .. } => {
                                        router.reconcile_buffer_flags().await;
                                    }
                                    EventMsg::BindFailed { failure } => {
                                        router
                                            .on_renderer_bind_failed(
                                                &rid,
                                                failure.format.fourcc,
                                                failure.format.modifier,
                                            )
                                            .await;
                                    }
                                    EventMsg::ReportState { .. } => {
                                        router
                                            .on_renderer_state_changed(
                                                &rid,
                                                event.state_changed_fields,
                                            )
                                            .await;
                                    }
                                    EventMsg::PlaybackCapabilities | EventMsg::PlaybackFinished { .. } => {
                                        router.playback_tx.send_replace(());
                                    }
                                    _ => {}
                                },
                                Err(RecvError::Closed) => {
                                    log::info!("router: renderer {rid} broadcast closed");
                                    return;
                                }
                                Err(RecvError::Lagged(n)) => {
                                    log::warn!("router: renderer {rid} lagged {n} events");
                                    router.playback_tx.send_replace(());
                                }
                            }
                            router.refresh_runtime_health().await;
                        }
                        event = async {
                            release_events
                                .as_mut()
                                .expect("release event branch is enabled only with a receiver")
                                .recv()
                                .await
                        }, if release_events.is_some() => {
                            match event {
                                Some(event) => {
                                    let recover = router.record_release_event(event).await;
                                    router.refresh_runtime_health().await;
                                    if recover {
                                        router.recover_poisoned_renderer(&rid).await;
                                    }
                                }
                                None => return,
                            }
                        }
                        _ = health_tick.tick() => {
                            router.refresh_runtime_health().await;
                        }
                    }
                }
            })
        };
        {
            let mut inner = self.inner.lock().await;
            if let Some((spec_revision, process_generation, start_token)) = expected_start {
                let current = inner.renderer_slots.get(&id).is_some_and(|slot| {
                    slot.spec_revision == spec_revision
                        && slot.active_start_token == Some(start_token)
                        && matches!(
                            slot.state,
                            RendererLifecycleState::Starting { generation }
                                if generation == process_generation
                        )
                });
                if !current {
                    task.abort();
                    return false;
                }
            }
            inner
                .renderer_slots
                .entry(id.clone())
                .and_modify(|slot| {
                    let _ = slot.transition(RendererLifecycleEvent::ProcessAttached {
                        generation: handle.process_generation,
                    });
                })
                .or_insert_with(|| RendererSlot::running(&handle));
            inner.table.add_renderer(handle);
            inner.renderer_tasks.insert(id.clone(), task);
        }
        let stopped = {
            let inner = self.inner.lock().await;
            inner.manual_stopped || inner.auto_stops_renderer(&id)
        };
        if stopped {
            self.begin_retained_stop(&id).await;
            Box::pin(self.finish_retained_stop(&id)).await;
        } else {
            self.reconcile_registered_lifecycle(&id).await;
        }
        self.reconcile_render_targets().await;
        self.refresh_runtime_health().await;
        true
    }

    pub async fn unregister_renderer(self: &Arc<Self>, id: &str) {
        let affected: Vec<DisplayId> = {
            let mut inner = self.inner.lock().await;
            if let Some(handle) = inner.table.get_renderer(id) {
                self.deadlines.cancel(deadline::DeadlineKey::RenderTarget(
                    id.to_owned(),
                    handle.process_generation,
                ));
            }
            let removed = inner.table.remove_renderer(id);
            inner.renderer_slots.remove(id);
            inner
                .disconnected_assignments
                .retain(|_, renderer_id| renderer_id != id);
            inner.wallpaper_layout_overrides.remove(id);
            if let Some(task) = inner.renderer_tasks.remove(id) {
                task.abort();
            }
            if let Some(task) = inner.orphan_timers.remove(id) {
                task.abort();
            }
            inner.renderer_manual_paused.remove(id);
            inner.resume_retries.remove(id);
            if let Some(task) = inner.resume_retry_tasks.remove(id) {
                task.abort();
            }
            inner.release_waits.remove(id);
            inner.generation_poisoned.remove(id);
            inner.renderer_conditions.remove(id);
            inner.generation_recoveries.remove(id);
            removed.into_iter().map(|(_, did)| did).collect()
        };
        self.deadlines
            .cancel(deadline::DeadlineKey::renderer_start(id));
        self.emit(RouterEvent::RendererRemoved(id.to_string()));
        let had_affected = !affected.is_empty();
        for did in affected {
            self.sync_display(did).await;
        }
        self.reconcile_lifecycle().await;
        if had_affected {
            let all = self.snapshot_displays().await;
            self.emit(RouterEvent::DisplaysReplace(all));
        }
    }

    pub async fn on_renderer_process_exit(
        self: &Arc<Self>,
        exit: crate::wallframe::renderer_manager::RendererProcessExit,
    ) {
        let Some((renderer_id, remove_slot, _state)) =
            self.settle_renderer_process_exit(exit).await
        else {
            return;
        };
        if remove_slot {
            self.deadlines
                .cancel(deadline::DeadlineKey::renderer_start(&renderer_id));
        } else {
            self.resume_renderer_after_exit(&renderer_id).await;
        }
    }

    async fn settle_renderer_process_exit(
        self: &Arc<Self>,
        exit: crate::wallframe::renderer_manager::RendererProcessExit,
    ) -> Option<(RendererId, bool, RendererLifecycleState)> {
        let renderer_id = exit.renderer_id.clone();
        let (affected, remove_slot, state) = {
            let mut inner = self.inner.lock().await;
            let Some(slot) = inner.renderer_slots.get_mut(&exit.renderer_id) else {
                return None;
            };
            if slot.state.generation() != Some(exit.process_generation) {
                log::debug!(
                    "renderer {}: ignore stale process exit generation={} current={:?}",
                    exit.renderer_id,
                    exit.process_generation,
                    slot.state.generation()
                );
                return None;
            }
            let transition = slot.transition(RendererLifecycleEvent::ProcessExited {
                generation: exit.process_generation,
                kind: exit.kind,
                exit: RendererExitSnapshot::from(&exit),
            });
            if transition == RendererTransition::Unchanged {
                return None;
            }
            let remove_slot = transition == RendererTransition::Remove;
            let state = slot.state.clone();
            self.deadlines.cancel(deadline::DeadlineKey::RenderTarget(
                exit.renderer_id.clone(),
                exit.process_generation,
            ));
            inner.table.detach_renderer(&exit.renderer_id);
            if let Some(task) = inner.renderer_tasks.remove(&exit.renderer_id) {
                task.abort();
            }
            if let Some(task) = inner.orphan_timers.remove(&exit.renderer_id) {
                task.abort();
            }
            inner.resume_retries.remove(&exit.renderer_id);
            if let Some(task) = inner.resume_retry_tasks.remove(&exit.renderer_id) {
                task.abort();
            }
            inner.release_waits.remove(&exit.renderer_id);
            inner.generation_poisoned.remove(&exit.renderer_id);
            inner.renderer_conditions.remove(&exit.renderer_id);
            inner.generation_recoveries.remove(&exit.renderer_id);
            let affected = inner
                .table
                .links_for_renderer(&exit.renderer_id)
                .into_iter()
                .map(|link| link.display_id)
                .collect::<Vec<_>>();
            if remove_slot {
                inner.renderer_manual_paused.remove(&exit.renderer_id);
                inner.table.remove_renderer(&exit.renderer_id);
                inner.renderer_slots.remove(&exit.renderer_id);
                inner
                    .disconnected_assignments
                    .retain(|_, renderer_id| renderer_id != &exit.renderer_id);
            }
            (affected, remove_slot, state)
        };
        for display_id in &affected {
            self.sync_display(*display_id).await;
        }
        if remove_slot {
            self.emit(RouterEvent::RendererRemoved(renderer_id.clone()));
        } else if let Some(snapshot) = self.snapshot_renderer(&renderer_id).await {
            self.emit(RouterEvent::RendererUpsert(snapshot));
        }
        if !affected.is_empty() {
            self.emit(RouterEvent::DisplaysReplace(self.snapshot_displays().await));
        }
        self.reconcile_lifecycle().await;
        self.refresh_runtime_health().await;
        Some((renderer_id, remove_slot, state))
    }

    pub async fn set_renderer_wallpaper_layout_override(
        self: &Arc<Self>,
        renderer_id: &str,
        layout: WallpaperLayoutOverride,
    ) -> bool {
        !self
            .update_assignment_layouts(layout, |inner| {
                inner
                    .renderer_slots
                    .get_key_value(renderer_id)
                    .map(|(id, _)| vec![id.clone()])
                    .unwrap_or_default()
            })
            .await
            .is_empty()
    }

    pub async fn update_wallpaper_layout(
        self: &Arc<Self>,
        wallpaper_id: &str,
        layout: WallpaperLayoutOverride,
    ) -> Vec<RendererId> {
        self.update_assignment_layouts(layout, |inner| {
            inner.renderer_ids_by_wallpaper(wallpaper_id)
        })
        .await
    }

    // Select and edit under one lock. Recovery can replace a renderer between
    // separate lookups, and a wallpaper may have several active copies.
    async fn update_assignment_layouts(
        self: &Arc<Self>,
        layout: WallpaperLayoutOverride,
        select: impl FnOnce(&Inner) -> Vec<RendererId>,
    ) -> Vec<RendererId> {
        let (renderer_ids, display_ids) = {
            let mut inner = self.inner.lock().await;
            let renderer_ids = select(&inner);
            if renderer_ids.is_empty() {
                return renderer_ids;
            }
            let mut links = Vec::new();
            for renderer_id in &renderer_ids {
                if layout.is_empty() {
                    inner.wallpaper_layout_overrides.remove(renderer_id);
                } else {
                    inner
                        .wallpaper_layout_overrides
                        .insert(renderer_id.clone(), layout);
                }
                links.extend(inner.table.links_for_renderer(renderer_id));
            }
            let canvas_ids = links
                .iter()
                .filter_map(Self::canvas_id_for_link)
                .collect::<HashSet<_>>();
            for canvas_id in canvas_ids {
                let canvas_layout = self
                    .settings
                    .get()
                    .map(|settings| {
                        let inherited = layout.apply_to(settings.resolved_global_layout());
                        settings.resolved_canvas_layout(&canvas_id, inherited)
                    })
                    .unwrap_or_else(|| layout.apply_to(self.resolved_layout_default()));
                for link in inner.table.all_links().into_iter().filter(|link| {
                    Self::canvas_id_for_link(link).as_deref() == Some(canvas_id.as_str())
                }) {
                    match link.projection {
                        LinkProjection::Independent => {}
                        LinkProjection::Canvas { extent, member, .. } => {
                            inner.table.update_canvas_projection(
                                link.id,
                                canvas_id.clone(),
                                extent,
                                member,
                                canvas_layout,
                            );
                        }
                    }
                }
                self.refresh_canvas_locked(&mut inner, &canvas_id);
            }
            let display_ids = links
                .into_iter()
                .filter(|l| l.enabled)
                .map(|l| l.display_id)
                .collect::<Vec<_>>();
            (renderer_ids, display_ids)
        };
        self.resync_display_compositions(display_ids.iter().copied())
            .await;
        if !display_ids.is_empty() {
            let all = self.snapshot_displays().await;
            self.emit(RouterEvent::DisplaysReplace(all));
            if self.settings.get().is_some() {
                self.publish_canvas_snapshot().await;
            }
        }
        renderer_ids
    }

    /// Arm `ack_unbind` tracking for `renderer_id`. MUST be called
    /// before any sync_display that emits Unbind for this renderer.
    pub async fn begin_unbind_ack_tracking(self: &Arc<Self>, renderer_id: &str) {
        let mut inner = self.inner.lock().await;
        inner
            .unbind_acks_pending
            .entry(renderer_id.to_string())
            .or_insert_with(HashSet::new);
    }

    /// Record an `ack_unbind` request from a display for a specific
    /// generation, draining the matching pending pair if present.
    pub async fn record_ack_unbind(
        self: &Arc<Self>,
        display_id: DisplayId,
        buffer_generation: u64,
    ) {
        {
            let mut inner = self.inner.lock().await;
            for pending in inner.unbind_acks_pending.values_mut() {
                pending.remove(&(display_id, buffer_generation));
            }
        }
        self.unbind_ack_notify.notify_waiters();
    }

    /// Wait for every (display, generation) pair recorded under
    /// `renderer_id` to be acked, or for `timeout` to elapse.
    pub async fn await_unbind_acks_for(
        self: &Arc<Self>,
        renderer_id: &str,
        timeout: Duration,
    ) -> Result<(), tokio::time::error::Elapsed> {
        let deadline = tokio::time::Instant::now() + timeout;
        let result = tokio::time::timeout_at(deadline, async {
            loop {
                // Create the notified future before checking pending state
                // so a concurrent record_ack_unbind cannot be missed.
                let notified = self.unbind_ack_notify.notified();
                tokio::pin!(notified);
                {
                    let inner = self.inner.lock().await;
                    match inner.unbind_acks_pending.get(renderer_id) {
                        None => return,
                        Some(set) if set.is_empty() => return,
                        _ => {}
                    }
                }
                notified.await;
            }
        })
        .await;

        // Drop the tracking entry whether we succeeded or timed out;
        // leaving it would delay later waits for the same renderer.
        let mut inner = self.inner.lock().await;
        if let Some(remaining) = inner.unbind_acks_pending.remove(renderer_id) {
            if !remaining.is_empty() {
                log::warn!(
                    "router: await_unbind_acks_for({renderer_id}) cleared {} \
                     un-acked entries (timeout or shutdown)",
                    remaining.len()
                );
            }
        }
        result
    }

    // ---------------------------------------------------------------
    // Display lifecycle

    #[cfg(test)]
    pub async fn register_display(self: &Arc<Self>, reg: DisplayRegistration) -> DisplayHandle {
        self.try_register_display(reg)
            .await
            .expect("display registration rejected")
    }

    pub async fn try_register_display(
        self: &Arc<Self>,
        reg: DisplayRegistration,
    ) -> crate::error::Result<DisplayHandle> {
        let settings_key = reg.instance_id.as_deref().unwrap_or(&reg.name).to_string();
        let (tx, rx) = mpsc::unbounded_channel();
        let initial_window_state_flags = reg.window_state_flags;
        let (display_id, display_session_id, auto_linked, canvas_id) = {
            let mut inner = self.inner.lock().await;
            if let (Some(iid), Some(settings)) = (reg.instance_id.as_deref(), self.settings.get()) {
                let name_in_use = inner.displays.values().any(|display| {
                    display.info.role == DisplayRole::Desktop
                        && display.info.name == reg.name
                        && Self::settings_key_for(&display.info) != iid
                });
                if reg.role == DisplayRole::Desktop && iid != reg.name && !name_in_use {
                    let mut migrated = false;
                    settings.update(|s| {
                        if !s.displays.contains_key(iid) {
                            if let Some(legacy) = s.displays.remove(&reg.name) {
                                s.displays.insert(iid.to_string(), legacy);
                                migrated = true;
                            }
                        }
                    });
                    if migrated {
                        log::info!(
                            "display settings: migrated [display.{}] → [display.{}]",
                            reg.name,
                            iid
                        );
                    }
                }
            }
            if inner
                .displays
                .values()
                .any(|display| Self::settings_key_for(&display.info) == settings_key)
            {
                inner.ambiguous_display_keys.insert(settings_key.clone());
            }
            inner.next_display_id += 1;
            inner.next_display_session_id = inner
                .next_display_session_id
                .checked_add(1)
                .expect("display session id exhausted");
            let id = inner.next_display_id;
            let session_id = inner.next_display_session_id;
            let info = DisplayInfo {
                role: reg.role,
                id,
                name: reg.name,
                instance_id: reg.instance_id,
                metrics: reg.metrics,
                bound: false,
            };
            let canvas = self.canvas_for_info(&info);
            let mut window_observation = window_observation::State {
                capabilities: reg.window_observation_caps,
                ..Default::default()
            };
            if let Some(config) =
                window_observation.reconcile(&self.resolved_auto_replay(&info).window_exclusions)
            {
                let _ = tx.send(DisplayOutEvent::SetWindowObservationConfig(config));
            }
            if window_observation.unsupported != 0 {
                log::warn!(
                    "display {id}: window exclusions are not fully supported by this client"
                );
            }
            let pause_effect = self.resolved_pause_effect(reg.pause_effect_caps);
            let transition = self.resolved_transition(reg.transition_caps);
            let color_transform = reg.supports_color_transform.then_some(IDENTITY);
            if let Some(matrix) = color_transform {
                let _ = tx.send(DisplayOutEvent::SetColorTransform(matrix));
            }
            let presentation = PresentationSnapshot {
                config: PresentationConfig {
                    generation: 1,
                    pause_effect,
                    transition,
                },
                state: PresentationState {
                    generation: 1,
                    config_generation: 1,
                    pause_effect: PauseEffectState { active: false },
                },
            };
            let settings_key = Self::settings_key_for(&info).to_string();
            if info.instance_id.is_none() {
                log::info!(
                    "display {id}: using name-based identity '{settings_key}'; rename or reconnect may change Canvas membership"
                );
            }
            let restored_renderer = inner
                .disconnected_assignments
                .get(&settings_key)
                .filter(|renderer_id| inner.renderer_slots.contains_key(*renderer_id))
                .cloned();
            let global_paused = inner.manual_paused && reg.role.accepts_global_pause();
            inner.displays.insert(
                id,
                DisplayState {
                    window_observation,
                    info,
                    session_id,
                    gpu: reg.consumer_caps.identity.drm,
                    tx,
                    binding: None,
                    next_wire_buffer_generation: 0,
                    consumer_caps: reg.consumer_caps,
                    failed_binding_generation: None,
                    pause_effect_caps: reg.pause_effect_caps,
                    transition_caps: reg.transition_caps,
                    color_transform,
                    presentation,
                    accepted: false,
                    auto_replay: auto_replay::State::new(),
                    consumption_epoch: Arc::new(AtomicU64::new(1)),
                    manual_paused: false,
                    auto_paused: false,
                    global_paused,
                    resume_frame_requested: false,
                    published_pause: None,
                },
            );
            let canvas_id = canvas.as_ref().map(|(canvas_id, _)| canvas_id.clone());
            let auto = if let Some((canvas_id, canvas)) = canvas {
                let canvas = Self::effective_canvas(&inner, canvas);
                let existing = inner
                    .table
                    .all_links()
                    .into_iter()
                    .find(|link| {
                        Self::canvas_id_for_link(link).as_deref() == Some(canvas_id.as_str())
                    })
                    .map(|link| link.renderer_id)
                    .or(restored_renderer);
                if let (Some(renderer_id), Some(extent), Some(member)) = (
                    existing.clone(),
                    crate::wallframe::display::placement::union(
                        canvas.members.values().map(|member| member.rect),
                    ),
                    canvas.members.get(&settings_key),
                ) {
                    let wallpaper_layout = inner
                        .wallpaper_layout_overrides
                        .get(&renderer_id)
                        .copied()
                        .unwrap_or_default();
                    let layout = self
                        .settings
                        .get()
                        .map(|settings| {
                            let inherited =
                                wallpaper_layout.apply_to(settings.resolved_global_layout());
                            settings.resolved_canvas_layout(&canvas_id, inherited)
                        })
                        .unwrap_or_else(|| {
                            wallpaper_layout.apply_to(self.resolved_layout_default())
                        });
                    let enabled = !inner.manual_stopped && !inner.auto_effects.stop;
                    inner.table.add_link_with_projection(
                        renderer_id,
                        id,
                        enabled,
                        LinkProjection::Canvas {
                            canvas_id,
                            extent,
                            member: member.rect,
                            layout,
                        },
                    );
                }
                existing
            } else {
                let auto = restored_renderer.or_else(|| {
                    let mut ids = inner.renderer_slots.keys().cloned().collect::<Vec<_>>();
                    ids.sort();
                    ids.into_iter().next()
                });
                if let Some(renderer_id) = auto.clone() {
                    let enabled = !inner.manual_stopped && !inner.auto_effects.stop;
                    inner.table.add_link_with_enabled(renderer_id, id, enabled);
                }
                auto
            };
            (id, session_id, auto, canvas_id)
        };
        if let Some(canvas_id) = canvas_id.as_ref() {
            self.canvas_configs_changed([canvas_id.clone()]).await;
        }
        // A freshly auto-linked renderer just gained an audience —
        // cancel any pending orphan timer so it survives.
        if let Some(rid) = auto_linked.as_deref() {
            self.cancel_orphan_timer(rid).await;
        }
        self.update_display_window_state(display_id, initial_window_state_flags)
            .await;
        if let Some(renderer_id) = auto_linked.as_deref() {
            if let Err(error) = self
                .request_renderer_start(renderer_id, RendererStartCause::DisplayReconnect)
                .await
            {
                log::warn!("renderer {renderer_id}: display reconnect start failed: {error}");
            }
        }
        self.reconcile_buffer_flags().await;
        self.sync_display(display_id).await;
        self.reconcile_lifecycle().await;
        self.refresh_runtime_health().await;
        if let Some(snap) = self.snapshot_display(display_id).await {
            self.emit(RouterEvent::DisplayUpsert(snap));
        }
        if canvas_id.is_some() {
            self.publish_canvas_snapshot().await;
        }
        let presentation = {
            let mut inner = self.inner.lock().await;
            let state = inner
                .displays
                .get_mut(&display_id)
                .expect("registered display missing before acceptance");
            state.accepted = true;
            state.presentation
        };
        Ok(DisplayHandle {
            id: display_id,
            session_id: display_session_id,
            presentation,
            rx,
        })
    }

    pub async fn unregister_display(self: &Arc<Self>, display_id: DisplayId) {
        let (cancelled_starts, mut canvas_affected, member_canvas_id) = {
            let mut inner = self.inner.lock().await;
            let member_canvas_id = inner
                .displays
                .get(&display_id)
                .and_then(|display| self.canvas_for_info(&display.info))
                .map(|(canvas_id, _)| canvas_id);
            let disconnected = inner.displays.get(&display_id).and_then(|display| {
                inner
                    .table
                    .links_for_display(display_id)
                    .into_iter()
                    .next()
                    .map(|link| {
                        (
                            Self::settings_key_for(&display.info).to_string(),
                            link.renderer_id,
                        )
                    })
            });
            if let Some((settings_key, renderer_id)) = disconnected {
                if !inner.ambiguous_display_keys.contains(&settings_key) {
                    inner
                        .disconnected_assignments
                        .insert(settings_key, renderer_id);
                }
            }
            if let Some(display) = inner.displays.remove(&display_id) {
                let settings_key = Self::settings_key_for(&display.info);
                // The remaining session may still carry the wrong identity.
                if !inner
                    .displays
                    .values()
                    .any(|display| Self::settings_key_for(&display.info) == settings_key)
                {
                    inner.ambiguous_display_keys.remove(settings_key);
                }
            }
            inner.display_conditions.remove(&display_id);
            let removed_links = inner.table.remove_display(display_id);
            let mut canvas_ids = removed_links
                .iter()
                .filter_map(Self::canvas_id_for_link)
                .collect::<HashSet<_>>();
            canvas_ids.extend(member_canvas_id.iter().cloned());
            let mut canvas_affected = Vec::new();
            for canvas_id in canvas_ids {
                canvas_affected.extend(self.refresh_canvas_locked(&mut inner, &canvas_id));
            }
            let mut renderer_ids = removed_links
                .iter()
                .map(|link| link.renderer_id.clone())
                .collect::<Vec<_>>();
            renderer_ids.sort();
            renderer_ids.dedup();
            let cancelled_starts = renderer_ids
                .into_iter()
                .filter(|renderer_id| {
                    inner.table.links_for_renderer(renderer_id).is_empty()
                        && inner
                            .renderer_slots
                            .get_mut(renderer_id)
                            .is_some_and(|slot| slot.pending_start.take().is_some())
                })
                .collect::<Vec<_>>();
            (cancelled_starts, canvas_affected, member_canvas_id)
        };
        for renderer_id in cancelled_starts {
            self.deadlines
                .cancel(deadline::DeadlineKey::renderer_start(&renderer_id));
        }
        self.deadlines
            .cancel(deadline::DeadlineKey::auto_replay_resume(display_id));
        // Any renderer that just lost its last link enters the 5s
        // grace window; no new renderer is protected during unplug.
        self.mark_orphans(None).await;
        self.refresh_auto_policy(false).await;
        self.reconcile_lifecycle().await;
        self.reconcile_buffer_flags().await;
        self.refresh_runtime_health().await;
        self.emit(RouterEvent::DisplayRemoved(display_id));
        canvas_affected.sort_unstable();
        canvas_affected.dedup();
        if !canvas_affected.is_empty() {
            self.resync_display_compositions(canvas_affected).await;
            self.emit(RouterEvent::DisplaysReplace(self.snapshot_displays().await));
        }
        if member_canvas_id.is_some() {
            self.publish_canvas_snapshot().await;
        }
    }

    pub async fn on_consumer_import_failed(
        self: &Arc<Self>,
        display_id: DisplayId,
        buffer_generation: u64,
        kind: ConsumerImportFailureKind,
    ) -> ConsumerImportFailureOutcome {
        let (fourcc, modifier, inserted) = {
            let mut inner = self.inner.lock().await;
            let Some(state) = inner.displays.get_mut(&display_id) else {
                return ConsumerImportFailureOutcome::Stale;
            };
            let Some(binding) = state.binding.as_ref() else {
                return ConsumerImportFailureOutcome::Stale;
            };
            if binding.wire_generation != buffer_generation {
                return ConsumerImportFailureOutcome::Stale;
            }
            let fourcc = binding.pool.fourcc;
            let modifier = binding.pool.modifier;
            let renderer = binding.renderer.clone();
            let pool_generation = binding.pool.generation;
            state.failed_binding_generation = Some(buffer_generation);
            state.invalidate_consumption();
            if kind != ConsumerImportFailureKind::Unsupported {
                return ConsumerImportFailureOutcome::Terminal;
            }
            let inserted = state.consumer_caps.blacklist.insert((fourcc, modifier));
            if inserted && !renderer.retry_render_target_import(pool_generation) {
                return ConsumerImportFailureOutcome::Terminal;
            }
            (fourcc, modifier, inserted)
        };
        if inserted {
            log::info!(
                "router: display {display_id}: blacklisted (0x{fourcc:08x}, 0x{modifier:x}) — re-running picker"
            );
        }
        self.reconcile_buffer_flags().await;
        ConsumerImportFailureOutcome::Retry { fourcc, modifier }
    }

    /// Renderer reported `bind_failed` for `(fourcc, modifier)`.
    /// Add the pair to this producer's blacklist and retry negotiation.
    pub async fn on_renderer_bind_failed(
        self: &Arc<Self>,
        renderer_id: &str,
        fourcc: u32,
        modifier: u64,
    ) {
        let inserted = {
            let inner = self.inner.lock().await;
            let Some(renderer) = inner.table.get_renderer(renderer_id) else {
                return;
            };
            renderer.blacklist_format(fourcc, modifier)
        };
        if inserted {
            log::info!(
                "router: renderer {renderer_id}: blacklisted (0x{fourcc:08x}, 0x{modifier:x}) — re-running picker"
            );
        }
        self.reconcile_buffer_flags().await;
    }

    /// Renderer published a `ReportState` event. The reader thread
    /// already committed the validated fields onto the handle.
    pub async fn on_renderer_state_changed(
        self: &Arc<Self>,
        renderer_id: &str,
        changed_fields: u32,
    ) {
        if changed_fields & RENDERER_STATE_FIELD_CLEAR_COLOR != 0 {
            let new_clear = {
                let inner = self.inner.lock().await;
                let Some(renderer) = inner.table.get_renderer(renderer_id) else {
                    return;
                };
                renderer.clear_rgba()
            };
            let affected: Vec<DisplayId> = {
                let mut inner = self.inner.lock().await;
                let link_ids: Vec<LinkId> = inner
                    .table
                    .links_for_renderer(renderer_id)
                    .into_iter()
                    .map(|link| link.id)
                    .collect();
                let mut affected = Vec::new();
                for link_id in link_ids {
                    let changed = inner.table.update_link_geometry(
                        link_id,
                        None,
                        None,
                        None,
                        Some(new_clear),
                        None,
                    );
                    if changed {
                        if let Some(link) = inner.table.get_link(link_id) {
                            affected.push(link.display_id);
                        }
                    }
                }
                affected
            };
            self.resync_display_compositions(affected).await;
        }

        if changed_fields & RENDERER_STATE_FIELD_RUNTIME_TAGS != 0 {
            if let Some(snapshot) = self.snapshot_renderer(renderer_id).await {
                self.emit(RouterEvent::RendererUpsert(snapshot));
            }
        }
    }

    pub async fn set_display_metrics(
        self: &Arc<Self>,
        display_id: DisplayId,
        metrics: DisplayMetrics,
    ) {
        if metrics.width == 0 || metrics.height == 0 {
            log::warn!(
                "set_display_metrics: ignoring zero dim ({}x{}) for display {display_id:?}",
                metrics.width,
                metrics.height,
            );
            return;
        }
        let (changed, size_changed, canvas_id) = {
            let mut inner = self.inner.lock().await;
            if let Some(s) = inner.displays.get_mut(&display_id) {
                let changed = s.info.metrics != metrics;
                let size_changed = s.info.metrics.width != metrics.width
                    || s.info.metrics.height != metrics.height;
                s.info.metrics = metrics;
                let canvas_id = self.canvas_for_info(&s.info).map(|(id, _)| id);
                (changed, size_changed, canvas_id)
            } else {
                return;
            }
        };
        if changed {
            if size_changed {
                if let Some(canvas_id) = canvas_id {
                    self.canvas_configs_changed([canvas_id]).await;
                    return;
                }
            }
            self.resync_display_composition(display_id).await;
        }
        if let Some(snap) = self.snapshot_display(display_id).await {
            self.emit(RouterEvent::DisplayUpsert(snap));
        }
    }

    /// Update the per-display auto replay machine from a consumer's
    /// `set_window_state` request.
    pub async fn update_display_window_state(self: &Arc<Self>, display_id: DisplayId, flags: u32) {
        {
            let mut inner = self.inner.lock().await;
            let Some(state) = inner.displays.get_mut(&display_id) else {
                return;
            };
            let rules = self.resolved_auto_replay(&state.info).window_exclusions;
            if let Some(config) = state.window_observation.reconcile(&rules) {
                let _ = state
                    .tx
                    .send(DisplayOutEvent::SetWindowObservationConfig(config));
            }
            if state.window_observation.accepts_legacy() {
                state.auto_replay.last_flags = state.info.role.window_flags(flags);
            }
        }
        self.refresh_auto_policy(false).await;
    }

    async fn reconcile_presentation_config(self: &Arc<Self>, display_id: DisplayId) {
        let mut inner = self.inner.lock().await;
        let Some(current) = inner.displays.get(&display_id) else {
            return;
        };
        let desired_config = self.resolved_pause_effect(current.pause_effect_caps);
        let desired_transition = self.resolved_transition(current.transition_caps);
        let desired_dynamic = PauseEffectState {
            active: Self::pause_effect_active(&inner, current, desired_config.kind),
        };
        let state = inner
            .displays
            .get_mut(&display_id)
            .expect("display checked above");

        let mut refresh_renderer = None;
        if state.presentation.config.pause_effect != desired_config
            || state.presentation.config.transition != desired_transition
        {
            // Consumers only retain presented content while a transition is
            // configured, so enabling one needs a fresh frame to animate from.
            if state.presentation.config.transition.kind == TransitionKind::None
                && desired_transition.kind != TransitionKind::None
            {
                refresh_renderer = state
                    .binding
                    .as_ref()
                    .map(|binding| binding.renderer.id.clone());
            }
            let config_generation = state
                .presentation
                .config
                .generation
                .checked_add(1)
                .expect("presentation config generation exhausted");
            let dynamic_generation = state
                .presentation
                .state
                .generation
                .checked_add(1)
                .expect("presentation dynamic generation exhausted");
            state.presentation = PresentationSnapshot {
                config: PresentationConfig {
                    generation: config_generation,
                    pause_effect: desired_config,
                    transition: desired_transition,
                },
                state: PresentationState {
                    generation: dynamic_generation,
                    config_generation,
                    pause_effect: desired_dynamic,
                },
            };
            if state.accepted {
                let _ = state
                    .tx
                    .send(DisplayOutEvent::SetPresentationSnapshot(state.presentation));
            }
        } else if state.presentation.state.pause_effect != desired_dynamic {
            state.presentation.state = PresentationState {
                generation: state
                    .presentation
                    .state
                    .generation
                    .checked_add(1)
                    .expect("presentation dynamic generation exhausted"),
                config_generation: state.presentation.config.generation,
                pause_effect: desired_dynamic,
            };
            if state.accepted {
                let _ = state.tx.send(DisplayOutEvent::SetPresentationState(
                    state.presentation.state,
                ));
            }
        }
        drop(inner);
        if let Some(renderer_id) = refresh_renderer {
            if let Err(error) = self.mgr.request_frame(&renderer_id).await {
                log::warn!(
                    "router: request current frame from renderer {renderer_id} after enabling transitions: {error}"
                );
            }
        }
    }

    pub async fn resync_presentation_configs(self: &Arc<Self>) {
        let display_ids: Vec<DisplayId> = {
            let inner = self.inner.lock().await;
            inner.displays.keys().copied().collect()
        };
        for display_id in display_ids {
            self.reconcile_presentation_config(display_id).await;
        }
    }

    pub async fn resync_auto_replay(self: &Arc<Self>) {
        self.refresh_auto_policy(true).await;
    }

    /// Subscribe to router events (display add/change/remove). The
    /// returned receiver is lagged-on-overflow.
    pub fn subscribe_events(self: &Arc<Self>) -> broadcast::Receiver<RouterEvent> {
        self.events_tx.subscribe()
    }

    async fn record_release_event(
        self: &Arc<Self>,
        event: crate::wallframe::sync::ReleaseEvent,
    ) -> bool {
        let mut inner = self.inner.lock().await;
        match event {
            crate::wallframe::sync::ReleaseEvent::Waiting { consumer, state } => {
                let waits = inner
                    .release_waits
                    .entry(consumer.renderer_id.clone())
                    .or_default();
                waits
                    .entry(consumer.clone())
                    .and_modify(|wait| wait.state = state)
                    .or_insert(ReleaseWaitFact {
                        consumer,
                        state,
                        since: Instant::now(),
                    });
                false
            }
            crate::wallframe::sync::ReleaseEvent::Resolved { consumer } => {
                if let Some(waits) = inner.release_waits.get_mut(&consumer.renderer_id) {
                    waits.remove(&consumer);
                    if waits.is_empty() {
                        inner.release_waits.remove(&consumer.renderer_id);
                    }
                }
                false
            }
            crate::wallframe::sync::ReleaseEvent::GenerationPoisoned { consumer, reason } => {
                log::error!(
                    "renderer {} release generation {} poisoned by display {} session {}: {}",
                    consumer.renderer_id,
                    consumer.frame.buffer_generation,
                    consumer.display_id,
                    consumer.display_session_id,
                    reason,
                );
                inner
                    .generation_poisoned
                    .insert(consumer.renderer_id.clone(), consumer.clone());
                inner.generation_recoveries.insert(consumer.renderer_id)
            }
        }
    }

    async fn refresh_runtime_health(self: &Arc<Self>) {
        let now = Instant::now();
        let (renderer_changes, display_changes) = {
            let mut inner = self.inner.lock().await;
            let mut renderer_conditions = HashMap::new();
            for renderer_id in inner.table.renderer_ids() {
                let Some(handle) = inner.table.get_renderer(&renderer_id) else {
                    continue;
                };
                let status = inner
                    .renderer_slots
                    .get(&renderer_id)
                    .and_then(|slot| slot.state.activity())
                    .unwrap_or(RendererActivity::Playing);
                let has_audience = inner
                    .table
                    .links_for_renderer(&renderer_id)
                    .into_iter()
                    .any(|link| inner.has_frame_demand(&link));
                let waits = inner
                    .release_waits
                    .get(&renderer_id)
                    .into_iter()
                    .flat_map(|waits| waits.values().cloned());
                let mut conditions = evaluate_renderer_conditions(
                    now,
                    &renderer_id,
                    status,
                    has_audience,
                    handle.activity_mode,
                    handle.progress(),
                    waits,
                    inner.generation_poisoned.get(&renderer_id),
                );
                if let Some(reason) = handle.render_target_problem() {
                    conditions.push(RuntimeCondition {
                        kind: RuntimeConditionKind::Hang,
                        origin: RuntimeConditionOrigin::Renderer,
                        reason,
                        related_renderer_id: Some(renderer_id.clone()),
                        related_display_id: None,
                    });
                }
                renderer_conditions.insert(renderer_id, conditions);
            }

            let mut display_conditions = HashMap::new();
            for display_id in inner.displays.keys().copied() {
                let mut conditions = Vec::new();
                for link in inner
                    .table
                    .links_for_display(display_id)
                    .into_iter()
                    .filter(|link| link.enabled)
                {
                    if let Some(renderer) = renderer_conditions.get(&link.renderer_id) {
                        conditions.extend(renderer.iter().cloned());
                    }
                }
                conditions.sort();
                conditions.dedup();
                display_conditions.insert(display_id, conditions);
            }

            let renderer_changes = renderer_conditions
                .iter()
                .filter_map(|(id, conditions)| {
                    (inner.renderer_conditions.get(id) != Some(conditions)).then(|| id.clone())
                })
                .collect::<Vec<_>>();
            let display_changes = display_conditions
                .iter()
                .filter_map(|(id, conditions)| {
                    (inner.display_conditions.get(id) != Some(conditions)).then_some(*id)
                })
                .collect::<Vec<_>>();
            inner.renderer_conditions = renderer_conditions;
            inner.display_conditions = display_conditions;
            (renderer_changes, display_changes)
        };

        for renderer_id in renderer_changes {
            if let Some(snapshot) = self.snapshot_renderer(&renderer_id).await {
                self.emit(RouterEvent::RendererUpsert(snapshot));
            }
        }
        for display_id in display_changes {
            if let Some(snapshot) = self.snapshot_display(display_id).await {
                self.emit(RouterEvent::DisplayUpsert(snapshot));
            }
        }
    }

    fn recover_poisoned_renderer<'a>(
        self: &'a Arc<Self>,
        renderer_id: &'a str,
    ) -> Pin<Box<dyn Future<Output = ()> + Send + 'a>> {
        Box::pin(async move {
            let spawn_request = {
                let inner = self.inner.lock().await;
                if !inner.generation_recoveries.contains(renderer_id) {
                    return;
                }
                let Some(handle) = inner.table.get_renderer(renderer_id) else {
                    return;
                };
                handle.spawn_request()
            };

            log::warn!("renderer {renderer_id}: rebuilding poisoned release generation");
            let new_id = match self.spawn_unassigned_renderer(spawn_request).await {
                Ok(id) => id,
                Err(error) => {
                    log::error!(
                        "renderer {renderer_id}: poisoned generation rebuild failed: {error}"
                    );
                    return;
                }
            };
            self.begin_unbind_ack_tracking(renderer_id).await;
            let affected = {
                let mut inner = self.inner.lock().await;
                inner.inherit_wallpaper_settings(renderer_id, &new_id);
                inner.table.retarget_renderer_links(renderer_id, &new_id)
            };
            for display_id in &affected {
                self.sync_display(*display_id).await;
            }
            self.reconcile_lifecycle().await;
            self.reconcile_buffer_flags().await;
            if !affected.is_empty() {
                self.emit(RouterEvent::DisplaysReplace(self.snapshot_displays().await));
            }
            if self
                .await_unbind_acks_for(renderer_id, Duration::from_secs(1))
                .await
                .is_err()
            {
                log::warn!(
                    "renderer {renderer_id}: poisoned generation unbind acknowledgement timed out"
                );
            }
            if let Err(error) = self
                .stop_renderer_drop(renderer_id, Duration::from_secs(1))
                .await
            {
                log::warn!("renderer {renderer_id}: poisoned generation stop failed: {error}");
            }
            log::info!("renderer {renderer_id}: recovered as {new_id}");
        })
    }

    /// Number of currently registered displays. Cheap (O(1) on the
    /// inner displays map) read for apply-path preconditions.
    pub async fn display_count(self: &Arc<Self>) -> usize {
        self.inner.lock().await.displays.len()
    }

    /// Registered display ids for an apply target. `None` means all
    /// displays; explicit ids are filtered to currently registered displays.
    pub async fn registered_display_ids(
        self: &Arc<Self>,
        target: Option<&[DisplayId]>,
    ) -> Vec<DisplayId> {
        let inner = self.inner.lock().await;
        let mut ids: Vec<DisplayId> = match target {
            None => inner.displays.keys().copied().collect(),
            Some(target) => target
                .iter()
                .copied()
                .filter(|id| inner.displays.contains_key(id))
                .collect(),
        };
        ids.sort_unstable();
        ids.dedup();
        ids
    }

    pub async fn resolve_config_targets(
        self: &Arc<Self>,
        requested: Option<&[ConfigTargetId]>,
    ) -> crate::error::Result<Vec<ResolvedConfigTarget>> {
        let settings = self.settings.get().ok_or_else(|| {
            crate::error::Error::Internal(anyhow::anyhow!("settings unavailable"))
        })?;
        let canvases = settings.canvases();
        let inner = self.inner.lock().await;
        let resolve_canvas = |canvas_id: &str,
                              canvas: &crate::settings::CanvasPrefs|
         -> crate::error::Result<ResolvedConfigTarget> {
            let canvas = Self::effective_canvas(&inner, canvas.clone());
            let extent = crate::wallframe::display::placement::union(
                canvas.members.values().map(|member| member.rect),
            );
            let mut members = inner
                .displays
                .iter()
                .filter_map(|(display_id, display)| {
                    canvas
                        .members
                        .get(Self::settings_key_for(&display.info))
                        .map(|member| ResolvedConfigMember {
                            display_id: *display_id,
                            rect: Some(member.rect),
                        })
                })
                .collect::<Vec<_>>();
            members.sort_by_key(|member| member.display_id);
            if members.is_empty() {
                return Err(crate::error::Error::CanvasHasNoLiveDisplay(
                    canvas_id.to_string(),
                ));
            }
            Ok(ResolvedConfigTarget {
                id: ConfigTargetId::Canvas(canvas_id.to_string()),
                members,
                extent,
            })
        };

        let target_ids = if let Some(requested) = requested {
            let mut seen = HashSet::new();
            let mut out = Vec::with_capacity(requested.len());
            for target in requested {
                if !seen.insert(target.clone()) {
                    continue;
                }
                out.push(target.clone());
            }
            out
        } else {
            let mut canvas_ids = canvases.keys().cloned().collect::<Vec<_>>();
            canvas_ids.sort();
            let mut out = canvas_ids
                .into_iter()
                .filter(|canvas_id| {
                    let canvas = &canvases[canvas_id];
                    inner.displays.values().any(|display| {
                        canvas
                            .members
                            .contains_key(Self::settings_key_for(&display.info))
                    })
                })
                .map(ConfigTargetId::Canvas)
                .collect::<Vec<_>>();
            let mut display_ids = inner.displays.keys().copied().collect::<Vec<_>>();
            display_ids.sort_unstable();
            out.extend(display_ids.into_iter().filter_map(|display_id| {
                let display = &inner.displays[&display_id];
                self.canvas_for_info(&display.info)
                    .is_none()
                    .then_some(ConfigTargetId::Display(display_id))
            }));
            out
        };

        let mut resolved = Vec::with_capacity(target_ids.len());
        let mut claimed_displays = HashSet::new();
        for target in target_ids {
            let config = match &target {
                ConfigTargetId::Canvas(canvas_id) => {
                    let canvas = canvases
                        .get(canvas_id)
                        .ok_or_else(|| crate::error::Error::CanvasNotFound(canvas_id.clone()))?;
                    resolve_canvas(canvas_id, canvas)?
                }
                ConfigTargetId::Display(display_id) => {
                    let display = inner
                        .displays
                        .get(display_id)
                        .ok_or(crate::error::Error::DisplayNotFound(*display_id))?;
                    if let Some((canvas_id, _)) = self.canvas_for_info(&display.info) {
                        return Err(crate::error::Error::DisplayBelongsToCanvas {
                            display_id: *display_id,
                            canvas_id,
                        });
                    }
                    ResolvedConfigTarget {
                        id: target.clone(),
                        members: vec![ResolvedConfigMember {
                            display_id: *display_id,
                            rect: None,
                        }],
                        extent: None,
                    }
                }
            };
            for member in &config.members {
                if !claimed_displays.insert(member.display_id) {
                    return Err(crate::error::Error::CanvasInvalid(format!(
                        "display {} is selected by more than one config",
                        member.display_id
                    )));
                }
            }
            resolved.push(config);
        }
        Ok(resolved)
    }

    pub async fn config_targets_for_displays(
        self: &Arc<Self>,
        display_ids: &[DisplayId],
    ) -> crate::error::Result<Vec<ConfigTargetId>> {
        let settings = self.settings.get().ok_or_else(|| {
            crate::error::Error::Internal(anyhow::anyhow!("settings unavailable"))
        })?;
        let canvases = settings.canvases();
        let inner = self.inner.lock().await;
        let mut seen = HashSet::new();
        let mut targets = Vec::new();
        for display_id in display_ids {
            let display = inner
                .displays
                .get(display_id)
                .ok_or(crate::error::Error::DisplayNotFound(*display_id))?;
            let key = Self::settings_key_for(&display.info);
            let target = canvases
                .iter()
                .find(|(_, canvas)| canvas.members.contains_key(key))
                .map(|(canvas_id, _)| ConfigTargetId::Canvas(canvas_id.clone()))
                .unwrap_or(ConfigTargetId::Display(*display_id));
            if seen.insert(target.clone()) {
                targets.push(target);
            }
        }
        Ok(targets)
    }

    pub async fn expand_display_config_members(
        self: &Arc<Self>,
        display_ids: &[DisplayId],
    ) -> crate::error::Result<Vec<DisplayId>> {
        let targets = self.config_targets_for_displays(display_ids).await?;
        let mut display_ids = self
            .resolve_config_targets(Some(&targets))
            .await?
            .into_iter()
            .flat_map(|target| target.members.into_iter().map(|member| member.display_id))
            .collect::<Vec<_>>();
        display_ids.sort_unstable();
        display_ids.dedup();
        Ok(display_ids)
    }

    /// Enabled display links currently using `renderer_id`, ordered by id.
    pub async fn renderer_display_ids(self: &Arc<Self>, renderer_id: &str) -> Vec<DisplayId> {
        let inner = self.inner.lock().await;
        let mut ids: Vec<DisplayId> = inner
            .table
            .links_for_renderer(renderer_id)
            .into_iter()
            .filter(|link| link.enabled)
            .map(|link| link.display_id)
            .collect();
        ids.sort_unstable();
        ids.dedup();
        ids
    }

    /// Schedule or remove slots that no longer have an assignment.
    pub async fn mark_orphans(self: &Arc<Self>, keep: Option<&str>) -> Vec<RendererId> {
        let (candidates, lone_renderer_no_displays) = {
            let inner = self.inner.lock().await;
            let cs: Vec<RendererId> = inner
                .renderer_slots
                .keys()
                .cloned()
                .into_iter()
                .filter(|rid| {
                    if Some(rid.as_str()) == keep {
                        return false;
                    }
                    inner.table.links_for_renderer(rid).is_empty()
                        && inner
                            .renderer_slots
                            .get(rid)
                            .is_some_and(|slot| !slot.state.is_failed())
                })
                .collect();
            let lone = inner.displays.is_empty() && inner.renderer_slots.len() == 1;
            (cs, lone)
        };
        for rid in &candidates {
            if lone_renderer_no_displays {
                self.schedule_orphan_grace(rid.clone()).await;
            } else {
                self.kill_orphan_now(rid).await;
            }
        }
        if let Some(k) = keep {
            self.cancel_orphan_timer(k).await;
        }
        candidates
    }

    /// Mark `renderer_id` as orphaned. Reaps immediately unless this
    /// is the only renderer and no displays are registered.
    pub async fn mark_orphan(self: &Arc<Self>, renderer_id: RendererId) {
        let lone_renderer_no_displays = {
            let inner = self.inner.lock().await;
            if inner
                .renderer_slots
                .get(&renderer_id)
                .is_some_and(|slot| slot.state.is_failed())
            {
                return;
            }
            inner.displays.is_empty() && inner.renderer_slots.len() == 1
        };
        if lone_renderer_no_displays {
            self.schedule_orphan_grace(renderer_id).await;
        } else {
            self.kill_orphan_now(&renderer_id).await;
        }
    }

    async fn schedule_orphan_grace(self: &Arc<Self>, renderer_id: RendererId) {
        let weak = Arc::downgrade(self);
        let rid_for_task = renderer_id.clone();
        let task = tokio::spawn(async move {
            tokio::time::sleep(ORPHAN_REAP_TIMEOUT).await;
            let Some(this) = weak.upgrade() else { return };
            this.fire_orphan_reap(&rid_for_task).await;
        });
        let mut inner = self.inner.lock().await;
        if let Some(prev) = inner.orphan_timers.insert(renderer_id.clone(), task) {
            prev.abort();
        }
        log::debug!(
            "router: orphan timer scheduled for {renderer_id} ({:?})",
            ORPHAN_REAP_TIMEOUT
        );
    }

    async fn kill_orphan_now(self: &Arc<Self>, renderer_id: &str) {
        log::info!("router: reaping orphan renderer {renderer_id} immediately");
        if let Err(error) = self.kill_renderer_drop(renderer_id).await {
            log::warn!("router: kill orphan {renderer_id}: {error}");
        }
    }

    /// Cancel a pending orphan-reap timer for `renderer_id` (if any).
    /// Called when a renderer gains a display again.
    pub async fn cancel_orphan_timer(self: &Arc<Self>, renderer_id: &str) {
        let removed = self.inner.lock().await.orphan_timers.remove(renderer_id);
        if let Some(task) = removed {
            task.abort();
            log::debug!("router: orphan timer cancelled for {renderer_id}");
        }
    }

    /// Timer body: re-check the orphan condition under the lock and
    /// kill if it still holds, clearing the timer entry first.
    async fn fire_orphan_reap(self: &Arc<Self>, renderer_id: &str) {
        let still_orphan = {
            let mut inner = self.inner.lock().await;
            // Drop our own entry first so a concurrent re-mark sees an
            // empty slot and schedules a fresh timer.
            inner.orphan_timers.remove(renderer_id);
            let Some(slot) = inner.renderer_slots.get(renderer_id) else {
                return;
            };
            !slot.state.is_failed() && inner.table.links_for_renderer(renderer_id).is_empty()
        };
        if !still_orphan {
            return;
        }
        log::info!("router: reaping orphan renderer {renderer_id} after grace");
        if let Err(error) = self.kill_renderer_drop(renderer_id).await {
            log::warn!("router: kill orphan {renderer_id}: {error}");
        }
    }

    /// Fire an event to all subscribers. Send errors (no subscribers)
    /// are downgraded to debug logs.
    pub fn emit(&self, evt: RouterEvent) {
        if let Err(e) = self.events_tx.send(evt) {
            log::debug!("router: no event subscribers ({e})");
        }
    }

    pub fn subscribe_playback(&self) -> watch::Receiver<()> {
        self.playback_tx.subscribe()
    }

    pub async fn video_playback(
        &self,
        displays: &[DisplayId],
    ) -> HashMap<DisplayId, VideoPlayback> {
        let inner = self.inner.lock().await;
        let mut snapshots = HashMap::new();
        let mut result = HashMap::new();
        for &display_id in displays {
            let Some(link) = inner.table.active_link_for_display(display_id) else {
                continue;
            };
            let snapshot = snapshots.entry(&link.renderer_id).or_insert_with(|| {
                let slot = inner.renderer_slots.get(&link.renderer_id)?;
                let handle = inner.table.get_renderer(&link.renderer_id)?;
                if !matches!(
                    slot.state,
                    RendererLifecycleState::Running { generation, .. }
                        if generation == handle.process_generation
                ) {
                    return None;
                }
                let playback = handle.video_playback()?;
                Some(VideoPlayback {
                    wallpaper_id: slot.wallpaper_id.clone()?,
                    finished_at: playback.finished_at,
                    terminal: playback.terminal,
                })
            });
            if let Some(mut playback) = snapshot.clone() {
                playback.finished_at = playback.finished_at.filter(|time| *time > link.bound_at);
                result.insert(display_id, playback);
            }
        }
        result
    }

    pub async fn snapshot_wallpaper_presentations(
        self: &Arc<Self>,
    ) -> Vec<WallpaperPresentationInfo> {
        let inner = self.inner.lock().await;
        let mut presentations = BTreeMap::<
            String,
            (
                BTreeSet<WallpaperPresentationTarget>,
                WallpaperPresentationState,
            ),
        >::new();

        for link in inner.table.all_links() {
            let Some(slot) = inner.renderer_slots.get(&link.renderer_id) else {
                continue;
            };
            let Some(wallpaper_id) = slot.wallpaper_id.as_ref() else {
                continue;
            };
            let target = match &link.projection {
                LinkProjection::Independent => {
                    WallpaperPresentationTarget::Display(link.display_id)
                }
                LinkProjection::Canvas { canvas_id, .. } => {
                    WallpaperPresentationTarget::Canvas(canvas_id.clone())
                }
            };
            let state = match &slot.state {
                RendererLifecycleState::Running {
                    activity: RendererActivity::Playing | RendererActivity::Muted,
                    ..
                } => WallpaperPresentationState::Playing,
                RendererLifecycleState::Starting { .. } => WallpaperPresentationState::Starting,
                RendererLifecycleState::Running {
                    activity: RendererActivity::Paused,
                    ..
                } => WallpaperPresentationState::Paused,
                RendererLifecycleState::Stopping { .. }
                | RendererLifecycleState::Stopped { .. }
                | RendererLifecycleState::Killed { .. }
                | RendererLifecycleState::Failed { .. } => WallpaperPresentationState::Stopped,
            };
            let entry = presentations
                .entry(wallpaper_id.clone())
                .or_insert_with(|| (BTreeSet::new(), WallpaperPresentationState::Stopped));
            entry.0.insert(target);
            entry.1 = entry.1.max(state);
        }

        presentations
            .into_iter()
            .map(
                |(wallpaper_id, (targets, state))| WallpaperPresentationInfo {
                    wallpaper_id,
                    targets: targets.into_iter().collect(),
                    state,
                },
            )
            .collect()
    }

    /// Snapshot of a single display by id. Returns `None` if the
    /// display has been unregistered.
    pub async fn snapshot_display(self: &Arc<Self>, id: DisplayId) -> Option<DisplaySnapshot> {
        let inner = self.inner.lock().await;
        let s = inner.displays.get(&id)?;
        let link_rows = inner.table.links_for_display(id);
        let settings_key = Self::settings_key_for(&s.info).to_string();
        let canvas = self
            .canvas_for_info(&s.info)
            .map(|(id, canvas)| (id, Self::effective_canvas(&inner, canvas)));
        let canvas_id = canvas.as_ref().map(|(id, _)| id.clone());
        let canvas_rect = canvas
            .as_ref()
            .and_then(|(_, canvas)| canvas.members.get(&settings_key).map(|member| member.rect));
        let canvas_overlap_count = canvas_id.as_ref().map_or(0, |_| {
            inner
                .displays
                .values()
                .filter(|display| Self::settings_key_for(&display.info) == settings_key)
                .count() as u32
        });
        let selectable_target = canvas_id.is_none();
        let display_layout = self.resolved_layout(&s.info);
        let display_layout_source = self.display_layout_source(&s.info);
        let wallpaper_layout_override = link_rows.first().and_then(|l| {
            inner
                .wallpaper_layout_overrides
                .get(&l.renderer_id)
                .copied()
                .filter(|layout| !layout.is_empty())
        });
        let canvas_layout = link_rows.first().and_then(Self::canvas_layout_for_link);
        let (effective_layout, effective_layout_source) = if let Some(layout) = canvas_layout {
            (layout, LayoutSource::Canvas)
        } else if let Some(layout) = wallpaper_layout_override {
            (layout.apply_to(display_layout), LayoutSource::Wallpaper)
        } else {
            (display_layout, display_layout_source)
        };
        let links = link_rows
            .into_iter()
            .map(|l| DisplayLinkSnapshot {
                renderer_id: l.renderer_id,
                z_order: l.z_order,
                active: l.enabled,
            })
            .collect();
        Some(DisplaySnapshot {
            role: s.info.role,
            window_observation_caps: s.window_observation.capabilities,
            supports_color_transform: s.color_transform.is_some(),
            unsupported_window_exclusions: s.window_observation.unsupported,
            id,
            name: s.info.name.clone(),
            manual_paused: s.manual_paused,
            effective_paused: inner.effective_display_paused(s),
            instance_id: s.info.instance_id.clone(),
            settings_key,
            width: s.info.metrics.width,
            height: s.info.metrics.height,
            refresh_mhz: s.info.metrics.refresh_mhz,
            links,
            drm_render_major: s.gpu.major,
            drm_render_minor: s.gpu.minor,
            display_layout,
            effective_layout,
            effective_layout_source,
            canvas_id,
            canvas_rect,
            canvas_overlap_count,
            selectable_target,
            conditions: inner
                .display_conditions
                .get(&id)
                .cloned()
                .unwrap_or_default(),
        })
    }

    /// Snapshot of a single logical renderer slot by id.
    pub async fn snapshot_renderer(self: &Arc<Self>, id: &str) -> Option<RendererSnapshot> {
        let inner = self.inner.lock().await;
        let slot = inner.renderer_slots.get(id)?;
        let handle = inner.table.get_renderer(id);
        let (tw, th) = handle
            .as_ref()
            .map(|handle| handle.texture_size())
            .unwrap_or_default();
        Some(RendererSnapshot {
            id: id.to_string(),
            wp_type: slot.spawn_request.wp_type.clone(),
            name: slot.name.clone(),
            state: slot.state.clone(),
            pid: handle.as_ref().and_then(|handle| handle.pid).unwrap_or(0),
            drm_render_major: handle.as_ref().map(|handle| handle.gpu.major).unwrap_or(0),
            drm_render_minor: handle.as_ref().map(|handle| handle.gpu.minor).unwrap_or(0),
            texture_width: tw,
            texture_height: th,
            runtime_tags: handle
                .as_ref()
                .map(|handle| handle.runtime_tags())
                .unwrap_or_default(),
            conditions: inner
                .renderer_conditions
                .get(id)
                .cloned()
                .unwrap_or_default(),
            frame_pacing: handle
                .as_ref()
                .map(|handle| handle.frame_pacing())
                .unwrap_or_default(),
        })
    }

    /// Snapshot of every registered renderer, ordered by ascending id
    /// for UI stability.
    pub async fn snapshot_renderers(self: &Arc<Self>) -> Vec<RendererSnapshot> {
        let inner = self.inner.lock().await;
        let mut ids: Vec<_> = inner.renderer_slots.keys().cloned().collect();
        ids.sort_unstable();
        ids.into_iter()
            .filter_map(|id| {
                let slot = inner.renderer_slots.get(&id)?;
                let handle = inner.table.get_renderer(&id);
                let (tw, th) = handle
                    .as_ref()
                    .map(|handle| handle.texture_size())
                    .unwrap_or_default();
                Some(RendererSnapshot {
                    id: id.clone(),
                    wp_type: slot.spawn_request.wp_type.clone(),
                    name: slot.name.clone(),
                    state: slot.state.clone(),
                    pid: handle.as_ref().and_then(|handle| handle.pid).unwrap_or(0),
                    drm_render_major: handle.as_ref().map(|handle| handle.gpu.major).unwrap_or(0),
                    drm_render_minor: handle.as_ref().map(|handle| handle.gpu.minor).unwrap_or(0),
                    texture_width: tw,
                    texture_height: th,
                    runtime_tags: handle
                        .as_ref()
                        .map(|handle| handle.runtime_tags())
                        .unwrap_or_default(),
                    conditions: inner
                        .renderer_conditions
                        .get(&id)
                        .cloned()
                        .unwrap_or_default(),
                    frame_pacing: handle
                        .as_ref()
                        .map(|handle| handle.frame_pacing())
                        .unwrap_or_default(),
                })
            })
            .collect()
    }

    /// Snapshot of every registered display plus its assignments
    /// pointing at it, ordered by ascending id for UI stability.
    pub async fn snapshot_displays(self: &Arc<Self>) -> Vec<DisplaySnapshot> {
        let inner = self.inner.lock().await;
        let mut ids: Vec<DisplayId> = inner.displays.keys().copied().collect();
        ids.sort_unstable();
        ids.into_iter()
            .filter_map(|id| {
                let s = inner.displays.get(&id)?;
                let link_rows = inner.table.links_for_display(id);
                let settings_key = Self::settings_key_for(&s.info).to_string();
                let canvas = self
                    .canvas_for_info(&s.info)
                    .map(|(id, canvas)| (id, Self::effective_canvas(&inner, canvas)));
                let canvas_id = canvas.as_ref().map(|(id, _)| id.clone());
                let canvas_rect = canvas.as_ref().and_then(|(_, canvas)| {
                    canvas.members.get(&settings_key).map(|member| member.rect)
                });
                let canvas_overlap_count = canvas_id.as_ref().map_or(0, |_| {
                    inner
                        .displays
                        .values()
                        .filter(|display| Self::settings_key_for(&display.info) == settings_key)
                        .count() as u32
                });
                let selectable_target = canvas_id.is_none();
                let display_layout = self.resolved_layout(&s.info);
                let display_layout_source = self.display_layout_source(&s.info);
                let wallpaper_layout_override = link_rows.first().and_then(|l| {
                    inner
                        .wallpaper_layout_overrides
                        .get(&l.renderer_id)
                        .copied()
                        .filter(|layout| !layout.is_empty())
                });
                let canvas_layout = link_rows.first().and_then(Self::canvas_layout_for_link);
                let (effective_layout, effective_layout_source) =
                    if let Some(layout) = canvas_layout {
                        (layout, LayoutSource::Canvas)
                    } else if let Some(layout) = wallpaper_layout_override {
                        (layout.apply_to(display_layout), LayoutSource::Wallpaper)
                    } else {
                        (display_layout, display_layout_source)
                    };
                let links = link_rows
                    .into_iter()
                    .map(|l| DisplayLinkSnapshot {
                        renderer_id: l.renderer_id,
                        z_order: l.z_order,
                        active: l.enabled,
                    })
                    .collect();
                Some(DisplaySnapshot {
                    role: s.info.role,
                    window_observation_caps: s.window_observation.capabilities,
                    supports_color_transform: s.color_transform.is_some(),
                    unsupported_window_exclusions: s.window_observation.unsupported,
                    id,
                    name: s.info.name.clone(),
                    manual_paused: s.manual_paused,
                    effective_paused: inner.effective_display_paused(s),
                    instance_id: s.info.instance_id.clone(),
                    settings_key,
                    width: s.info.metrics.width,
                    height: s.info.metrics.height,
                    refresh_mhz: s.info.metrics.refresh_mhz,
                    links,
                    drm_render_major: s.gpu.major,
                    drm_render_minor: s.gpu.minor,
                    display_layout,
                    effective_layout,
                    effective_layout_source,
                    canvas_id,
                    canvas_rect,
                    canvas_overlap_count,
                    selectable_target,
                    conditions: inner
                        .display_conditions
                        .get(&id)
                        .cloned()
                        .unwrap_or_default(),
                })
            })
            .collect()
    }

    pub async fn snapshot_canvases(self: &Arc<Self>) -> CanvasCollectionSnapshot {
        let settings = self
            .settings
            .get()
            .expect("settings must be initialized before snapshots");
        let canvases = settings.canvases();
        let revision = settings.canvas_revision();
        let inner = self.inner.lock().await;
        let inherited = settings.resolved_global_layout();
        let links = inner.table.all_links();
        let mut snapshots = canvases
            .into_iter()
            .map(|(canvas_id, canvas)| {
                let effective = Self::effective_canvas(&inner, canvas.clone());
                let mut members = canvas
                    .members
                    .iter()
                    .map(|(settings_key, member)| {
                        let mut display_ids = inner
                            .displays
                            .iter()
                            .filter_map(|(display_id, display)| {
                                (Self::settings_key_for(&display.info) == settings_key)
                                    .then_some(*display_id)
                            })
                            .collect::<Vec<_>>();
                        display_ids.sort_unstable();
                        let minimum_scale_to =
                            Self::canvas_member_minimum_scale_to_locked(&inner, settings_key);
                        CanvasMemberSnapshot {
                            settings_key: settings_key.clone(),
                            rect: member.rect,
                            effective_rect: effective.members[settings_key].rect,
                            display_ids,
                            minimum_scale_to,
                            aspect_locked: member.aspect_locked,
                        }
                    })
                    .collect::<Vec<_>>();
                members.sort_by(|a, b| a.settings_key.cmp(&b.settings_key));
                CanvasSnapshot {
                    id: canvas_id.clone(),
                    name: canvas.name,
                    extent: crate::wallframe::display::placement::union(
                        effective.members.values().map(|member| member.rect),
                    ),
                    members,
                    layout_override: canvas.layout,
                    effective_layout: links
                        .iter()
                        .find_map(|link| match &link.projection {
                            LinkProjection::Canvas {
                                canvas_id: id,
                                layout,
                                ..
                            } if id == &canvas_id => Some(*layout),
                            _ => None,
                        })
                        .unwrap_or_else(|| settings.resolved_canvas_layout(&canvas_id, inherited)),
                    wallpaper_id: canvas.last_wallpaper,
                    revision,
                }
            })
            .collect::<Vec<_>>();
        snapshots.sort_by(|a, b| a.name.cmp(&b.name).then_with(|| a.id.cmp(&b.id)));
        CanvasCollectionSnapshot {
            canvases: snapshots,
            revision,
        }
    }

    fn canvas_member_minimum_scale_to_locked(
        inner: &Inner,
        settings_key: &str,
    ) -> Option<CanvasSize> {
        inner
            .displays
            .values()
            .filter(|display| Self::settings_key_for(&display.info) == settings_key)
            .map(|display| CanvasSize {
                width: display.info.metrics.width,
                height: display.info.metrics.height,
            })
            .reduce(CanvasSize::component_max)
    }

    fn canvas_member_minimums_locked(inner: &Inner) -> HashMap<String, CanvasSize> {
        let mut minimums = HashMap::new();
        for display in inner.displays.values() {
            let key = Self::settings_key_for(&display.info).to_string();
            let size = CanvasSize {
                width: display.info.metrics.width,
                height: display.info.metrics.height,
            };
            minimums
                .entry(key)
                .and_modify(|minimum: &mut CanvasSize| {
                    *minimum = minimum.component_max(size);
                })
                .or_insert(size);
        }
        minimums
    }

    pub async fn create_canvas_config(
        self: &Arc<Self>,
        draft: crate::settings::CanvasDraft,
    ) -> crate::error::Result<crate::settings::CanvasMutationReceipt> {
        // Keep live metrics locked through validation so a resize cannot interleave with the write.
        let inner = self.inner.lock().await;
        let minimums = Self::canvas_member_minimums_locked(&inner);
        let result = self
            .settings
            .get()
            .expect("settings must be initialized before Canvas mutation")
            .create_canvas(draft, &minimums);
        drop(inner);
        result
    }

    pub async fn update_canvas_config(
        self: &Arc<Self>,
        canvas_id: &str,
        expected_revision: u64,
        draft: crate::settings::CanvasDraft,
    ) -> crate::error::Result<crate::settings::CanvasMutationReceipt> {
        let inner = self.inner.lock().await;
        let minimums = Self::canvas_member_minimums_locked(&inner);
        let result = self
            .settings
            .get()
            .expect("settings must be initialized before Canvas mutation")
            .update_canvas(canvas_id, expected_revision, draft, &minimums);
        drop(inner);
        result
    }

    pub async fn configure_canvas_member_config(
        self: &Arc<Self>,
        canvas_id: &str,
        expected_revision: u64,
        settings_key: &str,
        config: crate::settings::CanvasMemberConfig,
    ) -> crate::error::Result<crate::settings::CanvasMutationReceipt> {
        let inner = self.inner.lock().await;
        let actual = Self::canvas_member_minimum_scale_to_locked(&inner, settings_key);
        let result = self
            .settings
            .get()
            .expect("settings must be initialized before Canvas mutation")
            .configure_canvas_member(canvas_id, expected_revision, settings_key, config, actual);
        drop(inner);
        result
    }

    /// Return persistable settings keys, excluding overlapping display identities.
    pub async fn display_settings_keys(
        self: &Arc<Self>,
        ids: &[DisplayId],
    ) -> Vec<(DisplayId, String)> {
        let inner = self.inner.lock().await;
        ids.iter()
            .filter_map(|did| {
                let s = inner.displays.get(did)?;
                let key = Self::settings_key_for(&s.info);
                (!inner.ambiguous_display_keys.contains(key)).then(|| (*did, key.to_string()))
            })
            .collect()
    }

    /// Emit a `LibraryUpsert` event so subscribers (UI) refresh their
    /// view. The router no longer caches library state.
    pub fn upsert_library(self: &Arc<Self>, snap: LibrarySnapshot) {
        self.emit(RouterEvent::LibraryUpsert(snap));
    }

    pub fn remove_library(self: &Arc<Self>, id: i64) {
        self.emit(RouterEvent::LibraryRemoved(id));
    }

    async fn on_renderer_bind(self: &Arc<Self>, renderer_id: &str) {
        let display_ids: Vec<DisplayId> = {
            let inner = self.inner.lock().await;
            inner
                .table
                .links_for_renderer(renderer_id)
                .into_iter()
                .filter(|l| l.enabled)
                .map(|l| l.display_id)
                .collect()
        };
        self.reconcile_buffer_flags().await;
        for did in display_ids {
            self.sync_display(did).await;
            self.reconcile_presentation_config(did).await;
        }
        self.reconcile_lifecycle_inner(None).await;
        // BindBuffers is also when the renderer's actual texture dims
        // become known; push a fresh renderer snapshot for the UI.
        if let Some(snap) = self.snapshot_renderer(renderer_id).await {
            self.emit(RouterEvent::RendererUpsert(snap));
        }
    }

    async fn on_renderer_frame(
        self: &Arc<Self>,
        renderer_id: &str,
        producer_generation: u64,
        buffer_index: u32,
        seq: u64,
        release_point: u64,
    ) {
        let mut inner = self.inner.lock().await;
        let Some(renderer) = inner.table.get_renderer(renderer_id) else {
            return;
        };
        // First pass: collect every display that should get this frame
        // so we can pre-compute fan-out width for the reaper.
        let recipients: Vec<(DisplayId, u64)> = inner
            .table
            .links_for_renderer(renderer_id)
            .into_iter()
            .filter(|link| link.enabled)
            .filter_map(|link| {
                let state = inner.displays.get(&link.display_id)?;
                let binding = state.binding.as_ref()?;
                if !binding.awaiting_color_frame && !inner.has_frame_demand(&link) {
                    return None;
                }
                (binding.pool.generation == producer_generation
                    && Arc::ptr_eq(&binding.renderer, &renderer))
                .then_some(binding)
                .filter(|binding| state.failed_binding_generation != Some(binding.wire_generation))
                .filter(|binding| binding.last_frame_seq.is_none_or(|last| seq > last))
                .map(|binding| (state.info.id, binding.wire_generation))
            })
            .collect();
        let identity = crate::wallframe::sync::FrameIdentity {
            buffer_generation: producer_generation,
            buffer_index,
            release_point,
        };
        let consumers = recipients
            .iter()
            .map(|(display_id, _)| {
                let state = inner
                    .displays
                    .get(display_id)
                    .expect("frame recipient disappeared while router lock is held");
                crate::wallframe::sync::FrameConsumerIdentity {
                    frame: identity,
                    renderer_id: renderer_id.to_string(),
                    display_id: state.info.id,
                    display_session_id: state.session_id,
                    display_name: state.info.name.clone(),
                    frame_seq: seq,
                }
            })
            .collect();
        let members = match renderer.register_frame_consumers(identity, consumers) {
            Ok(members) => members,
            Err(error) => {
                log::warn!(
                    "router: renderer {renderer_id}: failed to register release point \
                     {release_point} before fan-out: {error}"
                );
                return;
            }
        };
        let mut fulfilled_initial_frame = false;
        for ((display_id, wire_generation), member) in recipients.into_iter().zip(members) {
            let state = inner
                .displays
                .get_mut(&display_id)
                .expect("frame recipient disappeared while router lock is held");
            let completes_initial_frame = state.binding.as_ref().is_some_and(|binding| {
                binding.renderer.id == renderer_id
                    && binding.wire_generation == wire_generation
                    && binding.awaiting_initial_frame
            });
            let sent = state
                .tx
                .send(DisplayOutEvent::Frame {
                    renderer: renderer.clone(),
                    buffer_generation: wire_generation,
                    buffer_index,
                    seq,
                    consumption: state.consumption_permit(),
                    member: Some(member),
                })
                .is_ok();
            if sent {
                let binding = state
                    .binding
                    .as_mut()
                    .expect("matching frame recipient lost its binding");
                binding.last_frame_seq = Some(seq);
                binding.awaiting_color_frame = false;
                if completes_initial_frame {
                    binding.awaiting_initial_frame = false;
                    fulfilled_initial_frame = true;
                }
            }
        }
        drop(inner);
        if fulfilled_initial_frame {
            self.reconcile_lifecycle_inner(None).await;
        }
    }

    /// Compute the current Pause/Play diff and dispatch control
    /// messages outside the inner lock after lifecycle mutations.
    async fn reconcile_lifecycle(self: &Arc<Self>) {
        let reconcile_stop = {
            let inner = self.inner.lock().await;
            inner.auto_effects.stop
                || !inner.auto_stopped_renderers.is_empty()
                || inner.displays.values().any(|display| {
                    display.auto_replay.stop_applied || display.auto_replay.effects().stop_local
                })
        };
        if reconcile_stop {
            Box::pin(self.apply_auto_stop_links()).await;
        }
        self.reconcile_lifecycle_inner(None).await;
    }

    async fn reconcile_registered_lifecycle(self: &Arc<Self>, renderer_id: &str) {
        self.reconcile_lifecycle_inner(Some(renderer_id)).await;
    }

    async fn reconcile_lifecycle_inner(self: &Arc<Self>, registered_renderer: Option<&str>) {
        let _lifecycle = self.lifecycle_lock.lock().await;
        let audio_fade_ms = self.resolved_audio_fade_ms();
        let actions: Vec<(RendererId, ControlMsg, &'static str)> = {
            let mut inner = self.inner.lock().await;
            let mut out: Vec<(RendererId, ControlMsg, &'static str)> = Vec::new();
            for rid in inner.table.renderer_ids() {
                let links: Vec<Link> = inner
                    .table
                    .links_for_renderer(&rid)
                    .into_iter()
                    .filter(|l| l.enabled)
                    .collect();
                let has_active_link = !links.is_empty();
                let has_frame_demand = links.iter().any(|link| inner.has_playback_demand(link));
                let manual_paused = inner.renderer_manual_paused.contains(&rid);
                let manual_muted = inner.manual_muted;
                let other_playback_active = inner.other_playback_active;
                let should_pause = manual_paused || !has_frame_demand;
                let should_mute = manual_muted
                    || other_playback_active
                    || !has_active_link
                    || inner.auto_effects.mute;
                let previous_state = inner
                    .renderer_slots
                    .get(&rid)
                    .and_then(|slot| slot.state.activity());
                let target_state = if should_pause {
                    RendererActivity::Paused
                } else if should_mute {
                    RendererActivity::Muted
                } else {
                    RendererActivity::Playing
                };
                if target_state != RendererActivity::Playing {
                    inner.resume_retries.remove(&rid);
                }
                let Some(previous_state) = previous_state else {
                    continue;
                };
                if previous_state == target_state {
                    if registered_renderer == Some(rid.as_str())
                        && target_state == RendererActivity::Playing
                    {
                        out.push((
                            rid,
                            ControlMsg::Unmute {
                                transition: ControlTransition {
                                    fade_ms: audio_fade_ms,
                                },
                            },
                            "startup",
                        ));
                    }
                    continue;
                }
                if let Some(slot) = inner.renderer_slots.get_mut(&rid) {
                    let _ = slot.transition(RendererLifecycleEvent::ActivityResolved(target_state));
                }
                let clear_cause = if has_active_link {
                    "pause-clear"
                } else {
                    "ref-count"
                };
                let pause_cause = if manual_paused {
                    "manual"
                } else if has_active_link {
                    "auto-action"
                } else {
                    "ref-count"
                };
                let mute_cause = if manual_muted {
                    "manual"
                } else if other_playback_active {
                    "external-audio"
                } else if has_active_link {
                    "auto-action"
                } else {
                    "ref-count"
                };
                match (previous_state, target_state) {
                    (RendererActivity::Playing, RendererActivity::Paused) => {
                        out.push((
                            rid,
                            ControlMsg::Pause {
                                transition: ControlTransition {
                                    fade_ms: audio_fade_ms,
                                },
                            },
                            pause_cause,
                        ));
                    }
                    (RendererActivity::Playing, RendererActivity::Muted) => {
                        out.push((
                            rid,
                            ControlMsg::Mute {
                                transition: ControlTransition {
                                    fade_ms: audio_fade_ms,
                                },
                            },
                            mute_cause,
                        ));
                    }
                    (RendererActivity::Paused, RendererActivity::Playing) => {
                        out.push((
                            rid,
                            ControlMsg::Play {
                                transition: ControlTransition {
                                    fade_ms: audio_fade_ms,
                                },
                            },
                            clear_cause,
                        ));
                    }
                    (RendererActivity::Muted, RendererActivity::Playing) => {
                        out.push((
                            rid,
                            ControlMsg::Unmute {
                                transition: ControlTransition {
                                    fade_ms: audio_fade_ms,
                                },
                            },
                            clear_cause,
                        ));
                    }
                    (RendererActivity::Paused, RendererActivity::Muted) => {
                        out.push((
                            rid.clone(),
                            ControlMsg::Mute {
                                transition: ControlTransition { fade_ms: 0 },
                            },
                            mute_cause,
                        ));
                        out.push((
                            rid,
                            ControlMsg::Play {
                                transition: ControlTransition { fade_ms: 0 },
                            },
                            "state-switch",
                        ));
                    }
                    (RendererActivity::Muted, RendererActivity::Paused) => {
                        out.push((
                            rid.clone(),
                            ControlMsg::Pause {
                                transition: ControlTransition { fade_ms: 0 },
                            },
                            pause_cause,
                        ));
                        out.push((
                            rid,
                            ControlMsg::Unmute {
                                transition: ControlTransition { fade_ms: 0 },
                            },
                            "state-switch",
                        ));
                    }
                    _ => {}
                }
            }
            out
        };
        let mut changed_ids: Vec<RendererId> = Vec::new();
        for (id, _, _) in &actions {
            if !changed_ids.contains(id) {
                changed_ids.push(id.clone());
            }
        }
        for (id, msg, cause) in actions {
            let resume_control = ResumeControl::from_message(&msg);
            let label = lifecycle_control_label(&msg);
            if let Err(e) = self.mgr.send_control(&id, msg).await {
                log::warn!("{label} renderer {id}: {e}");
                if let Some(control) = resume_control {
                    self.schedule_resume_retry(&id, control).await;
                }
            } else {
                log::debug!("{label} renderer {id} ({cause})");
                if resume_control.is_some() {
                    self.clear_resume_retry(&id).await;
                }
            }
        }
        let display_ids: Vec<DisplayId> = {
            let inner = self.inner.lock().await;
            inner.displays.keys().copied().collect()
        };
        for display_id in display_ids {
            self.reconcile_presentation_config(display_id).await;
        }
        self.reconcile_display_consumption().await;
        self.refresh_runtime_health().await;
        for id in changed_ids {
            if let Some(snap) = self.snapshot_renderer(&id).await {
                self.emit(RouterEvent::RendererUpsert(snap));
            }
        }
    }

    async fn clear_resume_retry(&self, renderer_id: &str) {
        let mut inner = self.inner.lock().await;
        inner.resume_retries.remove(renderer_id);
        if let Some(task) = inner.resume_retry_tasks.remove(renderer_id) {
            task.abort();
        }
    }

    async fn schedule_resume_retry(self: &Arc<Self>, renderer_id: &str, control: ResumeControl) {
        let scheduled = {
            let mut inner = self.inner.lock().await;
            if inner
                .renderer_slots
                .get(renderer_id)
                .is_none_or(|slot| slot.state.activity() != Some(RendererActivity::Playing))
                || inner.table.get_renderer(renderer_id).is_none()
            {
                inner.resume_retries.remove(renderer_id);
                None
            } else if inner.resume_retries.contains_key(renderer_id) {
                None
            } else {
                inner.next_resume_retry_generation =
                    inner.next_resume_retry_generation.wrapping_add(1);
                let generation = inner.next_resume_retry_generation;
                inner.resume_retries.insert(
                    renderer_id.to_string(),
                    ResumeRetry {
                        control,
                        failures: 1,
                        generation,
                    },
                );
                Some(generation)
            }
        };
        let Some(generation) = scheduled else {
            return;
        };
        let delay = resume_retry_delay(1);
        log::warn!(
            "router: {} {renderer_id} failed 1 time(s); retrying in {delay:?}",
            control.label()
        );
        let router = Arc::clone(self);
        let renderer_id = renderer_id.to_string();
        let task_renderer_id = renderer_id.clone();
        let task = tokio::spawn(async move {
            router
                .run_renderer_resume_retry(task_renderer_id, generation)
                .await;
        });
        self.inner
            .lock()
            .await
            .resume_retry_tasks
            .insert(renderer_id.to_string(), task);
    }

    async fn run_renderer_resume_retry(self: &Arc<Self>, renderer_id: RendererId, generation: u64) {
        loop {
            let (control, failures) = {
                let mut inner = self.inner.lock().await;
                let Some(retry) = inner.resume_retries.get(&renderer_id).copied() else {
                    return;
                };
                if retry.generation != generation {
                    return;
                }
                if inner
                    .renderer_slots
                    .get(&renderer_id)
                    .is_none_or(|slot| slot.state.activity() != Some(RendererActivity::Playing))
                    || inner.table.get_renderer(&renderer_id).is_none()
                {
                    inner.resume_retries.remove(&renderer_id);
                    return;
                }
                (retry.control, retry.failures)
            };

            tokio::time::sleep(resume_retry_delay(failures)).await;

            let _lifecycle = self.lifecycle_lock.lock().await;
            {
                let mut inner = self.inner.lock().await;
                let Some(retry) = inner.resume_retries.get(&renderer_id).copied() else {
                    return;
                };
                if retry.generation != generation {
                    return;
                }
                if inner
                    .renderer_slots
                    .get(&renderer_id)
                    .is_none_or(|slot| slot.state.activity() != Some(RendererActivity::Playing))
                    || inner.table.get_renderer(&renderer_id).is_none()
                {
                    inner.resume_retries.remove(&renderer_id);
                    return;
                }
            }

            match self
                .mgr
                .send_control(&renderer_id, control.into_message())
                .await
            {
                Ok(()) => {
                    let mut inner = self.inner.lock().await;
                    if inner
                        .resume_retries
                        .get(&renderer_id)
                        .is_some_and(|retry| retry.generation == generation)
                    {
                        inner.resume_retries.remove(&renderer_id);
                    }
                    log::info!(
                        "router: {} renderer {renderer_id} retry succeeded",
                        control.label()
                    );
                    return;
                }
                Err(e) => {
                    let failures = {
                        let mut inner = self.inner.lock().await;
                        let Some(retry) = inner.resume_retries.get_mut(&renderer_id) else {
                            return;
                        };
                        if retry.generation != generation {
                            return;
                        }
                        retry.failures = retry.failures.saturating_add(1);
                        retry.failures
                    };
                    let delay = resume_retry_delay(failures);
                    log::warn!(
                        "router: {} {renderer_id} failed {failures} time(s): {e}; retrying in {delay:?}",
                        control.label()
                    );
                }
            }
        }
    }

    /// Re-run the modifier picker for every (renderer, display) link
    /// the router knows about.
    async fn reconcile_buffer_flags(self: &Arc<Self>) {
        // Snapshot caps under the inner lock; pick() is pure and runs
        // outside the critical section.
        struct Pair {
            rid: RendererId,
            did: DisplayId,
            producer: crate::wallframe::dma::negotiate::PeerCaps,
            consumer: crate::wallframe::dma::negotiate::PeerCaps,
        }
        let pairs: Vec<Pair> = {
            let inner = self.inner.lock().await;
            let mut out = Vec::new();
            for rid in inner.table.renderer_ids() {
                let Some(renderer) = inner.table.get_renderer(&rid) else {
                    continue;
                };
                if renderer.automatic_resolution() {
                    continue;
                }
                let Some(producer_caps) = renderer.format_caps() else {
                    continue; // legacy renderer — skip silently
                };
                for link in inner.table.links_for_renderer(&rid) {
                    if !link.enabled {
                        continue;
                    }
                    let Some(state) = inner.displays.get(&link.display_id) else {
                        continue;
                    };
                    out.push(Pair {
                        rid: rid.clone(),
                        did: link.display_id,
                        producer: producer_caps.clone(),
                        consumer: state.consumer_caps.clone(),
                    });
                }
            }
            out
        };
        // Dispatch the picked scheme via NegotiateBuffers; for fan-out,
        // the last compatible per-display pick currently wins.
        let mut by_renderer: std::collections::HashMap<
            RendererId,
            crate::wallframe::dma::negotiate::NegotiatedScheme,
        > = std::collections::HashMap::new();
        for p in pairs {
            match crate::wallframe::dma::negotiate::pick(&p.producer, &p.consumer) {
                Ok(scheme) => {
                    log::info!(
                        "router: pick({rid}, display {did}) = \
                         path={path:?} mem_source={ms:?} \
                         fourcc=0x{fourcc:08x} modifier=0x{modifier:x} \
                         plane_count={pc} sync=0x{sync:x} color=0x{color:x} \
                         mem_hint=0x{mem:x} count={count}",
                        rid = p.rid,
                        did = p.did,
                        path = scheme.path,
                        ms = scheme.mem_source,
                        fourcc = scheme.fourcc,
                        modifier = scheme.modifier,
                        pc = scheme.plane_count,
                        sync = scheme.sync_mode,
                        color = scheme.color,
                        mem = scheme.mem_hint,
                        count = scheme.count,
                    );
                    by_renderer.insert(p.rid.clone(), scheme);
                }
                Err(e) => {
                    log::warn!(
                        "router: pick({rid}, display {did}) failed: {e:?}",
                        rid = p.rid,
                        did = p.did,
                    );
                }
            }
        }
        // Outside the inner lock — send_negotiate_buffers takes its own.
        for (rid, scheme) in by_renderer {
            if let Err(e) = self.mgr.send_negotiate_buffers(&rid, scheme).await {
                log::warn!("router: NegotiateBuffers {rid}: {e}");
            }
        }
        self.reconcile_render_targets().await;
    }
}

#[cfg(test)]
mod tests {
    mod wallpaper_colors;

    use super::*;
    use crate::wallframe::renderer_manager::RendererManager;

    fn assignment_targets(display_ids: Vec<DisplayId>) -> Vec<AssignmentTarget> {
        vec![AssignmentTarget {
            projections: display_ids
                .iter()
                .copied()
                .map(|display_id| (display_id, LinkProjection::Independent))
                .collect(),
            display_ids,
        }]
    }

    #[test]
    fn lifecycle_control_labels_name_the_actual_action() {
        let transition = || ControlTransition { fade_ms: 0 };
        assert_eq!(
            lifecycle_control_label(&ControlMsg::Pause {
                transition: transition()
            }),
            "pause"
        );
        assert_eq!(
            lifecycle_control_label(&ControlMsg::Play {
                transition: transition()
            }),
            "play"
        );
        assert_eq!(
            lifecycle_control_label(&ControlMsg::Mute {
                transition: transition()
            }),
            "mute"
        );
        assert_eq!(
            lifecycle_control_label(&ControlMsg::Unmute {
                transition: transition()
            }),
            "unmute"
        );
    }

    fn progress_at(
        now: Instant,
        first_frame: bool,
    ) -> crate::wallframe::renderer_manager::RendererProgressSnapshot {
        crate::wallframe::renderer_manager::RendererProgressSnapshot {
            registered_at: now,
            bind_at: Some(now),
            buffer_generation: Some(1),
            first_frame_at: first_frame.then_some(now),
            last_frame_at: first_frame.then_some(now),
        }
    }

    fn release_wait_at(now: Instant) -> ReleaseWaitFact {
        let frame = crate::wallframe::sync::FrameIdentity {
            buffer_generation: 1,
            buffer_index: 0,
            release_point: 1,
        };
        ReleaseWaitFact {
            consumer: crate::wallframe::sync::FrameConsumerIdentity {
                frame,
                renderer_id: "r1".into(),
                display_id: 7,
                display_session_id: 70,
                display_name: "lock-screen".into(),
                frame_seq: 1,
            },
            state: crate::wallframe::sync::ReleaseWaitState::Armed,
            since: now,
        }
    }

    #[test]
    fn runtime_loading_clears_on_first_frame() {
        let now = Instant::now();
        let loading = evaluate_renderer_conditions(
            now,
            "r1",
            RendererActivity::Playing,
            true,
            RendererActivityMode::Continuous,
            progress_at(now, false),
            std::iter::empty(),
            None,
        );
        assert!(loading.iter().any(|condition| {
            condition.kind == RuntimeConditionKind::Loading && condition.reason == "first_frame"
        }));

        let ready = evaluate_renderer_conditions(
            now,
            "r1",
            RendererActivity::Playing,
            true,
            RendererActivityMode::Continuous,
            progress_at(now, true),
            std::iter::empty(),
            None,
        );
        assert!(!ready
            .iter()
            .any(|condition| condition.kind == RuntimeConditionKind::Loading));
    }

    #[test]
    fn runtime_release_wait_uses_soft_and_hard_deadlines() {
        let started = Instant::now();
        let evaluate = |elapsed| {
            evaluate_renderer_conditions(
                started + elapsed,
                "r1",
                RendererActivity::Playing,
                true,
                RendererActivityMode::OnDemand,
                progress_at(started, true),
                std::iter::once(release_wait_at(started)),
                None,
            )
        };
        assert!(!evaluate(Duration::from_millis(1999))
            .iter()
            .any(|condition| condition.kind == RuntimeConditionKind::Waiting));
        assert!(evaluate(Duration::from_secs(2))
            .iter()
            .any(|condition| condition.kind == RuntimeConditionKind::Waiting));
        let hard = evaluate(Duration::from_secs(10));
        assert!(hard
            .iter()
            .any(|condition| condition.kind == RuntimeConditionKind::Waiting));
        assert!(hard
            .iter()
            .any(|condition| condition.kind == RuntimeConditionKind::Hang));
    }

    #[test]
    fn runtime_frame_hang_is_gated_by_activity_lifecycle_and_audience() {
        let started = Instant::now();
        let now = started + Duration::from_secs(10);
        let has_frame_hang = |activity, status, audience| {
            evaluate_renderer_conditions(
                now,
                "r1",
                status,
                audience,
                activity,
                progress_at(started, true),
                std::iter::empty(),
                None,
            )
            .iter()
            .any(|condition| condition.reason == "frame_progress")
        };
        assert!(has_frame_hang(
            RendererActivityMode::Continuous,
            RendererActivity::Playing,
            true
        ));
        assert!(!has_frame_hang(
            RendererActivityMode::OnDemand,
            RendererActivity::Playing,
            true
        ));
        assert!(!has_frame_hang(
            RendererActivityMode::Continuous,
            RendererActivity::Paused,
            true
        ));
        assert!(!has_frame_hang(
            RendererActivityMode::Continuous,
            RendererActivity::Playing,
            false
        ));
    }

    fn reg(name: &str, w: u32, h: u32) -> DisplayRegistration {
        use crate::wallframe::dma::negotiate as N;
        DisplayRegistration {
            role: DisplayRole::Desktop,
            window_observation_caps: None,
            name: name.into(),
            instance_id: None,
            metrics: DisplayMetrics {
                width: w,
                height: h,
                refresh_mhz: 60_000,
            },
            pause_effect_caps: 0,
            transition_caps: 0,
            supports_color_transform: false,
            consumer_caps: build_caps(N::DRM_FORMAT_ABGR8888, &[(N::DRM_FORMAT_MOD_LINEAR, 1)], 0),
            window_state_flags: 0,
        }
    }

    async fn retained_renderer_with_display(router: &Arc<Router>) -> DisplayId {
        let display = router.register_display(reg("DP-1", 1920, 1080)).await;
        let mut inner = router.inner.lock().await;
        inner.renderer_slots.insert(
            "r1".into(),
            RendererSlot::retained(
                crate::wallframe::renderer_manager::SpawnRequest {
                    wp_type: "image".into(),
                    renderer_name: Some("image".into()),
                    ..Default::default()
                },
                "image".into(),
            ),
        );
        inner.table.add_link("r1".into(), display.id);
        display.id
    }

    #[tokio::test]
    async fn video_playback_tracks_current_bindings_and_process() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let (video, _peer) = RendererHandle::test_stub_with_peer("r1", "video");
        mgr.register_test_handle(video.clone()).await;
        router.register_renderer(video.clone()).await;
        let first = router.register_display(reg("DP-1", 1920, 1080)).await.id;
        let second = router.register_display(reg("DP-2", 1920, 1080)).await.id;
        let displays = [first, second];
        {
            let mut inner = router.inner.lock().await;
            let slot = inner.renderer_slots.get_mut("r1").unwrap();
            slot.wallpaper_id = Some("10".into());
            slot.state = RendererLifecycleState::Running {
                generation: video.process_generation,
                activity: RendererActivity::Paused,
            };
        }
        let mut changes = router.subscribe_playback();
        assert!(router.video_playback(&displays).await.is_empty());
        video.test_playback_event(EventMsg::PlaybackCapabilities);
        tokio::time::timeout(Duration::from_secs(1), changes.changed())
            .await
            .unwrap()
            .unwrap();
        let snapshots = router.video_playback(&displays).await;
        assert_eq!(snapshots[&first].wallpaper_id, "10");
        assert!(snapshots[&first].finished_at.is_none());

        video.test_playback_event(EventMsg::PlaybackFinished {
            sequence: 1,
            terminal: 0,
        });
        tokio::time::timeout(Duration::from_secs(1), changes.changed())
            .await
            .unwrap()
            .unwrap();
        let snapshots = router.video_playback(&displays).await;
        assert!(snapshots[&first].finished_at.is_some());
        assert_eq!(snapshots[&first], snapshots[&second]);

        let rebound = router
            .inner
            .lock()
            .await
            .table
            .add_link("r1".into(), second);
        assert!(changes.has_changed().unwrap());
        let snapshots = router.video_playback(&displays).await;
        assert!(snapshots[&first].finished_at.is_some());
        assert!(snapshots[&second].finished_at.is_none());
        router
            .inner
            .lock()
            .await
            .table
            .set_link_enabled(rebound, false);
        assert!(!router.video_playback(&displays).await.contains_key(&second));

        let mut next = RendererHandle::test_stub("r1", "video");
        Arc::get_mut(&mut next).unwrap().process_generation = video.process_generation + 1;
        next.test_playback_event(EventMsg::PlaybackCapabilities);
        changes.borrow_and_update();
        router.inner.lock().await.table.add_renderer(next.clone());
        assert!(changes.has_changed().unwrap());
        assert!(router.video_playback(&displays).await.is_empty());
        {
            let mut inner = router.inner.lock().await;
            let slot = inner.renderer_slots.get_mut("r1").unwrap();
            slot.state = RendererLifecycleState::Running {
                generation: next.process_generation,
                activity: RendererActivity::Playing,
            };
        }
        video.test_playback_event(EventMsg::PlaybackFinished {
            sequence: 2,
            terminal: 1,
        });
        let current = router.video_playback(&displays).await;
        assert_eq!(current.len(), 1);
        assert_eq!(current[&first].finished_at, None);
        assert!(!current[&first].terminal);
        next.test_playback_event(EventMsg::PlaybackFinished {
            sequence: 1,
            terminal: 1,
        });
        router
            .inner
            .lock()
            .await
            .table
            .set_link_enabled(rebound, true);
        let current = router.video_playback(&displays).await;
        assert!(current[&first].finished_at.is_some());
        assert!(current[&second].finished_at.is_none());
        assert!(current[&second].terminal);
    }

    #[tokio::test]
    async fn wallpaper_presentations_group_targets_and_keep_inactive_assignments() {
        let router = Router::new(Arc::new(RendererManager::new_default()));
        let first = router.register_display(reg("DP-1", 1920, 1080)).await.id;
        let second = router.register_display(reg("DP-2", 1920, 1080)).await.id;
        let third = router.register_display(reg("DP-3", 1920, 1080)).await.id;
        let layout = router.resolved_layout_default();
        let rect = CanvasRect {
            x: 0,
            y: 0,
            width: 1920,
            height: 1080,
        };

        let mut inner = router.inner.lock().await;
        let mut shared = RendererSlot::retained(Default::default(), "image".into());
        shared.wallpaper_id = Some("10".into());
        shared.state = RendererLifecycleState::Running {
            generation: 1,
            activity: RendererActivity::Muted,
        };
        inner.renderer_slots.insert("shared".into(), shared);
        let mut paused = RendererSlot::retained(Default::default(), "video".into());
        paused.wallpaper_id = Some("20".into());
        paused.state = RendererLifecycleState::Running {
            generation: 1,
            activity: RendererActivity::Paused,
        };
        inner.renderer_slots.insert("paused".into(), paused);
        inner.table.add_link("shared".into(), first);
        inner.table.add_link_with_projection(
            "shared".into(),
            second,
            false,
            LinkProjection::Canvas {
                canvas_id: "desk".into(),
                extent: rect,
                member: rect,
                layout,
            },
        );
        inner.table.add_link_with_projection(
            "shared".into(),
            third,
            false,
            LinkProjection::Canvas {
                canvas_id: "desk".into(),
                extent: rect,
                member: rect,
                layout,
            },
        );
        drop(inner);

        let snapshot = router.snapshot_wallpaper_presentations().await;
        assert_eq!(snapshot.len(), 1);
        assert_eq!(snapshot[0].wallpaper_id, "10");
        assert_eq!(snapshot[0].state, WallpaperPresentationState::Playing);
        assert_eq!(
            snapshot[0].targets,
            vec![
                WallpaperPresentationTarget::Display(first),
                WallpaperPresentationTarget::Canvas("desk".into()),
            ]
        );

        let mut inner = router.inner.lock().await;
        inner
            .table
            .add_link_with_enabled("paused".into(), third, false);
        drop(inner);
        let snapshot = router.snapshot_wallpaper_presentations().await;
        assert_eq!(snapshot.len(), 2);
        assert_eq!(snapshot[1].wallpaper_id, "20");
        assert_eq!(snapshot[1].state, WallpaperPresentationState::Paused);
    }

    #[tokio::test(start_paused = true)]
    async fn auto_replay_start_waits_for_a_stable_window() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        retained_renderer_with_display(&router).await;

        router
            .request_renderer_start("r1", RendererStartCause::AutoReplayResume)
            .await
            .unwrap();
        tokio::time::advance(Duration::from_millis(1999)).await;
        tokio::task::yield_now().await;

        let snapshot = router.snapshot_renderer("r1").await.unwrap();
        assert!(matches!(
            snapshot.state,
            RendererLifecycleState::Stopped { keep: true, .. }
        ));
        assert!(mgr.get("r1").await.is_none());

        tokio::time::advance(Duration::from_millis(1)).await;
        for _ in 0..4 {
            tokio::task::yield_now().await;
        }
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Failed { .. }
        ));
    }

    #[tokio::test(start_paused = true)]
    async fn stopping_cancels_and_a_later_resume_restarts_the_window() {
        let router = Router::new(Arc::new(RendererManager::new_default()));
        retained_renderer_with_display(&router).await;

        router
            .request_renderer_start("r1", RendererStartCause::AutoReplayResume)
            .await
            .unwrap();
        let first = router
            .inner
            .lock()
            .await
            .renderer_slots
            .get("r1")
            .unwrap()
            .pending_start
            .unwrap();
        tokio::time::advance(Duration::from_secs(1)).await;
        router.begin_retained_stop("r1").await;
        assert!(router
            .inner
            .lock()
            .await
            .renderer_slots
            .get("r1")
            .is_some_and(|slot| slot.pending_start.is_none()));

        router
            .request_renderer_start("r1", RendererStartCause::AutoReplayResume)
            .await
            .unwrap();
        let second = router
            .inner
            .lock()
            .await
            .renderer_slots
            .get("r1")
            .unwrap()
            .pending_start
            .unwrap();
        assert_ne!(first.token, second.token);
        assert!(second.not_before > first.not_before);

        tokio::time::advance(Duration::from_secs(1)).await;
        tokio::task::yield_now().await;
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Stopped { keep: true, .. }
        ));
    }

    #[tokio::test(start_paused = true)]
    async fn background_apply_updates_spec_without_resetting_replay_deadline() {
        let router = Router::new(Arc::new(RendererManager::new_default()));
        let display_id = retained_renderer_with_display(&router).await;
        router
            .request_renderer_start("r1", RendererStartCause::AutoReplayResume)
            .await
            .unwrap();
        let pending = router
            .inner
            .lock()
            .await
            .renderer_slots
            .get("r1")
            .unwrap()
            .pending_start
            .unwrap();
        let mut spawn_request = crate::wallframe::renderer_manager::SpawnRequest {
            wp_type: "image".into(),
            renderer_name: Some("image".into()),
            ..Default::default()
        };
        spawn_request
            .extras
            .insert("path".into(), "/latest.png".into());

        let receipt = router
            .apply_assignment(ApplyAssignment {
                wallpaper_id: "1".into(),
                spawn_request,
                targets: assignment_targets(vec![display_id]),
                duplicate_renderers: false,
                wallpaper_display: WallpaperDisplayOverrides::default(),
                preempt_pending_start: false,
            })
            .await
            .unwrap();

        assert_eq!(receipt.activation, AssignmentActivation::Deferred);
        let inner = router.inner.lock().await;
        let slot = inner.renderer_slots.get("r1").unwrap();
        let current = slot.pending_start.unwrap();
        assert_eq!(current.token, pending.token);
        assert_eq!(current.not_before, pending.not_before);
        assert_eq!(
            slot.spawn_request.extras.get("path").unwrap(),
            "/latest.png"
        );
    }

    #[tokio::test(start_paused = true)]
    async fn interactive_apply_preempts_pending_replay_start() {
        let router = Router::new(Arc::new(RendererManager::new_default()));
        let display_id = retained_renderer_with_display(&router).await;
        router
            .request_renderer_start("r1", RendererStartCause::AutoReplayResume)
            .await
            .unwrap();

        let result = router
            .apply_assignment(ApplyAssignment {
                wallpaper_id: "1".into(),
                spawn_request: crate::wallframe::renderer_manager::SpawnRequest {
                    wp_type: "video".into(),
                    renderer_name: Some("video".into()),
                    ..Default::default()
                },
                targets: assignment_targets(vec![display_id]),
                duplicate_renderers: false,
                wallpaper_display: WallpaperDisplayOverrides::default(),
                preempt_pending_start: true,
            })
            .await;

        assert!(matches!(
            result,
            Err(crate::error::Error::RendererNotFound(renderer)) if renderer == "video"
        ));
        let inner = router.inner.lock().await;
        let slot = inner.renderer_slots.get("r1").unwrap();
        assert!(slot.pending_start.is_none());
        assert!(matches!(slot.state, RendererLifecycleState::Failed { .. }));
    }

    #[tokio::test(start_paused = true)]
    async fn interactive_apply_does_not_bypass_auto_stop() {
        let router = Router::new(Arc::new(RendererManager::new_default()));
        let display_id = retained_renderer_with_display(&router).await;
        {
            let mut inner = router.inner.lock().await;
            inner
                .displays
                .get_mut(&display_id)
                .unwrap()
                .auto_replay
                .stop_applied = true;
            for link in inner.table.links_for_display(display_id) {
                inner.table.set_link_enabled(link.id, false);
            }
        }

        let receipt = router
            .apply_assignment(ApplyAssignment {
                wallpaper_id: "1".into(),
                spawn_request: crate::wallframe::renderer_manager::SpawnRequest {
                    wp_type: "video".into(),
                    renderer_name: Some("video".into()),
                    ..Default::default()
                },
                targets: assignment_targets(vec![display_id]),
                duplicate_renderers: false,
                wallpaper_display: WallpaperDisplayOverrides::default(),
                preempt_pending_start: true,
            })
            .await
            .unwrap();

        assert_eq!(receipt.activation, AssignmentActivation::Deferred);
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Stopped { keep: true, .. }
        ));
    }

    #[tokio::test]
    async fn explicit_spawn_uses_lifecycle_and_preserves_typed_errors() {
        let router = Router::new(Arc::new(RendererManager::new_default()));
        let result = router
            .spawn_renderer(crate::wallframe::renderer_manager::SpawnRequest {
                wp_type: "video".into(),
                renderer_name: Some("video".into()),
                ..Default::default()
            })
            .await;

        assert!(matches!(
            result,
            Err(crate::error::Error::RendererNotFound(renderer)) if renderer == "video"
        ));
        assert!(router.snapshot_renderers().await.is_empty());
    }

    async fn stopping_renderer_with_display(mgr: &Arc<RendererManager>, router: &Arc<Router>) {
        let renderer = RendererHandle::test_stub("r1", "image");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        router.register_display(reg("DP-1", 1920, 1080)).await;
        router.begin_retained_stop("r1").await;
    }

    #[tokio::test(start_paused = true)]
    async fn elapsed_replay_deadline_waits_for_stopping_process_exit() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        stopping_renderer_with_display(&mgr, &router).await;
        router
            .request_renderer_start("r1", RendererStartCause::AutoReplayResume)
            .await
            .unwrap();

        tokio::time::advance(lifecycle::AUTO_REPLAY_START_DELAY).await;
        tokio::task::yield_now().await;
        let slot = router
            .inner
            .lock()
            .await
            .renderer_slots
            .get("r1")
            .unwrap()
            .state
            .clone();
        assert!(matches!(
            slot,
            RendererLifecycleState::Stopping { keep: true, .. }
        ));

        let exit = mgr.stop("r1").await.unwrap();
        router.on_renderer_process_exit(exit).await;
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Failed { .. }
        ));
    }

    #[tokio::test(start_paused = true)]
    async fn stopped_process_keeps_the_remaining_replay_deadline() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        stopping_renderer_with_display(&mgr, &router).await;
        router
            .request_renderer_start("r1", RendererStartCause::AutoReplayResume)
            .await
            .unwrap();

        let exit = mgr.stop("r1").await.unwrap();
        router.on_renderer_process_exit(exit).await;
        tokio::time::advance(Duration::from_millis(1999)).await;
        tokio::task::yield_now().await;
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Stopped { keep: true, .. }
        ));

        tokio::time::advance(Duration::from_millis(1)).await;
        for _ in 0..4 {
            tokio::task::yield_now().await;
        }
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Failed { .. }
        ));
    }

    #[tokio::test]
    async fn killed_renderer_is_retained_without_restart() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "image");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        router.register_display(reg("DP-1", 1920, 1080)).await;

        let mut exit = mgr.stop("r1").await.unwrap();
        exit.kind = crate::wallframe::renderer_manager::RendererProcessExitKind::Killed;
        router.on_renderer_process_exit(exit).await;
        let inner = router.inner.lock().await;
        let slot = inner.renderer_slots.get("r1").unwrap();
        assert!(matches!(
            slot.state,
            RendererLifecycleState::Killed { keep: true, .. }
        ));
        assert!(slot.pending_start.is_none());
    }

    #[tokio::test]
    async fn snapshot_displays_empty() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr);
        assert!(router.snapshot_displays().await.is_empty());
    }

    #[tokio::test]
    async fn runtime_conditions_are_projected_to_linked_displays() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(Arc::clone(&mgr));
        let renderer = RendererHandle::test_stub("r-health", "image");
        mgr.register_test_handle(Arc::clone(&renderer)).await;
        router.register_renderer(renderer).await;
        let display = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;

        let renderer_snapshot = router.snapshot_renderer("r-health").await.unwrap();
        let display_snapshot = router.snapshot_display(display.id).await.unwrap();
        assert!(renderer_snapshot.conditions.iter().any(|condition| {
            condition.kind == RuntimeConditionKind::Loading && condition.reason == "first_frame"
        }));
        assert_eq!(display_snapshot.conditions, renderer_snapshot.conditions);
    }

    #[tokio::test]
    async fn poisoned_generation_recovery_is_single_flight() {
        let router = Router::new(Arc::new(RendererManager::new_default()));
        let consumer = release_wait_at(Instant::now()).consumer;
        let event = || crate::wallframe::sync::ReleaseEvent::GenerationPoisoned {
            consumer: consumer.clone(),
            reason: "kernel state unavailable".into(),
        };

        assert!(router.record_release_event(event()).await);
        assert!(!router.record_release_event(event()).await);
    }

    #[tokio::test]
    async fn snapshot_displays_sorted_by_id_with_metadata() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr);

        // register_display has no registered renderer, so no auto-link —
        // each display shows up with an empty link vector.
        let _h1 = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        let _h2 = router.register_display(reg("DP-1", 2560, 1440)).await;
        let _h3 = router.register_display(reg("eDP-1", 1366, 768)).await;

        let snap = router.snapshot_displays().await;
        assert_eq!(snap.len(), 3);

        // Stable ascending ordering by id — matches register order here.
        let ids: Vec<u64> = snap.iter().map(|d| d.id).collect();
        assert_eq!(ids, vec![1, 2, 3]);

        // Metadata round-trips unchanged.
        assert_eq!(snap[0].name, "HDMI-A-1");
        assert_eq!((snap[0].width, snap[0].height), (1920, 1080));
        assert_eq!(snap[1].name, "DP-1");
        assert_eq!((snap[1].width, snap[1].height), (2560, 1440));
        assert_eq!(snap[2].name, "eDP-1");
        assert_eq!((snap[2].width, snap[2].height), (1366, 768));

        // No renderers registered → every link vector is empty.
        for d in &snap {
            assert!(
                d.links.is_empty(),
                "display {} unexpectedly has links",
                d.id
            );
        }
    }

    fn reg_iid(name: &str, iid: &str) -> DisplayRegistration {
        let mut registration = reg(name, 1920, 1080);
        registration.instance_id = Some(iid.into());
        registration
    }

    async fn test_settings_store() -> Arc<crate::settings::SettingsStore> {
        let tmp = tempfile::tempdir().unwrap();
        let store =
            crate::settings::SettingsStore::load_or_default(tmp.path().join("settings.toml")).await;
        std::mem::forget(tmp);
        store
    }

    #[tokio::test]
    async fn lock_screen_does_not_migrate_legacy_desktop_preferences() {
        let router = Router::new(Arc::new(RendererManager::new_default()));
        let settings = test_settings_store().await;
        settings.update(|s| {
            s.displays.insert(
                "Screen".into(),
                crate::settings::DisplayPrefs {
                    fillmode: Some(FillMode::Stretched),
                    alias: Some("desktop alias".into()),
                    last_wallpaper: Some("desktop-wallpaper".into()),
                    ..Default::default()
                },
            );
        });
        router.attach_settings(settings.clone());
        let desktop = router
            .register_display(reg_iid("Screen", "kde-screen"))
            .await;
        assert_eq!(
            settings
                .display_prefs("kde-screen")
                .unwrap()
                .alias
                .as_deref(),
            Some("desktop alias")
        );
        let mut registration = reg_iid("Screen", "kde-lock-screen");
        registration.role = DisplayRole::LockScreen;
        let lock = router.register_display(registration).await;
        assert!(settings.display_prefs("kde-lock-screen").is_none());
        let snapshot = router.snapshot_display(lock.id).await.unwrap();
        assert_eq!(snapshot.effective_layout_source, LayoutSource::Global);
        assert_eq!(
            snapshot.display_layout.fillmode,
            settings.resolved_layout("kde-lock-screen").fillmode
        );
        assert_eq!(
            router
                .snapshot_display(desktop.id)
                .await
                .unwrap()
                .display_layout
                .fillmode,
            FillMode::Stretched
        );
        router.unregister_display(lock.id).await;
        let mut registration = reg_iid("Screen", "kde-lock-screen");
        registration.role = DisplayRole::LockScreen;
        let lock = router.register_display(registration).await;
        assert!(settings.display_prefs("kde-lock-screen").is_none());
        assert_eq!(
            router.snapshot_display(lock.id).await.unwrap().role,
            DisplayRole::LockScreen
        );
    }

    #[tokio::test]
    async fn display_settings_keys_prefers_instance_id() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr);

        let h1 = router.register_display(reg_iid("HDMI-A-1", "uuid-1")).await;
        let h2 = router.register_display(reg("DP-1", 2560, 1440)).await;

        let keys = router.display_settings_keys(&[h1.id, h2.id]).await;
        assert_eq!(keys, vec![(h1.id, "uuid-1".into()), (h2.id, "DP-1".into())]);

        // Unknown ids are dropped.
        let keys = router.display_settings_keys(&[h1.id, 9999]).await;
        assert_eq!(keys, vec![(h1.id, "uuid-1".into())]);
    }

    #[tokio::test]
    async fn reverse_registration_order_keeps_wallpaper_identity() {
        let settings = test_settings_store().await;
        settings.update(|state| {
            state
                .displays
                .entry("display-a".into())
                .or_default()
                .last_wallpaper = Some("wallpaper-a".into());
            state
                .displays
                .entry("display-b".into())
                .or_default()
                .last_wallpaper = Some("wallpaper-b".into());
        });
        let router = Router::new(Arc::new(RendererManager::new_default()));
        router.attach_settings(settings.clone());

        let b = router.register_display(reg_iid("Right", "display-b")).await;
        let a = router.register_display(reg_iid("Left", "display-a")).await;
        let by_id = router
            .snapshot_displays()
            .await
            .into_iter()
            .map(|display| (display.id, display.settings_key))
            .collect::<HashMap<_, _>>();

        assert_eq!(
            settings.resolved_last_wallpaper(&by_id[&a.id]).as_deref(),
            Some("wallpaper-a")
        );
        assert_eq!(
            settings.resolved_last_wallpaper(&by_id[&b.id]).as_deref(),
            Some("wallpaper-b")
        );
    }

    #[tokio::test]
    async fn duplicate_live_instance_id_is_kept_as_distinct_session_displays() {
        let router = Router::new(Arc::new(RendererManager::new_default()));
        let left = router
            .try_register_display(reg_iid("Left", "same-display"))
            .await
            .unwrap();
        let right = router
            .try_register_display(reg_iid("Right", "same-display"))
            .await
            .unwrap();

        assert_ne!(left.id, right.id);
        assert_eq!(router.display_count().await, 2);
        let snapshots = router.snapshot_displays().await;
        assert!(snapshots
            .iter()
            .all(|display| display.settings_key == "same-display"));
    }

    #[tokio::test]
    async fn canvas_membership_and_extent_are_projected_from_persistent_config() {
        let settings = test_settings_store().await;
        let receipt = settings
            .create_canvas(
                crate::settings::CanvasDraft {
                    name: "Office".into(),
                    members: HashMap::from([
                        (
                            "display-left".into(),
                            crate::settings::CanvasMemberPrefs {
                                rect: CanvasRect {
                                    x: -100,
                                    y: 20,
                                    width: 100,
                                    height: 100,
                                },
                                aspect_locked: true,
                            },
                        ),
                        (
                            "display-right".into(),
                            crate::settings::CanvasMemberPrefs {
                                rect: CanvasRect {
                                    x: 0,
                                    y: 20,
                                    width: 200,
                                    height: 100,
                                },
                                aspect_locked: true,
                            },
                        ),
                    ]),
                    layout: None,
                },
                &HashMap::new(),
            )
            .unwrap();
        let router = Router::new(Arc::new(RendererManager::new_default()));
        router.attach_settings(settings.clone());
        let left = router
            .register_display(DisplayRegistration {
                instance_id: Some("display-left".into()),
                ..reg("Left", 100, 100)
            })
            .await;
        let right = router
            .register_display(DisplayRegistration {
                instance_id: Some("display-right".into()),
                ..reg("Right", 200, 100)
            })
            .await;
        let left = router.snapshot_display(left.id).await.unwrap();
        let right = router.snapshot_display(right.id).await.unwrap();
        assert_eq!(left.canvas_id.as_deref(), Some(receipt.canvas_id.as_str()));
        assert_eq!(right.canvas_id.as_deref(), Some(receipt.canvas_id.as_str()));
        assert_eq!(
            left.canvas_rect,
            Some(CanvasRect {
                x: 0,
                y: 0,
                width: 100,
                height: 100,
            })
        );
        let canvas = router.snapshot_canvases().await;
        assert_eq!(canvas.canvases.len(), 1);
        assert_eq!(
            canvas.canvases[0].extent,
            Some(CanvasRect {
                x: 0,
                y: 0,
                width: 300,
                height: 100,
            })
        );
    }

    #[tokio::test]
    async fn canvas_member_resize_and_layout_refresh_every_projection() {
        let settings = test_settings_store().await;
        let receipt = settings
            .create_canvas(
                crate::settings::CanvasDraft {
                    name: "Office".into(),
                    members: HashMap::from([
                        (
                            "display-left".into(),
                            crate::settings::CanvasMemberPrefs {
                                rect: CanvasRect {
                                    x: 0,
                                    y: 0,
                                    width: 1920,
                                    height: 1080,
                                },
                                aspect_locked: true,
                            },
                        ),
                        (
                            "display-right".into(),
                            crate::settings::CanvasMemberPrefs {
                                rect: CanvasRect {
                                    x: 1920,
                                    y: 0,
                                    width: 1920,
                                    height: 1080,
                                },
                                aspect_locked: true,
                            },
                        ),
                    ]),
                    layout: None,
                },
                &HashMap::new(),
            )
            .unwrap();
        let manager = Arc::new(RendererManager::new_default());
        let router = Router::new(manager.clone());
        router.attach_settings(settings.clone());
        let renderer = RendererHandle::test_stub("canvas-renderer", "image");
        renderer.test_publish_pool(fake_published_pool(1, 3840, 1080));
        manager.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let mut left = router
            .register_display(reg_iid("Left", "display-left"))
            .await;
        let mut right = router
            .register_display(reg_iid("Right", "display-right"))
            .await;
        {
            let mut inner = router.inner.lock().await;
            let extent = CanvasRect {
                x: 0,
                y: 0,
                width: 3840,
                height: 1080,
            };
            for (display_id, member) in [
                (
                    left.id,
                    CanvasRect {
                        x: 0,
                        y: 0,
                        width: 1920,
                        height: 1080,
                    },
                ),
                (
                    right.id,
                    CanvasRect {
                        x: 1920,
                        y: 0,
                        width: 1920,
                        height: 1080,
                    },
                ),
            ] {
                inner.table.add_link_with_projection(
                    "canvas-renderer".into(),
                    display_id,
                    true,
                    LinkProjection::Canvas {
                        canvas_id: receipt.canvas_id.clone(),
                        extent,
                        member,
                        layout: settings.resolved_global_layout(),
                    },
                );
            }
        }
        router.sync_display(left.id).await;
        router.sync_display(right.id).await;
        let _ = last_composition_config(&mut left.rx);
        let _ = last_composition_config(&mut right.rx);
        let saved = settings.canvas(&receipt.canvas_id).unwrap();

        for (width, height, effective_width, effective_height) in
            [(2560, 1600, 2560, 1600), (1280, 800, 1920, 1200)]
        {
            router
                .set_display_metrics(
                    right.id,
                    DisplayMetrics {
                        width,
                        height,
                        refresh_mhz: 60_000,
                    },
                )
                .await;

            assert!(last_composition_config(&mut left.rx).is_some());
            assert!(last_composition_config(&mut right.rx).is_some());
            assert_eq!(settings.canvas(&receipt.canvas_id).unwrap(), saved);
            assert_eq!(settings.canvas_revision(), receipt.revision);

            let snapshot = router.snapshot_canvases().await;
            let right_member = snapshot.canvases[0]
                .members
                .iter()
                .find(|member| member.settings_key == "display-right")
                .unwrap();
            assert_eq!(right_member.rect, saved.members["display-right"].rect);
            assert_eq!(
                right_member.minimum_scale_to,
                Some(CanvasSize { width, height })
            );
            assert_eq!(
                right_member.effective_rect,
                CanvasRect {
                    x: 1920,
                    y: 0,
                    width: effective_width,
                    height: effective_height,
                }
            );
            assert_eq!(
                snapshot.canvases[0].extent,
                Some(CanvasRect {
                    x: 0,
                    y: 0,
                    width: 1920 + effective_width,
                    height: effective_height,
                })
            );
        }

        router
            .set_canvas_layout(
                &receipt.canvas_id,
                Some(FillMode::PreserveAspectFit),
                Some(crate::wallframe::display::layout::Location::new(25, 75)),
                Some(crate::wallframe::display::layout::Rotation::Cw90),
                false,
                false,
                false,
                Some(crate::wallframe::display::layout::Flip::Horizontal),
                false,
            )
            .await
            .unwrap();

        assert!(last_composition_config(&mut left.rx).is_some());
        assert!(last_composition_config(&mut right.rx).is_some());
        let canvas = settings.canvas(&receipt.canvas_id).unwrap();
        assert_eq!(
            canvas.layout,
            Some(crate::settings::CanvasLayoutPrefs {
                fillmode: Some(FillMode::PreserveAspectFit),
                location: Some(crate::wallframe::display::layout::Location::new(25, 75)),
                rotation: Some(crate::wallframe::display::layout::Rotation::Cw90),
                flip: Some(crate::wallframe::display::layout::Flip::Horizontal),
            })
        );
        assert_eq!(settings.canvas_revision(), receipt.revision);

        router
            .set_canvas_layout(
                &receipt.canvas_id,
                None,
                None,
                None,
                false,
                false,
                false,
                None,
                true,
            )
            .await
            .unwrap();
        let canvas = settings.canvas(&receipt.canvas_id).unwrap();
        let layout = canvas.layout.unwrap();
        assert_eq!(layout.flip, None);
        assert_eq!(
            layout.rotation,
            Some(crate::wallframe::display::layout::Rotation::Cw90)
        );
        assert_eq!(last_composition_config(&mut left.rx).unwrap().transform, 1);
        assert_eq!(last_composition_config(&mut right.rx).unwrap().transform, 1);

        router
            .set_renderer_wallpaper_layout_override(
                "canvas-renderer",
                WallpaperLayoutOverride {
                    flip: Some(crate::wallframe::display::layout::Flip::Both),
                    ..Default::default()
                },
            )
            .await;
        assert_eq!(last_composition_config(&mut left.rx).unwrap().transform, 3);
        assert_eq!(last_composition_config(&mut right.rx).unwrap().transform, 3);
        assert_eq!(
            router.snapshot_canvases().await.canvases[0]
                .effective_layout
                .flip,
            crate::wallframe::display::layout::Flip::Both
        );
    }

    #[tokio::test]
    async fn duplicate_canvas_members_attach_to_the_same_projection() {
        let settings = test_settings_store().await;
        let receipt = settings
            .create_canvas(
                crate::settings::CanvasDraft {
                    name: "Mirror".into(),
                    members: HashMap::from([(
                        "same-display".into(),
                        crate::settings::CanvasMemberPrefs {
                            rect: CanvasRect {
                                x: 0,
                                y: 0,
                                width: 1920,
                                height: 1080,
                            },
                            aspect_locked: true,
                        },
                    )]),
                    layout: None,
                },
                &HashMap::new(),
            )
            .unwrap();
        let manager = Arc::new(RendererManager::new_default());
        let router = Router::new(manager.clone());
        router.attach_settings(settings.clone());
        let renderer = RendererHandle::test_stub("canvas-renderer", "image");
        manager.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let first = router
            .register_display(reg_iid("Mirror A", "same-display"))
            .await;
        let rect = CanvasRect {
            x: 0,
            y: 0,
            width: 1920,
            height: 1080,
        };
        {
            let mut inner = router.inner.lock().await;
            inner.table.add_link_with_projection(
                "canvas-renderer".into(),
                first.id,
                true,
                LinkProjection::Canvas {
                    canvas_id: receipt.canvas_id.clone(),
                    extent: rect,
                    member: rect,
                    layout: settings.resolved_global_layout(),
                },
            );
        }

        let mut second_registration = reg_iid("Mirror B", "same-display");
        second_registration.metrics.width = 2560;
        second_registration.metrics.height = 720;
        let second = router.register_display(second_registration).await;
        let rect = CanvasRect {
            x: 0,
            y: 0,
            width: 2560,
            height: 1080,
        };
        let inner = router.inner.lock().await;
        for display_id in [first.id, second.id] {
            let links = inner.table.links_for_display(display_id);
            assert_eq!(links.len(), 1);
            assert!(matches!(
                &links[0].projection,
                LinkProjection::Canvas {
                    canvas_id,
                    extent,
                    member,
                    ..
                } if canvas_id == &receipt.canvas_id && *extent == rect && *member == rect
            ));
        }
        drop(inner);
        let canvas = router.snapshot_canvases().await;
        assert_eq!(canvas.canvases[0].members[0].display_ids.len(), 2);
        assert_eq!(
            canvas.canvases[0].members[0].minimum_scale_to,
            Some(CanvasSize {
                width: 2560,
                height: 1080,
            })
        );
    }

    #[tokio::test]
    async fn config_resolver_selects_each_canvas_once_and_rejects_member_display_targets() {
        let settings = test_settings_store().await;
        let receipt = settings
            .create_canvas(
                crate::settings::CanvasDraft {
                    name: "Office".into(),
                    members: HashMap::from([(
                        "canvas-display".into(),
                        crate::settings::CanvasMemberPrefs {
                            rect: CanvasRect {
                                x: 0,
                                y: 0,
                                width: 100,
                                height: 100,
                            },
                            aspect_locked: true,
                        },
                    )]),
                    layout: None,
                },
                &HashMap::new(),
            )
            .unwrap();
        let router = Router::new(Arc::new(RendererManager::new_default()));
        router.attach_settings(settings);
        let canvas_a = router
            .register_display(reg_iid("Canvas A", "canvas-display"))
            .await;
        let canvas_b = router
            .register_display(reg_iid("Canvas B", "canvas-display"))
            .await;
        let standalone = router.register_display(reg("Standalone", 100, 100)).await;

        let resolved = router.resolve_config_targets(None).await.unwrap();
        assert_eq!(resolved.len(), 2);
        let canvas = resolved
            .iter()
            .find(|target| target.id == ConfigTargetId::Canvas(receipt.canvas_id.clone()))
            .unwrap();
        assert_eq!(
            canvas
                .members
                .iter()
                .map(|member| member.display_id)
                .collect::<Vec<_>>(),
            vec![canvas_a.id, canvas_b.id]
        );
        assert!(resolved.iter().any(|target| {
            target.id == ConfigTargetId::Display(standalone.id) && target.members.len() == 1
        }));

        let member_target = router
            .resolve_config_targets(Some(&[ConfigTargetId::Display(canvas_a.id)]))
            .await;
        assert!(matches!(
            member_target,
            Err(crate::error::Error::DisplayBelongsToCanvas { display_id, canvas_id })
                if display_id == canvas_a.id && canvas_id == receipt.canvas_id
        ));
    }

    #[tokio::test]
    async fn registered_display_ids_and_renderer_display_ids_are_sorted() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());

        let r = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r).await;
        let h1 = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        let h2 = router.register_display(reg("DP-1", 2560, 1440)).await;

        assert_eq!(
            router.registered_display_ids(None).await,
            vec![h1.id, h2.id]
        );
        assert_eq!(
            router
                .registered_display_ids(Some(&[h2.id, 9999, h1.id, h2.id]))
                .await,
            vec![h1.id, h2.id]
        );
        assert_eq!(router.renderer_display_ids("r1").await, vec![h1.id, h2.id]);
    }

    #[tokio::test]
    async fn display_layout_set_targets_display_id_when_names_collide() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let settings = test_settings_store().await;
        router.attach_settings(settings.clone());

        let r = RendererHandle::test_stub("r1", "scene");
        r.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r.clone()).await;

        let mut h1 = router
            .register_display(reg_iid("KDE Screen", "iid-1"))
            .await;
        let mut h2 = router
            .register_display(reg_iid("KDE Screen", "iid-2"))
            .await;
        let _ = last_composition_config(&mut h1.rx);
        let _ = last_composition_config(&mut h2.rx);

        let target = router
            .set_display_layout(
                Some(h2.id),
                "KDE Screen".into(),
                Some(FillMode::PreserveAspectFit),
                None,
                None,
                None,
                false,
                false,
                false,
                None,
                false,
            )
            .await;

        assert_eq!(target, Some(h2.id));
        assert!(last_composition_config(&mut h1.rx).is_none());
        assert!(last_composition_config(&mut h2.rx).is_some());

        let snap = settings.snapshot();
        assert_eq!(
            snap.displays.get("iid-2").and_then(|p| p.fillmode),
            Some(FillMode::PreserveAspectFit)
        );
        assert!(snap.displays.get("iid-1").is_none());
        assert!(snap.displays.get("KDE Screen").is_none());
    }

    #[tokio::test]
    async fn display_flip_override_and_reset_update_composition() {
        use crate::wallframe::display::layout::{Flip, Rotation};

        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let settings = test_settings_store().await;
        router.attach_settings(settings.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let mut display = router
            .register_display(reg_iid("Screen", "flip-display"))
            .await;
        assert_eq!(
            last_composition_config(&mut display.rx).unwrap().transform,
            0
        );

        router
            .set_display_layout(
                Some(display.id),
                "Screen".into(),
                None,
                None,
                None,
                Some(Rotation::Cw90),
                false,
                false,
                false,
                Some(Flip::Horizontal),
                false,
            )
            .await;
        assert_eq!(
            last_composition_config(&mut display.rx).unwrap().transform,
            5
        );
        assert_eq!(
            settings.resolved_layout("flip-display").flip,
            Flip::Horizontal
        );

        router
            .set_display_layout(
                Some(display.id),
                "Screen".into(),
                None,
                None,
                None,
                None,
                false,
                false,
                false,
                None,
                true,
            )
            .await;
        assert_eq!(
            last_composition_config(&mut display.rx).unwrap().transform,
            1
        );
        assert_eq!(settings.resolved_layout("flip-display").flip, Flip::None);
        assert_eq!(settings.snapshot().displays["flip-display"].flip, None);
    }

    #[tokio::test]
    async fn snapshot_reflects_display_unregister() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr);

        let h1 = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        let h2 = router.register_display(reg("DP-1", 2560, 1440)).await;
        assert_eq!(router.snapshot_displays().await.len(), 2);

        router.unregister_display(h1.id).await;
        let snap = router.snapshot_displays().await;
        assert_eq!(snap.len(), 1);
        assert_eq!(snap[0].id, h2.id);
        assert_eq!(snap[0].name, "DP-1");
    }

    // -----------------------------------------------------------------
    // Orphan reaping

    /// Register a stub renderer with both the manager and the router
    /// so apply-side lookups can find it in both ownership structures.
    async fn add_stub_renderer(mgr: &Arc<RendererManager>, router: &Arc<Router>, id: &str) {
        let h = RendererHandle::test_stub(id, "scene");
        mgr.register_test_handle(h.clone()).await;
        router.register_renderer(h).await;
    }

    /// Are these ids still in the manager's live list?
    async fn live_renderers(mgr: &Arc<RendererManager>) -> Vec<RendererId> {
        let mut ids = mgr.list().await;
        ids.sort();
        ids
    }

    /// Yield enough times that any spawned task chains awaiting on
    /// inner-lock + spawn_blocking + child-wait paths can complete.
    async fn drain_executor() {
        for _ in 0..256 {
            tokio::task::yield_now().await;
        }
    }

    #[tokio::test(start_paused = true)]
    async fn renderers_fully_replaced_by_target_subset() {
        // r1 binds {A, B}, r2 binds {C}. relink target {A, B}: r1 is
        // fully replaced because every enabled link is in the target.
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        add_stub_renderer(&mgr, &router, "r1").await;
        add_stub_renderer(&mgr, &router, "r2").await;
        let a = router.register_display(reg("A", 1920, 1080)).await;
        let b = router.register_display(reg("B", 1920, 1080)).await;
        let c = router.register_display(reg("C", 1920, 1080)).await;
        // Initial auto-link picks the first renderer ("r1") for every
        // display. Move C onto r2.
        router.relink_displays_to(&[c.id], "r2").await;
        drain_executor().await;
        // After this point the table is: r1 ↔ {A, B}, r2 ↔ {C}.

        let mut killable = router
            .renderers_fully_replaced_by(Some(&[a.id, b.id]))
            .await;
        killable.sort();
        assert_eq!(
            killable,
            vec!["r1".to_string()],
            "only r1's enabled links are within {{A,B}}",
        );

        let mut all = router.renderers_fully_replaced_by(None).await;
        all.sort();
        assert_eq!(
            all,
            vec!["r1".to_string(), "r2".to_string()],
            "target=None means relink_all → every renderer gets fully replaced",
        );
    }

    #[tokio::test]
    async fn shared_resource_renderers_are_isolated_by_wallpaper_id() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        add_stub_renderer(&mgr, &router, "r1").await;
        let display = router.register_display(reg("DP-1", 1920, 1080)).await;
        let spawn_request = {
            let mut inner = router.inner.lock().await;
            let slot = inner.renderer_slots.get_mut("r1").unwrap();
            slot.wallpaper_id = Some("1".into());
            slot.spawn_request
                .extras
                .insert("path".into(), "/base.pkg".into());
            slot.spawn_request.clone()
        };
        let mut assignment = ApplyAssignment {
            wallpaper_id: "1".into(),
            spawn_request,
            targets: assignment_targets(vec![display.id]),
            duplicate_renderers: false,
            wallpaper_display: WallpaperDisplayOverrides::default(),
            preempt_pending_start: true,
        };

        let same = router.apply_assignment(assignment.clone()).await.unwrap();
        assert_eq!(same.renderer_id, "r1");
        assert_eq!(router.renderer_ids_by_wallpaper("1").await, ["r1"]);
        assert!(router.renderer_ids_by_wallpaper("2").await.is_empty());

        assignment.wallpaper_id = "2".into();
        // The new assignment needs a new process; the stub has no spawnable renderer.
        assert!(router.apply_assignment(assignment).await.is_err());
        let preset_ids = router.renderer_ids_by_wallpaper("2").await;
        assert_eq!(preset_ids.len(), 1);
        assert_ne!(preset_ids[0], "r1");
    }

    #[tokio::test(start_paused = true)]
    async fn stop_renderers_unregisters_and_kills() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        add_stub_renderer(&mgr, &router, "r1").await;
        add_stub_renderer(&mgr, &router, "r2").await;
        router.stop_renderers(&["r1".to_string()]).await;
        drain_executor().await;
        assert_eq!(live_renderers(&mgr).await, vec!["r2".to_string()]);
    }

    #[tokio::test(start_paused = true)]
    async fn reap_kills_orphan_after_relink_all() {
        // Single display starts on r1; relink_all → r2 must reap r1
        // immediately because the daemon still has a display.
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        add_stub_renderer(&mgr, &router, "r1").await;
        add_stub_renderer(&mgr, &router, "r2").await;

        let _h = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        // r1 was registered first → first_renderer() picked it for the auto-link.
        router.relink_all_displays_to("r2").await;
        drain_executor().await;

        let live = live_renderers(&mgr).await;
        assert_eq!(
            live,
            vec!["r2".to_string()],
            "r1 must be reaped immediately — display present, so no grace"
        );
    }

    #[tokio::test(start_paused = true)]
    async fn reap_keeps_renderer_still_referenced() {
        // Two displays both on r1. Relink only display A → r2; r1 must
        // survive because display B still uses it.
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        add_stub_renderer(&mgr, &router, "r1").await;
        add_stub_renderer(&mgr, &router, "r2").await;

        let a = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        let _b = router.register_display(reg("DP-1", 1920, 1080)).await;

        router.relink_displays_to(&[a.id], "r2").await;
        drain_executor().await;
        // r1 is alive — display B still links it.
        let live = live_renderers(&mgr).await;
        assert_eq!(live, vec!["r1".to_string(), "r2".to_string()]);

        // Now move display B over too — r1 fully orphaned; reaped
        // immediately (displays present + 2 renderers → no grace).
        router.relink_all_displays_to("r2").await;
        drain_executor().await;
        let live = live_renderers(&mgr).await;
        assert_eq!(live, vec!["r2".to_string()]);
    }

    #[tokio::test(start_paused = true)]
    async fn relink_all_with_zero_displays_replaces_old_renderer() {
        // Apply path semantics with no displays attached: the current
        // renderer is preserved only while it is the lone renderer.
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());

        // First apply: r1 spawn + relink_all (no displays).
        add_stub_renderer(&mgr, &router, "r1").await;
        router.relink_all_displays_to("r1").await;
        assert_eq!(live_renderers(&mgr).await, vec!["r1".to_string()]);

        // Second apply: r2 spawn + relink_all (still no displays).
        add_stub_renderer(&mgr, &router, "r2").await;
        router.relink_all_displays_to("r2").await;
        drain_executor().await;
        assert_eq!(
            live_renderers(&mgr).await,
            vec!["r2".to_string()],
            "r1 must be reaped immediately — 2 renderers means no grace",
        );
        tokio::time::advance(Duration::from_secs(6)).await;
        drain_executor().await;
        assert_eq!(
            live_renderers(&mgr).await,
            vec!["r2".to_string()],
            "r1 must be reaped after the orphan grace window",
        );

        // Third apply: the slot identity lookup reuses r2.
        // and reuse r2; relink_all("r2") is a no-op + mark_orphans keeps r2.
        router.relink_all_displays_to("r2").await;
        drain_executor().await;
        tokio::time::advance(Duration::from_secs(6)).await;
        drain_executor().await;
        assert_eq!(live_renderers(&mgr).await, vec!["r2".to_string()]);
    }

    #[tokio::test(start_paused = true)]
    async fn unregister_last_display_reaps_after_grace() {
        // After all displays unplug, the lone renderer enters the
        // orphan grace window and can survive a quick hot-replug.
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        add_stub_renderer(&mgr, &router, "r1").await;
        let h = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        assert_eq!(live_renderers(&mgr).await, vec!["r1".to_string()]);

        router.unregister_display(h.id).await;
        drain_executor().await;
        // Hot-replug within the window: timer cancelled, r1 lives on.
        tokio::time::advance(Duration::from_secs(4)).await;
        drain_executor().await;
        let h2 = router.register_display(reg("DP-1", 1920, 1080)).await;
        let snap = router.snapshot_displays().await;
        let entry = snap.iter().find(|d| d.id == h2.id).unwrap();
        assert_eq!(entry.links.len(), 1);
        assert_eq!(entry.links[0].renderer_id, "r1");
        tokio::time::advance(Duration::from_secs(2)).await;
        drain_executor().await;
        assert_eq!(live_renderers(&mgr).await, vec!["r1".to_string()]);

        // Now unplug again and let the grace window elapse — r1 dies.
        router.unregister_display(h2.id).await;
        drain_executor().await;
        tokio::time::advance(Duration::from_secs(6)).await;
        drain_executor().await;
        assert!(
            live_renderers(&mgr).await.is_empty(),
            "renderer must be reaped past the orphan grace window",
        );
    }

    #[tokio::test(start_paused = true)]
    async fn mark_preserves_keep_id_with_no_displays() {
        // 0-display: spawn r1 → it has no link, but `keep=Some("r1")`
        // protects it from orphan reaping.
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        add_stub_renderer(&mgr, &router, "r1").await;
        let scheduled = router.mark_orphans(Some("r1")).await;
        assert!(scheduled.is_empty(), "keep id must not be marked");
        drain_executor().await;
        tokio::time::advance(Duration::from_secs(6)).await;
        drain_executor().await;
        assert_eq!(live_renderers(&mgr).await, vec!["r1".to_string()]);

        add_stub_renderer(&mgr, &router, "r2").await;
        let scheduled = router.mark_orphans(Some("r2")).await;
        assert_eq!(scheduled, vec!["r1".to_string()]);
        drain_executor().await;
        tokio::time::advance(Duration::from_secs(6)).await;
        drain_executor().await;
        assert_eq!(live_renderers(&mgr).await, vec!["r2".to_string()]);
    }

    #[tokio::test(start_paused = true)]
    async fn orphan_mark_then_cancel_keeps_renderer() {
        // Mark r1, advance 4s, cancel — r1 must outlive the original
        // 5s deadline.
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        add_stub_renderer(&mgr, &router, "r1").await;

        router.mark_orphan("r1".to_string()).await;
        drain_executor().await;
        tokio::time::advance(Duration::from_secs(4)).await;
        drain_executor().await;
        router.cancel_orphan_timer("r1").await;
        tokio::time::advance(Duration::from_secs(2)).await;
        drain_executor().await;
        assert_eq!(live_renderers(&mgr).await, vec!["r1".to_string()]);
    }

    #[tokio::test(start_paused = true)]
    async fn orphan_mark_fires_after_grace() {
        // Mark r1, advance past 5s — r1 must be reaped.
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        add_stub_renderer(&mgr, &router, "r1").await;

        router.mark_orphan("r1".to_string()).await;
        drain_executor().await;
        tokio::time::advance(Duration::from_secs(6)).await;
        drain_executor().await;
        assert!(live_renderers(&mgr).await.is_empty());
    }

    #[tokio::test(start_paused = true)]
    async fn failed_orphan_is_retained_without_a_timer() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        add_stub_renderer(&mgr, &router, "r1").await;
        let generation = router
            .snapshot_renderer("r1")
            .await
            .unwrap()
            .state
            .generation()
            .unwrap();
        router
            .on_renderer_process_exit(crate::wallframe::renderer_manager::RendererProcessExit {
                renderer_id: "r1".into(),
                process_generation: generation,
                kind: crate::wallframe::renderer_manager::RendererProcessExitKind::Failed,
                code: Some(1),
                signal: None,
                reason: "initial failure".into(),
            })
            .await;

        assert!(router.mark_orphans(None).await.is_empty());
        assert!(!router.inner.lock().await.orphan_timers.contains_key("r1"));
        tokio::time::advance(Duration::from_secs(6)).await;
        drain_executor().await;
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Failed { .. }
        ));
    }

    // -----------------------------------------------------------------
    // Active-sync RouterEvent::Renderer* emission

    async fn recv_event(rx: &mut broadcast::Receiver<RouterEvent>) -> Option<RouterEvent> {
        match tokio::time::timeout(Duration::from_millis(500), rx.recv()).await {
            Ok(Ok(ev)) => Some(ev),
            _ => None,
        }
    }

    #[tokio::test]
    async fn renderer_upsert_on_register() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let mut rx = router.subscribe_events();

        add_stub_renderer(&mgr, &router, "R1").await;

        let evt = recv_event(&mut rx).await.expect("no event");
        match evt {
            RouterEvent::RendererUpsert(snap) => {
                assert_eq!(snap.id, "R1");
                assert_eq!(snap.wp_type, "scene");
                assert_eq!(snap.state.activity(), Some(RendererActivity::Paused));
                assert_eq!(snap.name, "test-stub");
            }
            other => panic!("expected RendererUpsert, got {other:?}"),
        }
    }

    #[tokio::test]
    async fn runtime_tag_change_emits_renderer_upsert() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let handle = RendererHandle::test_stub("R1", "video");
        mgr.register_test_handle(handle.clone()).await;
        router.register_renderer(handle.clone()).await;
        let mut rx = router.subscribe_events();

        handle.test_set_runtime_tags(vec![
            crate::wallframe::renderer_manager::RendererRuntimeTag {
                key: "hwdec".to_string(),
                value: "vulkan".to_string(),
            },
        ]);

        let snapshots = router.snapshot_renderers().await;
        assert_eq!(snapshots.len(), 1);
        assert_eq!(snapshots[0].runtime_tags[0].value, "vulkan");

        router
            .on_renderer_state_changed("R1", RENDERER_STATE_FIELD_RUNTIME_TAGS)
            .await;

        match recv_event(&mut rx).await.expect("no runtime-tag upsert") {
            RouterEvent::RendererUpsert(snapshot) => {
                assert_eq!(snapshot.runtime_tags.len(), 1);
                assert_eq!(snapshot.runtime_tags[0].key, "hwdec");
                assert_eq!(snapshot.runtime_tags[0].value, "vulkan");
            }
            event => panic!("expected RendererUpsert, got {event:?}"),
        }
    }

    #[tokio::test]
    async fn renderer_removed_on_unregister() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let mut rx = router.subscribe_events();

        add_stub_renderer(&mgr, &router, "R1").await;
        let _ = recv_event(&mut rx).await; // consume the RendererUpsert

        router.unregister_renderer("R1").await;
        for _ in 0..3 {
            let evt = recv_event(&mut rx).await.expect("no event");
            if let RouterEvent::RendererRemoved(id) = evt {
                assert_eq!(id, "R1");
                return;
            }
        }
        panic!("expected RendererRemoved");
    }

    #[tokio::test]
    async fn renderer_upsert_on_pause_transition() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());

        add_stub_renderer(&mgr, &router, "R1").await;
        let display = router.register_display(reg("D1", 1920, 1080)).await;

        // Subscribe *after* setup so we only observe the unregister path.
        let mut rx = router.subscribe_events();

        router.unregister_display(display.id).await;

        let mut saw_paused = false;
        for _ in 0..6 {
            let Some(evt) = recv_event(&mut rx).await else {
                break;
            };
            if let RouterEvent::RendererUpsert(snap) = evt {
                if snap.id == "R1" && snap.state.activity() == Some(RendererActivity::Paused) {
                    saw_paused = true;
                    break;
                }
            }
        }
        assert!(
            saw_paused,
            "expected R1 Paused upsert after display unregister"
        );
    }

    // -----------------------------------------------------------------
    // bind_failed + per-peer blacklist + retry

    /// Build a single-fourcc PeerCaps with the given (modifier,plane_count) list.
    /// Mirrors `negotiate::tests::caps_one_fourcc` but in scope here.
    fn build_caps(
        fourcc: u32,
        mods: &[(u64, u32)],
        uuid_byte: u8,
    ) -> crate::wallframe::dma::negotiate::PeerCaps {
        use crate::wallframe::dma::negotiate as N;
        let mod_count = mods.len() as u32;
        let modifiers: Vec<u64> = mods.iter().map(|(m, _)| *m).collect();
        let plane_counts: Vec<u32> = mods.iter().map(|(_, p)| *p).collect();
        let dev_words = [u32::from_le_bytes([uuid_byte; 4]); 4];
        let drv_words = [u32::from_le_bytes([uuid_byte; 4]); 4];
        N::unflatten_caps(
            &[fourcc],
            &[mod_count],
            &modifiers,
            &plane_counts,
            &dev_words,
            &drv_words,
            DrmNode {
                major: 226,
                minor: 128,
            },
            N::SYNC_SYNCOBJ_TIMELINE,
            N::DEFAULT_COLOR,
            N::MEM_HINT_HOST_VISIBLE,
            (1920, 1080),
        )
        .unwrap()
    }

    #[tokio::test(start_paused = true)]
    async fn auto_resolution_router_aggregates_disabled_links_and_debounces_metrics() {
        use crate::wallframe::ipc::uds::recv_control;
        use crate::wallframe::renderer_manager::render_target::Size;
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let mut small_registration = reg("small", 960, 540);
        small_registration.consumer_caps.extent_max = (8192, 8192);
        let small = router.register_display(small_registration).await;
        let mut large_registration = reg("large", 1920, 1080);
        large_registration.consumer_caps.extent_max = (8192, 8192);
        let large = router.register_display(large_registration).await;
        let (renderer, peer) = RendererHandle::test_stub_with_peer("auto", "image");
        renderer.test_auto_resolution(Size {
            width: 3840,
            height: 2160,
        });
        let mut producer = reg("producer", 1, 1).consumer_caps;
        producer.extent_max = (8192, 8192);
        renderer.test_set_format_caps(producer);
        mgr.register_test_handle(renderer.clone()).await;
        let large_link = {
            let mut inner = router.inner.lock().await;
            inner.table.add_renderer(renderer.clone());
            inner.table.add_link(renderer.id.clone(), small.id);
            inner
                .table
                .add_link_with_enabled(renderer.id.clone(), large.id, false)
        };
        peer.set_read_timeout(Some(Duration::from_millis(20)))
            .unwrap();
        let target = || loop {
            match recv_control(&peer).unwrap().0 {
                ControlMsg::ConfigureRenderTarget { config } => break config,
                ControlMsg::NegotiateBuffers { .. } => panic!("Auto entered legacy allocation"),
                _ => {}
            }
        };
        router.reconcile_render_targets().await;
        let initial = target();
        assert_eq!((initial.width, initial.height), (1920, 1080));
        renderer.test_ack_render_target(initial.revision);
        router.inner.lock().await.table.remove_link(large_link);
        router.reconcile_render_targets().await;
        tokio::time::advance(Duration::from_millis(9999)).await;
        router.reconcile_render_targets().await;
        assert!(recv_control(&peer).is_err());
        tokio::time::advance(Duration::from_millis(1)).await;
        router.reconcile_render_targets().await;
        let shrunk = target();
        assert_eq!((shrunk.width, shrunk.height), (960, 540));
        renderer.test_ack_render_target(shrunk.revision);
        router
            .set_display_metrics(
                small.id,
                DisplayMetrics {
                    width: 1280,
                    height: 720,
                    refresh_mhz: 60_000,
                },
            )
            .await;
        tokio::time::advance(Duration::from_secs(9)).await;
        router
            .set_display_metrics(
                small.id,
                DisplayMetrics {
                    width: 1280,
                    height: 720,
                    refresh_mhz: 144_000,
                },
            )
            .await;
        tokio::time::advance(Duration::from_secs(1)).await;
        router.reconcile_render_targets().await;
        let grown = target();
        assert_eq!((grown.width, grown.height), (1280, 720));
        renderer.test_ack_render_target(grown.revision);
        router.inner.lock().await.table.remove_display(small.id);
        router.reconcile_render_targets().await;
        tokio::time::advance(Duration::from_secs(20)).await;
        router
            .on_deadline_reached(deadline::DeadlineReached {
                key: deadline::DeadlineKey::RenderTarget(
                    renderer.id.clone(),
                    renderer.process_generation + 1,
                ),
                token: renderer.process_generation + 1,
            })
            .await;
        assert!(recv_control(&peer).is_err());
    }

    #[tokio::test]
    async fn consumer_import_failure_resolves_binding_and_inserts_blacklist() {
        use crate::wallframe::dma::negotiate as N;
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let nl: u64 = 0x0100_0000_0000_0001;
        let (renderer, _peer) = RendererHandle::test_stub_with_peer("R1", "scene");
        renderer.test_set_format_caps(build_caps(
            N::DRM_FORMAT_ABGR8888,
            &[(N::DRM_FORMAT_MOD_LINEAR, 1), (nl, 1)],
            0xAA,
        ));
        let mut pool = fake_published_pool(1, 1920, 1080);
        pool.fourcc = N::DRM_FORMAT_ABGR8888;
        pool.modifier = nl;
        renderer.test_publish_pool(pool);
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer.clone()).await;

        let mut registration = reg("D1", 1920, 1080);
        registration.consumer_caps = build_caps(
            N::DRM_FORMAT_ABGR8888,
            &[(N::DRM_FORMAT_MOD_LINEAR, 1), (nl, 1)],
            0xAA,
        );
        let mut h = router.register_display(registration).await;
        let initial_tokens = bind_content_tokens(&mut h.rx);
        assert_eq!(initial_tokens.len(), 1);
        let generation = router.inner.lock().await.displays[&h.id]
            .binding
            .as_ref()
            .expect("display binding")
            .wire_generation;

        assert_eq!(
            router
                .on_consumer_import_failed(
                    h.id,
                    generation + 1,
                    ConsumerImportFailureKind::Unsupported,
                )
                .await,
            ConsumerImportFailureOutcome::Stale
        );
        assert_eq!(
            router
                .on_consumer_import_failed(
                    h.id,
                    generation,
                    ConsumerImportFailureKind::BackendFailure,
                )
                .await,
            ConsumerImportFailureOutcome::Terminal
        );
        assert_eq!(
            router
                .on_consumer_import_failed(
                    h.id,
                    generation,
                    ConsumerImportFailureKind::ResourceExhausted,
                )
                .await,
            ConsumerImportFailureOutcome::Terminal
        );
        assert!(router.inner.lock().await.displays[&h.id]
            .consumer_caps
            .blacklist
            .is_empty());

        let outcome = router
            .on_consumer_import_failed(h.id, generation, ConsumerImportFailureKind::Unsupported)
            .await;
        assert_eq!(
            outcome,
            ConsumerImportFailureOutcome::Retry {
                fourcc: N::DRM_FORMAT_ABGR8888,
                modifier: nl,
            }
        );

        {
            let inner = router.inner.lock().await;
            let state = inner.displays.get(&h.id).unwrap();
            let bl = &state.consumer_caps.blacklist;
            assert!(bl.contains(&(N::DRM_FORMAT_ABGR8888, nl)));
            assert_eq!(state.failed_binding_generation, Some(generation));
        }

        let mut fallback_pool = fake_published_pool(2, 1920, 1080);
        fallback_pool.fourcc = N::DRM_FORMAT_ABGR8888;
        fallback_pool.modifier = N::DRM_FORMAT_MOD_LINEAR;
        renderer.test_publish_pool(fallback_pool);
        router.on_renderer_bind("R1").await;
        assert_eq!(bind_content_tokens(&mut h.rx), initial_tokens);
    }

    #[tokio::test]
    async fn renderer_bind_failed_inserts_blacklist() {
        // Same shape as the consumer test, but on the producer side.
        use crate::wallframe::dma::negotiate as N;
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let (h, _peer) = RendererHandle::test_stub_with_peer("R1", "scene");
        let nl: u64 = 0x0100_0000_0000_0001;
        h.test_set_format_caps(build_caps(
            N::DRM_FORMAT_ABGR8888,
            &[(N::DRM_FORMAT_MOD_LINEAR, 1), (nl, 1)],
            0xAA,
        ));
        mgr.register_test_handle(h.clone()).await;
        router.register_renderer(h.clone()).await;

        assert_eq!(h.test_blacklist_len(), 0);
        router
            .on_renderer_bind_failed("R1", N::DRM_FORMAT_ABGR8888, nl)
            .await;
        assert_eq!(h.test_blacklist_len(), 1);
    }

    #[tokio::test]
    async fn picker_falls_back_after_consumer_blacklist() {
        // End-to-end: producer + consumer both advertise LINEAR + a
        // non-LINEAR modifier with a matching device UUID.
        use crate::wallframe::dma::negotiate as N;
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());

        let nl: u64 = 0x0100_0000_0000_0001;
        let (h, _peer) = RendererHandle::test_stub_with_peer("R1", "scene");
        h.test_set_format_caps(build_caps(
            N::DRM_FORMAT_ABGR8888,
            &[(N::DRM_FORMAT_MOD_LINEAR, 1), (nl, 1)],
            0xAA,
        ));
        let mut pool = fake_published_pool(1, 1920, 1080);
        pool.fourcc = N::DRM_FORMAT_ABGR8888;
        pool.modifier = nl;
        h.test_publish_pool(pool);
        mgr.register_test_handle(h.clone()).await;
        router.register_renderer(h.clone()).await;

        let mut registration = reg("D1", 1920, 1080);
        registration.consumer_caps = build_caps(
            N::DRM_FORMAT_ABGR8888,
            &[(N::DRM_FORMAT_MOD_LINEAR, 1), (nl, 1)],
            0xAA,
        );
        let dh = router.register_display(registration).await;

        // Pre-blacklist pick must land on the non-LINEAR (same-device preference).
        {
            let inner = router.inner.lock().await;
            let prod = h.format_caps().expect("producer caps");
            let cons = inner.displays[&dh.id].consumer_caps.clone();
            let s = N::pick(&prod, &cons).expect("pick ok");
            assert_eq!(s.modifier, nl, "pre-blacklist must prefer non-LINEAR");
        }

        // Consumer reports the non-LINEAR is unimportable.
        let generation = router.inner.lock().await.displays[&dh.id]
            .binding
            .as_ref()
            .expect("display binding")
            .wire_generation;
        assert!(matches!(
            router
                .on_consumer_import_failed(
                    dh.id,
                    generation,
                    ConsumerImportFailureKind::Unsupported,
                )
                .await,
            ConsumerImportFailureOutcome::Retry { .. }
        ));

        // Post-blacklist pick must fall back to LINEAR.
        let inner = router.inner.lock().await;
        let prod = h.format_caps().expect("producer caps");
        let cons = inner.displays[&dh.id].consumer_caps.clone();
        let s = N::pick(&prod, &cons).expect("post-blacklist pick ok");
        assert_eq!(
            s.modifier,
            N::DRM_FORMAT_MOD_LINEAR,
            "after consumer blacklist, picker must fall back to LINEAR"
        );
    }

    // -----------------------------------------------------------------
    // project_link layout integration

    fn make_link(rid: &str, did: DisplayId) -> Link {
        Link {
            id: 1,
            renderer_id: rid.to_string(),
            display_id: did,
            enabled: true,
            bound_at: Instant::now(),
            projection: LinkProjection::Independent,
            src_rect: super::super::table::FULL_SRC,
            dst_rect: super::super::table::FULL_DST,
            transform: 0,
            clear_rgba: [0.0, 0.0, 0.0, 1.0],
            z_order: 0,
        }
    }

    fn make_info(name: &str, w: u32, h: u32) -> DisplayInfo {
        DisplayInfo {
            role: DisplayRole::Desktop,
            id: 1,
            name: name.into(),
            instance_id: None,
            metrics: DisplayMetrics {
                width: w,
                height: h,
                refresh_mhz: 60_000,
            },
            bound: true,
        }
    }

    #[test]
    fn project_link_explicit_link_geometry_skips_layout() {
        // A link with explicit (non-sentinel) src/dst rects should
        // bypass display::layout::compute and pass rects through.
        let pool = fake_published_pool(1, 1920, 1080);
        let info = make_info("eDP-1", 1280, 720);
        let mut link = make_link("r1", 1);
        link.src_rect = super::super::table::LinkSrcRect {
            x: 100.0,
            y: 200.0,
            w: 800.0,
            h: 600.0,
        };
        link.dst_rect = super::super::table::LinkDstRect {
            x: 50.0,
            y: 75.0,
            w: 400.0,
            h: 300.0,
        };
        link.clear_rgba = [1.0, 0.0, 0.0, 1.0];
        let layout = ResolvedLayout {
            // Even with PreserveAspectFit, explicit geometry must win.
            fillmode: FillMode::PreserveAspectFit,
            location: Default::default(),
            rotation: Default::default(),
            flip: Default::default(),
        };
        let cfg = project_link(&link, &pool, &info, 1, 7, &layout, None);
        assert_eq!((cfg.display_w, cfg.display_h), (1280.0, 720.0));
        assert_eq!(
            (cfg.source_x, cfg.source_y, cfg.source_w, cfg.source_h),
            (100.0, 200.0, 800.0, 600.0)
        );
        assert_eq!(
            (cfg.dest_x, cfg.dest_y, cfg.dest_w, cfg.dest_h),
            (50.0, 75.0, 400.0, 300.0)
        );
        // Explicit clear color survives.
        assert_eq!(cfg.clear_rgba, [1.0, 0.0, 0.0, 1.0]);
    }

    #[test]
    fn project_link_keeps_canvas_config_valid_when_content_is_offscreen() {
        let pool = fake_published_pool(1, 100, 100);
        let info = make_info("Left", 100, 100);
        let mut link = make_link("r1", 1);
        let canvas_layout = ResolvedLayout {
            fillmode: FillMode::PreserveAspectFit,
            location: Default::default(),
            rotation: Default::default(),
            flip: Default::default(),
        };
        link.projection = LinkProjection::Canvas {
            canvas_id: "canvas".into(),
            extent: CanvasRect {
                x: 0,
                y: 0,
                width: 300,
                height: 100,
            },
            member: CanvasRect {
                x: 0,
                y: 0,
                width: 100,
                height: 100,
            },
            layout: canvas_layout,
        };
        let cfg = project_link(&link, &pool, &info, 2, 1, &canvas_layout, None);

        assert!(cfg.source_w > 0.0);
        assert!(cfg.source_h > 0.0);
        assert!(cfg.dest_w > 0.0);
        assert!(cfg.dest_h > 0.0);
        assert!(cfg.dest_x >= cfg.display_w);
    }

    // -----------------------------------------------------------------
    // Display metrics resync

    use crate::wallframe::renderer_manager::{FrameSnapshot, PublishedPool};

    fn fake_published_pool(generation: u64, w: u32, h: u32) -> PublishedPool {
        PublishedPool {
            generation,
            flags: 0,
            count: 0,
            fourcc: 0x34325258, // XR24
            width: w,
            height: h,
            modifier: 0,
            planes_per_buffer: 1,
            stride: vec![],
            plane_offset: vec![],
            size: vec![],
            fds: vec![],
        }
    }

    /// Drain everything currently sitting on the rx and return only the
    /// last `SetCompositionConfig` payload, matching what the consumer would use.
    fn last_composition_config(
        rx: &mut mpsc::UnboundedReceiver<DisplayOutEvent>,
    ) -> Option<CompositionConfig> {
        let mut out = None;
        while let Ok(ev) = rx.try_recv() {
            match ev {
                DisplayOutEvent::Bind { initial_config, .. }
                | DisplayOutEvent::SetCompositionConfig(initial_config) => {
                    out = Some(initial_config);
                }
                _ => {}
            }
        }
        out
    }

    fn drain_display_events(
        rx: &mut mpsc::UnboundedReceiver<DisplayOutEvent>,
    ) -> Vec<DisplayOutEvent> {
        let mut out = Vec::new();
        while let Ok(ev) = rx.try_recv() {
            out.push(ev);
        }
        out
    }

    async fn publish_initial_test_frame(
        router: &Arc<Router>,
        renderer: &Arc<RendererHandle>,
        display: &mut DisplayHandle,
    ) {
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        router.on_renderer_bind(&renderer.id).await;
        router.on_renderer_frame(&renderer.id, 1, 0, 1, 1).await;
        let events = drain_display_events(&mut display.rx);
        assert!(events
            .iter()
            .any(|event| matches!(event, DisplayOutEvent::Bind { .. })));
        assert!(events
            .iter()
            .any(|event| matches!(event, DisplayOutEvent::Frame { seq: 1, .. })));
    }

    #[tokio::test]
    async fn lock_screen_consumes_shared_renderer_while_desktop_is_globally_paused() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(settings_with_pause_effect(blur_pause_effect(30)).await);
        let (renderer, mut records) = RendererHandle::test_stub_with_frame_records("r1", "video");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let mut desktop = router
            .register_display(reg_iid("Screen", "kde-screen"))
            .await;
        router.on_renderer_frame("r1", 1, 0, 1, 1).await;
        let old = drain_display_events(&mut desktop.rx);
        let permit = old
            .iter()
            .find_map(|e| match e {
                DisplayOutEvent::Frame { consumption, .. } => Some(consumption.clone()),
                _ => None,
            })
            .unwrap();
        drop(old);
        router.set_manual_pause(true).await;
        assert!(!permit.is_current());
        assert!(router.is_paused("r1").await);
        let mut registration = reg_iid("Screen", "kde-lock-screen");
        registration.role = DisplayRole::LockScreen;
        registration.pause_effect_caps = PAUSE_EFFECT_CAP_BLUR;
        let mut lock = router.register_display(registration).await;
        assert!(!lock.presentation.state.pause_effect.active);
        assert!(!router.is_paused("r1").await);
        assert!(
            router
                .snapshot_display(desktop.id)
                .await
                .unwrap()
                .effective_paused
        );
        let snapshot = router.snapshot_display(lock.id).await.unwrap();
        assert!(!snapshot.effective_paused);
        assert_eq!(snapshot.role, DisplayRole::LockScreen);
        assert_eq!(snapshot.settings_key, "kde-lock-screen");
        drain_display_events(&mut desktop.rx);
        drain_display_events(&mut lock.rx);
        while records.try_recv().is_ok() {}
        router.on_renderer_frame("r1", 1, 0, 2, 2).await;
        assert!(!drain_display_events(&mut desktop.rx)
            .iter()
            .any(|e| matches!(e, DisplayOutEvent::Frame { .. })));
        assert!(drain_display_events(&mut lock.rx)
            .iter()
            .any(|e| matches!(e, DisplayOutEvent::Frame { seq: 2, .. })));
        match records.try_recv().unwrap() {
            crate::wallframe::sync::FrameRecord::Register { consumers, .. } => {
                assert_eq!(consumers.len(), 1);
                assert_eq!(consumers[0].display_id, lock.id);
            }
            _ => panic!("expected lock screen consumer"),
        }
        router.set_renderer_paused("r1", true).await;
        assert!(
            router
                .snapshot_display(lock.id)
                .await
                .unwrap()
                .effective_paused
        );
        router.set_renderer_paused("r1", false).await;
        assert!(
            !router
                .snapshot_display(lock.id)
                .await
                .unwrap()
                .effective_paused
        );
        router.set_display_paused(lock.id, true).await.unwrap();
        assert!(router.is_paused("r1").await);
        router.set_display_paused(lock.id, false).await.unwrap();
        assert!(!router.is_paused("r1").await);
        router.unregister_display(lock.id).await;
        assert!(router.is_paused("r1").await);
        assert!(router.inner.lock().await.manual_paused);
        assert!(!router.toggle_manual_pause().await);
        assert!(!router.is_paused("r1").await);
    }

    #[tokio::test]
    async fn lock_screen_auto_pause_keeps_session_inactive_and_ignores_desktop_windows() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let mut policy = auto_replay(&[
            (AutoCondition::SessionLocked, AutoAction::Pause),
            (AutoCondition::SessionInactive, AutoAction::Pause),
            (AutoCondition::Fullscreen, AutoAction::Pause),
        ]);
        policy.fullscreen_scope = crate::settings::AutoScope::AllDisplays;
        router.attach_settings(settings_with_auto_replay(policy).await);
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let desktop = router.register_display(reg("Desktop", 1920, 1080)).await;
        router.update_session_state(Some(true), None).await;
        let mut registration = reg("Lock", 1920, 1080);
        registration.role = DisplayRole::LockScreen;
        registration.window_state_flags = ar::FLAG_FULLSCREEN;
        let lock = router.register_display(registration).await;
        assert!(
            !router
                .snapshot_display(lock.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert_eq!(
            router.inner.lock().await.displays[&lock.id]
                .auto_replay
                .last_flags,
            0
        );
        router
            .update_display_window_state(desktop.id, ar::FLAG_FULLSCREEN)
            .await;
        assert!(
            router
                .snapshot_display(desktop.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert!(
            !router
                .snapshot_display(lock.id)
                .await
                .unwrap()
                .effective_paused
        );
        router.update_session_state(None, Some(true)).await;
        assert!(
            router
                .snapshot_display(lock.id)
                .await
                .unwrap()
                .effective_paused
        );
        router.update_session_state(None, Some(false)).await;
        assert!(
            !router
                .snapshot_display(lock.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert!(
            router
                .snapshot_display(desktop.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert!(!router.is_paused("r1").await);
    }

    #[tokio::test]
    async fn display_pause_excludes_only_its_consumer_and_invalidates_queued_frames() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let (renderer, mut records) = RendererHandle::test_stub_with_frame_records("r1", "video");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let mut a = router.register_display(reg("A", 1920, 1080)).await;
        let mut b = router.register_display(reg("B", 1920, 1080)).await;
        drain_display_events(&mut a.rx);
        drain_display_events(&mut b.rx);
        router.on_renderer_frame("r1", 1, 0, 1, 1).await;
        let old = drain_display_events(&mut a.rx);
        let permit = old
            .iter()
            .find_map(|e| match e {
                DisplayOutEvent::Frame { consumption, .. } => Some(consumption.clone()),
                _ => None,
            })
            .unwrap();
        assert!(permit.is_current());
        drain_display_events(&mut b.rx);
        while records.try_recv().is_ok() {}
        let paused = router.set_display_paused(a.id, true).await.unwrap();
        assert!(paused.manual_paused && paused.effective_paused);
        assert!(paused.links.iter().any(|link| link.active));
        assert!(!permit.is_current());
        assert!(!router.is_paused("r1").await);
        assert!(drain_display_events(&mut a.rx).is_empty());
        router.on_renderer_frame("r1", 1, 0, 2, 2).await;
        assert!(a.rx.try_recv().is_err());
        assert!(drain_display_events(&mut b.rx)
            .iter()
            .any(|e| matches!(e, DisplayOutEvent::Frame { seq: 2, .. })));
        match records.try_recv().unwrap() {
            crate::wallframe::sync::FrameRecord::Register { consumers, .. } => {
                assert_eq!(consumers.len(), 1);
                assert_eq!(consumers[0].display_id, b.id);
            }
            _ => panic!("expected registration"),
        }
        router.set_display_paused(b.id, true).await.unwrap();
        assert!(router.is_paused("r1").await);
        while records.try_recv().is_ok() {}
        router.on_renderer_frame("r1", 1, 0, 3, 3).await;
        match records.try_recv().unwrap() {
            crate::wallframe::sync::FrameRecord::Register { consumers, .. } => {
                assert!(consumers.is_empty())
            }
            _ => panic!("expected zero-consumer registration"),
        }
        router.set_display_paused(a.id, false).await.unwrap();
        assert!(!router.is_paused("r1").await);
        assert!(!permit.is_current());
        assert!(router.snapshot_display(b.id).await.unwrap().manual_paused);
        assert!(router.set_display_paused(u64::MAX, true).await.is_err());
    }

    #[tokio::test]
    async fn display_pause_combines_manual_auto_and_global_sources() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(
            settings_with_auto_replay(auto_replay(&[(
                AutoCondition::Fullscreen,
                AutoAction::Pause,
            )]))
            .await,
        );
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let a = router.register_display(reg("A", 1920, 1080)).await;
        let b = router.register_display(reg("B", 1920, 1080)).await;
        router
            .update_display_window_state(a.id, ar::FLAG_FULLSCREEN)
            .await;
        assert!(
            router
                .snapshot_display(a.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert!(
            !router
                .snapshot_display(b.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert!(!router.is_paused("r1").await);
        router.set_display_paused(a.id, true).await.unwrap();
        router.update_display_window_state(a.id, 0).await;
        assert!(
            router
                .snapshot_display(a.id)
                .await
                .unwrap()
                .effective_paused
        );
        router.set_manual_pause(true).await;
        let snap = router.set_display_paused(a.id, false).await.unwrap();
        assert!(!snap.manual_paused && snap.effective_paused);
        router.set_manual_pause(false).await;
        assert!(
            !router
                .snapshot_display(a.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert!(
            !router
                .snapshot_display(b.id)
                .await
                .unwrap()
                .effective_paused
        );
        router.set_renderer_paused("r1", true).await;
        assert!(
            router
                .snapshot_display(a.id)
                .await
                .unwrap()
                .effective_paused
        );
    }

    #[tokio::test]
    async fn image_cached_bind_replay_does_not_duplicate_the_queued_frame_event() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let (renderer, mut records) = RendererHandle::test_stub_with_frame_records("r1", "image");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer.clone()).await;
        let mut display = router.register_display(reg("A", 1920, 1080)).await;
        drain_display_events(&mut display.rx);
        renderer.test_publish_pool(fake_published_pool(2, 1281, 854));
        renderer.test_set_latest_frame(FrameSnapshot {
            buffer_generation: 2,
            buffer_index: 0,
            seq: 1,
            release_point: 1,
        });
        router.on_renderer_bind("r1").await;
        let events = drain_display_events(&mut display.rx);
        assert_eq!(
            events
                .iter()
                .filter(|event| matches!(event, DisplayOutEvent::Frame { seq: 1, .. }))
                .count(),
            1
        );
        router.on_renderer_frame("r1", 2, 0, 1, 1).await;
        assert!(!drain_display_events(&mut display.rx)
            .iter()
            .any(|event| matches!(event, DisplayOutEvent::Frame { .. })));
        match records.try_recv().unwrap() {
            crate::wallframe::sync::FrameRecord::Register { consumers, .. } => {
                assert!(consumers.is_empty())
            }
            _ => panic!("expected release registration"),
        }
        router.on_renderer_bind("r1").await;
        assert!(!drain_display_events(&mut display.rx)
            .iter()
            .any(|event| matches!(
                event,
                DisplayOutEvent::Bind { .. } | DisplayOutEvent::Frame { .. }
            )));
        router.on_renderer_frame("r1", 2, 0, 2, 2).await;
        assert_eq!(
            drain_display_events(&mut display.rx)
                .iter()
                .filter(|event| matches!(
                    event,
                    DisplayOutEvent::Frame {
                        seq: 2,
                        member: Some(_),
                        ..
                    }
                ))
                .count(),
            1
        );
    }

    #[tokio::test]
    async fn paused_display_replays_image_pool_replacement_once() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "image");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer.clone()).await;
        let mut display = router.register_display(reg("A", 1920, 1080)).await;
        router.set_display_paused(display.id, true).await.unwrap();
        drain_display_events(&mut display.rx);
        renderer.test_publish_pool(fake_published_pool(2, 1920, 1080));
        renderer.test_set_latest_frame(FrameSnapshot {
            buffer_generation: 2,
            buffer_index: 0,
            seq: 42,
            release_point: 7,
        });
        router.on_renderer_bind("r1").await;
        let events = drain_display_events(&mut display.rx);
        assert!(events
            .iter()
            .any(|e| matches!(e, DisplayOutEvent::Bind { .. })));
        assert!(events
            .iter()
            .any(|e| matches!(e, DisplayOutEvent::Frame { seq: 42, .. })));
        router.on_renderer_frame("r1", 2, 0, 43, 8).await;
        assert!(!drain_display_events(&mut display.rx)
            .iter()
            .any(|e| matches!(e, DisplayOutEvent::Frame { .. })));
        assert!(
            router
                .snapshot_display(display.id)
                .await
                .unwrap()
                .manual_paused
        );
    }

    #[tokio::test]
    async fn paused_display_accepts_new_binding_first_frame_then_gates_updates() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let (r1, _r1_records) = RendererHandle::test_stub_with_frame_records("r1", "scene");
        r1.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(r1.clone()).await;
        router.register_renderer(r1).await;
        let mut display = router.register_display(reg("A", 1920, 1080)).await;
        router.on_renderer_frame("r1", 1, 0, 1, 1).await;
        drain_display_events(&mut display.rx);
        router.set_display_paused(display.id, true).await.unwrap();

        let (r2, _r2_records) = RendererHandle::test_stub_with_frame_records("r2", "scene");
        r2.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(r2.clone()).await;
        router.register_renderer(r2).await;
        router.relink_displays_to(&[display.id], "r2").await;
        let events = drain_display_events(&mut display.rx);
        assert!(events.iter().any(
            |event| matches!(event, DisplayOutEvent::Bind { renderer, .. } if renderer.id == "r2")
        ));
        assert!(!events
            .iter()
            .any(|event| matches!(event, DisplayOutEvent::Frame { .. })));
        assert!(!router.is_paused("r2").await);

        router.on_renderer_frame("r2", 1, 0, 42, 7).await;
        let events = drain_display_events(&mut display.rx);
        assert!(events.iter().any(|event| matches!(
            event,
            DisplayOutEvent::Frame {
                renderer,
                seq: 42,
                ..
            } if renderer.id == "r2"
        )));
        assert!(router.is_paused("r2").await);

        router.on_renderer_frame("r2", 1, 0, 43, 8).await;
        assert!(!drain_display_events(&mut display.rx)
            .iter()
            .any(|event| matches!(event, DisplayOutEvent::Frame { .. })));
    }

    #[tokio::test]
    async fn display_pause_resume_requests_one_frame_and_is_idempotent() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let (renderer, peer) = RendererHandle::test_stub_with_peer("r1", "image");
        peer.set_read_timeout(Some(Duration::from_millis(100)))
            .unwrap();
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let a = router.register_display(reg("A", 1920, 1080)).await;
        let _b = router.register_display(reg("B", 1920, 1080)).await;
        drain_renderer_controls(&peer);
        router.set_display_paused(a.id, true).await.unwrap();
        router.set_display_paused(a.id, false).await.unwrap();
        let (message, _) = crate::wallframe::ipc::uds::recv_control(&peer).unwrap();
        assert!(matches!(message, ControlMsg::RequestFrame));
        router.set_display_paused(a.id, false).await.unwrap();
        assert!(crate::wallframe::ipc::uds::recv_control(&peer).is_err());
    }

    #[tokio::test]
    async fn queued_bind_keeps_the_exact_published_pool() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "image");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer.clone()).await;

        let mut display = router.register_display(reg("HDMI-A-1", 1280, 720)).await;
        let old_pool = renderer.published_pool().unwrap();
        let old_pool_weak = Arc::downgrade(&old_pool);
        drop(old_pool);
        renderer.test_publish_pool(fake_published_pool(2, 3840, 2160));
        router.on_renderer_bind("r1").await;

        assert!(old_pool_weak.upgrade().is_some());

        let events = drain_display_events(&mut display.rx);
        {
            let (bound_pool, config, wire_generation) = events
                .iter()
                .find_map(|event| match event {
                    DisplayOutEvent::Bind {
                        pool,
                        buffer_generation,
                        initial_config,
                        ..
                    } => Some((pool, initial_config, buffer_generation)),
                    _ => None,
                })
                .expect("initial Bind");

            assert_eq!(bound_pool.generation, 1);
            assert_eq!((bound_pool.width, bound_pool.height), (1920, 1080));
            assert_eq!((config.source_w, config.source_h), (1920.0, 1080.0));
            assert_eq!(config.buffer_generation, *wire_generation);
        }
        assert_eq!(renderer.published_pool().unwrap().generation, 2);
        drop(events);
        assert!(old_pool_weak.upgrade().is_none());
    }

    #[tokio::test]
    async fn frame_keeps_the_generation_from_receive_time() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let (renderer, mut frame_records) =
            RendererHandle::test_stub_with_frame_records("r1", "video");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer.clone()).await;

        let mut display = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        let initial_events = drain_display_events(&mut display.rx);
        let wire_generation = initial_events
            .iter()
            .find_map(|event| match event {
                DisplayOutEvent::Bind {
                    buffer_generation, ..
                } => Some(*buffer_generation),
                _ => None,
            })
            .expect("initial Bind");

        renderer.test_publish_pool(fake_published_pool(2, 3840, 2160));
        router.on_renderer_frame("r1", 1, 0, 42, 7).await;

        let events = drain_display_events(&mut display.rx);
        assert!(events.iter().any(|event| matches!(
            event,
            DisplayOutEvent::Frame {
                buffer_generation,
                seq: 42,
                ..
            } if *buffer_generation == wire_generation
        )));
        match frame_records.try_recv().expect("frame registration") {
            crate::wallframe::sync::FrameRecord::Register {
                identity,
                consumers,
            } => {
                assert_eq!(identity.buffer_generation, 1);
                assert_eq!(consumers.len(), 1);
            }
            _ => panic!("unexpected frame record"),
        }
    }

    #[test]
    fn consumption_permit_is_invalidated_without_waiting_for_endpoint() {
        let epoch = Arc::new(AtomicU64::new(4));
        let permit = DisplayConsumptionPermit {
            current: Arc::clone(&epoch),
            epoch: 4,
        };

        assert!(permit.is_current());
        epoch.fetch_add(1, Ordering::AcqRel);
        assert!(!permit.is_current());
    }

    fn drain_renderer_controls(peer: &std::os::unix::net::UnixStream) {
        peer.set_read_timeout(Some(Duration::from_millis(10)))
            .unwrap();
        loop {
            match crate::wallframe::ipc::uds::recv_control(peer) {
                Ok(_) => {}
                Err(crate::wallframe::ipc::uds::CodecError::Io(e))
                    if matches!(
                        e.kind(),
                        std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut
                    ) =>
                {
                    break;
                }
                Err(crate::wallframe::ipc::uds::CodecError::Nix(nix::errno::Errno::EAGAIN)) => {
                    break
                }
                Err(e) => panic!("drain renderer control failed: {e}"),
            }
        }
        peer.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
    }

    #[tokio::test]
    async fn relink_with_reused_renderer_generation_maps_replayed_frame() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());

        let r1 = RendererHandle::test_stub("r1", "image");
        r1.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(r1.clone()).await;
        router.register_renderer(r1.clone()).await;

        let r2 = RendererHandle::test_stub("r2", "image");
        r2.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(r2.clone()).await;
        router.register_renderer(r2.clone()).await;

        let mut a = router.register_display(reg("A", 1920, 1080)).await;
        let mut b = router.register_display(reg("B", 1920, 1080)).await;
        let _ = drain_display_events(&mut a.rx);
        let _ = drain_display_events(&mut b.rx);

        router.relink_displays_to(&[b.id], "r2").await;
        let _ = drain_display_events(&mut b.rx);

        r1.test_set_latest_frame(FrameSnapshot {
            buffer_generation: 1,
            buffer_index: 0,
            seq: 42,
            release_point: 7,
        });

        router.relink_displays_to(&[b.id], "r1").await;
        let events = drain_display_events(&mut b.rx);
        let mut unbind_generation = None;
        let mut bind_generation = None;
        let mut saw_frame = false;
        for ev in events {
            match ev {
                DisplayOutEvent::Unbind { buffer_generation } => {
                    unbind_generation = Some(buffer_generation);
                }
                DisplayOutEvent::Bind {
                    renderer,
                    buffer_generation,
                    ..
                } => {
                    assert_eq!(renderer.id, "r1");
                    assert!(buffer_generation > 1);
                    bind_generation = Some(buffer_generation);
                }
                DisplayOutEvent::Frame {
                    renderer,
                    buffer_generation,
                    buffer_index,
                    seq,
                    consumption: _,
                    member: _,
                } => {
                    assert_eq!(renderer.id, "r1");
                    assert_eq!(Some(buffer_generation), bind_generation);
                    assert_eq!(buffer_index, 0);
                    assert_eq!(seq, 42);
                    saw_frame = true;
                }
                _ => {}
            }
        }
        let unbind_generation = unbind_generation.expect("relink did not emit unbind");
        let bind_generation = bind_generation.expect("relink did not emit a new bind");
        assert!(unbind_generation < bind_generation);
        assert!(saw_frame, "relinked display did not receive current frame");
    }

    #[tokio::test]
    async fn update_display_metrics_resyncs_composition_config() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());

        // Renderer with a bind snapshot so resync_display_composition can
        // read a generation and texture size.
        let r = RendererHandle::test_stub("r1", "scene"); // 1920x1080
        r.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r.clone()).await;

        // Register display 1920x1080 — auto-link + initial Bind/SetCompositionConfig.
        let mut h = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        let initial = last_composition_config(&mut h.rx).expect("initial composition config");
        assert_eq!((initial.display_w, initial.display_h), (1920.0, 1080.0));
        assert_eq!((initial.dest_w, initial.dest_h), (1920.0, 1080.0));

        // Resize to 1280x720 — Stretched + Center default → identity at new dims.
        router
            .set_display_metrics(
                h.id,
                DisplayMetrics {
                    width: 1280,
                    height: 720,
                    refresh_mhz: 75_000,
                },
            )
            .await;
        let resized = last_composition_config(&mut h.rx).expect("composition config after resize");
        assert_eq!((resized.display_w, resized.display_h), (1280.0, 720.0));
        assert_eq!((resized.dest_x, resized.dest_y), (0.0, 0.0));
        assert_eq!((resized.dest_w, resized.dest_h), (1280.0, 720.0));
        assert!(resized.generation > initial.generation);
        assert_eq!(resized.buffer_generation, initial.buffer_generation);
        assert_eq!(
            router.snapshot_display(h.id).await.unwrap().refresh_mhz,
            75_000
        );
    }

    #[tokio::test]
    async fn composition_resync_requests_one_frame_per_renderer() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let (renderer, peer) = RendererHandle::test_stub_with_peer("r1", "scene");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;

        let mut first = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        let mut second = router.register_display(reg("DP-1", 1920, 1080)).await;
        let _ = last_composition_config(&mut first.rx);
        let _ = last_composition_config(&mut second.rx);
        drain_renderer_controls(&peer);

        router.resync_all_compositions().await;

        assert!(last_composition_config(&mut first.rx).is_some());
        assert!(last_composition_config(&mut second.rx).is_some());
        let (message, fds) =
            crate::wallframe::ipc::uds::recv_control(&peer).expect("request_frame");
        assert_eq!(message, ControlMsg::RequestFrame);
        assert!(fds.is_empty());

        peer.set_read_timeout(Some(Duration::from_millis(10)))
            .unwrap();
        let extra = crate::wallframe::ipc::uds::recv_control(&peer);
        assert!(
            matches!(
                &extra,
                Err(crate::wallframe::ipc::uds::CodecError::Io(error))
                    if matches!(
                        error.kind(),
                        std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut
                    )
            ) || matches!(
                &extra,
                Err(crate::wallframe::ipc::uds::CodecError::Nix(
                    nix::errno::Errno::EAGAIN
                ))
            ),
            "unexpected control after deduplicated request: {extra:?}"
        );
    }

    #[tokio::test]
    async fn update_display_metrics_same_values_no_resync() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let r = RendererHandle::test_stub("r1", "scene");
        r.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r.clone()).await;

        let mut h = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        // Drain initial events.
        let _ = last_composition_config(&mut h.rx);

        router
            .set_display_metrics(
                h.id,
                DisplayMetrics {
                    width: 1920,
                    height: 1080,
                    refresh_mhz: 60_000,
                },
            )
            .await;
        // No new SetCompositionConfig should land on the rx.
        assert!(last_composition_config(&mut h.rx).is_none());
    }

    // -----------------------------------------------------------------
    // auto replay - daemon-side decision driven by display state

    use super::auto_replay as ar;
    use crate::settings::{
        AutoAction, AutoCondition, AutoReplayPolicy, BlurEffectConfig as StoredBlurEffectConfig,
        PauseEffectConfig as StoredPauseEffectConfig, PauseEffectKind, SettingsStore,
    };

    async fn settings_with_auto_replay(policy: AutoReplayPolicy) -> Arc<SettingsStore> {
        let tmp = tempfile::tempdir().unwrap();
        let store = SettingsStore::load_or_default(tmp.path().join("settings.toml")).await;
        store.update(|s| {
            s.global.auto_replay = Some(policy);
        });
        std::mem::forget(tmp);
        store
    }

    async fn settings_with_pause_effect(config: StoredPauseEffectConfig) -> Arc<SettingsStore> {
        let tmp = tempfile::tempdir().unwrap();
        let store = SettingsStore::load_or_default(tmp.path().join("settings.toml")).await;
        store.update(|s| s.global.pause_effect = config);
        std::mem::forget(tmp);
        store
    }

    fn blur_pause_effect(radius: u32) -> StoredPauseEffectConfig {
        StoredPauseEffectConfig {
            kind: PauseEffectKind::Blur,
            blur: StoredBlurEffectConfig { radius },
        }
    }

    fn last_presentation_state(
        rx: &mut mpsc::UnboundedReceiver<DisplayOutEvent>,
    ) -> Option<PresentationState> {
        drain_display_events(rx)
            .into_iter()
            .filter_map(|event| match event {
                DisplayOutEvent::SetPresentationState(config) => Some(config),
                _ => None,
            })
            .last()
    }

    fn last_presentation_config(
        rx: &mut mpsc::UnboundedReceiver<DisplayOutEvent>,
    ) -> Option<PresentationSnapshot> {
        drain_display_events(rx)
            .into_iter()
            .filter_map(|event| match event {
                DisplayOutEvent::SetPresentationSnapshot(config) => Some(config),
                _ => None,
            })
            .last()
    }

    #[tokio::test]
    async fn pause_effect_uses_initial_snapshot_and_split_updates() {
        let store = settings_with_pause_effect(blur_pause_effect(42)).await;
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(store.clone());
        let renderer = RendererHandle::test_stub("r1", "image");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let mut registration = reg("HDMI-A-1", 1920, 1080);
        registration.pause_effect_caps = PAUSE_EFFECT_CAP_BLUR;
        let mut display = router.register_display(registration).await;

        assert_eq!(
            display.presentation,
            PresentationSnapshot {
                config: PresentationConfig {
                    generation: 1,
                    pause_effect: PauseEffectConfig {
                        kind: PauseEffectKind::Blur,
                        blur: BlurEffectConfig { radius: 42 },
                    },
                    transition: TransitionConfig::default(),
                },
                state: PresentationState {
                    generation: 1,
                    config_generation: 1,
                    pause_effect: PauseEffectState { active: false },
                },
            }
        );
        drain_display_events(&mut display.rx);

        router.set_manual_pause(true).await;
        let dynamic = last_presentation_state(&mut display.rx)
            .expect("manual pause should update presentation activity");
        assert_eq!(dynamic.generation, 2);
        assert_eq!(dynamic.config_generation, 1);
        assert!(dynamic.pause_effect.active);

        store.update(|s| s.global.pause_effect.blur.radius = 55);
        router.resync_presentation_configs().await;
        let snapshot = last_presentation_config(&mut display.rx)
            .expect("radius update should send an atomic presentation snapshot");
        assert_eq!(snapshot.config.generation, 2);
        assert_eq!(snapshot.config.pause_effect.blur.radius, 55);
        assert_eq!(snapshot.state.generation, 3);
        assert_eq!(snapshot.state.config_generation, 2);
        assert!(snapshot.state.pause_effect.active);

        router.resync_presentation_configs().await;
        assert!(display.rx.try_recv().is_err());

        store.update(|s| s.global.pause_effect.kind = PauseEffectKind::None);
        router.resync_presentation_configs().await;
        let snapshot = last_presentation_config(&mut display.rx)
            .expect("disabling the effect should send an atomic presentation snapshot");
        assert_eq!(snapshot.config.pause_effect.kind, PauseEffectKind::None);
        assert!(!snapshot.state.pause_effect.active);
    }

    async fn settings_with_transition(kind: TransitionKind) -> Arc<SettingsStore> {
        let tmp = tempfile::tempdir().unwrap();
        let store = SettingsStore::load_or_default(tmp.path().join("settings.toml")).await;
        store.update(|s| s.global.transition.kind = kind);
        std::mem::forget(tmp);
        store
    }

    fn bind_content_metadata(
        rx: &mut mpsc::UnboundedReceiver<DisplayOutEvent>,
    ) -> Vec<(ContentToken, u64)> {
        drain_display_events(rx)
            .into_iter()
            .filter_map(|event| match event {
                DisplayOutEvent::Bind {
                    content_token,
                    presentation_config_generation,
                    ..
                } => Some((content_token, presentation_config_generation)),
                _ => None,
            })
            .collect()
    }

    fn bind_content_tokens(rx: &mut mpsc::UnboundedReceiver<DisplayOutEvent>) -> Vec<ContentToken> {
        bind_content_metadata(rx)
            .into_iter()
            .map(|(token, _)| token)
            .collect()
    }

    #[tokio::test]
    async fn independent_presentation_capabilities_resolve_separately() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr);
        let settings = settings_with_pause_effect(blur_pause_effect(30)).await;
        settings.update(|s| s.global.transition.kind = TransitionKind::Fade);
        router.attach_settings(settings);

        let mut pause_only = reg("pause-only", 1920, 1080);
        pause_only.pause_effect_caps = PAUSE_EFFECT_CAP_BLUR;
        let pause_only = router.register_display(pause_only).await;
        assert_eq!(
            pause_only.presentation.config.pause_effect.kind,
            PauseEffectKind::Blur
        );
        assert_eq!(
            pause_only.presentation.config.transition.kind,
            TransitionKind::None
        );

        let mut transition_only = reg("transition-only", 1920, 1080);
        transition_only.transition_caps = TRANSITION_CAP_FADE;
        let transition_only = router.register_display(transition_only).await;
        assert_eq!(
            transition_only.presentation.config.pause_effect.kind,
            PauseEffectKind::None
        );
        assert_eq!(
            transition_only.presentation.config.transition.kind,
            TransitionKind::Fade
        );
    }

    #[tokio::test]
    async fn transition_kind_falls_back_to_consumer_capabilities() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr);
        router.attach_settings(settings_with_transition(TransitionKind::Wipe).await);

        assert_eq!(
            router.resolved_transition(TRANSITION_CAP_WIPE).kind,
            TransitionKind::Wipe
        );
        assert_eq!(
            router.resolved_transition(TRANSITION_CAP_FADE).kind,
            TransitionKind::Fade
        );
        assert_eq!(router.resolved_transition(0).kind, TransitionKind::None);
    }

    #[tokio::test]
    async fn bind_content_tokens_follow_logical_content() {
        let store = settings_with_transition(TransitionKind::Fade).await;
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(store.clone());

        let r1 = RendererHandle::test_stub("r1", "image");
        r1.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(r1.clone()).await;
        router.register_renderer(r1.clone()).await;
        let r2 = RendererHandle::test_stub("r2", "image");
        r2.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(r2.clone()).await;
        router.register_renderer(r2.clone()).await;

        let mut registration = reg("HDMI-A-1", 1920, 1080);
        registration.transition_caps = TRANSITION_CAP_FADE;
        let mut display = router.register_display(registration).await;
        assert_eq!(
            display.presentation.config.transition.kind,
            TransitionKind::Fade
        );
        let initial = bind_content_metadata(&mut display.rx);
        assert_eq!(initial.len(), 1);
        assert_eq!(
            initial[0].1, display.presentation.config.generation,
            "Bind must reference the config snapshot published at registration"
        );
        let r1_token = initial[0].0;
        // Registration links every display to r1. Anchor r2 on its own
        // display so relinking the display under test never orphans it.
        let _anchor_r1 = router.register_display(reg("DP-1", 1920, 1080)).await;
        let anchor_r2 = router.register_display(reg("DP-2", 1920, 1080)).await;
        router.relink_displays_to(&[anchor_r2.id], "r2").await;
        let _ = drain_display_events(&mut display.rx);

        r1.test_publish_pool(fake_published_pool(2, 3840, 2160));
        router.on_renderer_bind("r1").await;
        assert_eq!(bind_content_tokens(&mut display.rx), vec![r1_token]);

        router.relink_displays_to(&[display.id], "r2").await;
        let r2_tokens = bind_content_tokens(&mut display.rx);
        assert_eq!(r2_tokens.len(), 1);
        assert_ne!(r2_tokens[0], r1_token);

        router.relink_displays_to(&[display.id], "r1").await;
        assert_eq!(bind_content_tokens(&mut display.rx), vec![r1_token]);

        store.update(|s| s.global.transition.kind = TransitionKind::None);
        router.resync_presentation_configs().await;
        router.relink_displays_to(&[display.id], "r2").await;
        assert_eq!(bind_content_tokens(&mut display.rx), r2_tokens);
    }

    #[tokio::test]
    async fn content_tokens_are_interned_by_wallpaper_identity() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let r1 = RendererHandle::test_stub("r1", "image");
        let r2 = RendererHandle::test_stub("r2", "image");
        mgr.register_test_handle(r1.clone()).await;
        mgr.register_test_handle(r2.clone()).await;
        router.register_renderer(r1).await;
        router.register_renderer(r2).await;

        let mut inner = router.inner.lock().await;
        inner.renderer_slots.get_mut("r1").unwrap().wallpaper_id = Some("wallpaper-a".into());
        inner.renderer_slots.get_mut("r2").unwrap().wallpaper_id = Some("wallpaper-a".into());
        let a1 = inner.content_token_for_renderer("r1");
        let a2 = inner.content_token_for_renderer("r2");
        assert_eq!(a1, a2);

        inner.renderer_slots.get_mut("r2").unwrap().wallpaper_id = Some("wallpaper-b".into());
        let b = inner.content_token_for_renderer("r2");
        assert_ne!(a1, b);

        inner.renderer_slots.get_mut("r2").unwrap().wallpaper_id = Some("wallpaper-a".into());
        assert_eq!(inner.content_token_for_renderer("r2"), a1);
    }

    #[tokio::test]
    async fn enabling_transitions_requests_a_current_frame() {
        let store = settings_with_transition(TransitionKind::None).await;
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(store.clone());
        let (renderer, peer) = RendererHandle::test_stub_with_peer("r1", "image");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;

        let mut registration = reg("HDMI-A-1", 1920, 1080);
        registration.transition_caps = TRANSITION_CAP_FADE;
        let mut display = router.register_display(registration).await;
        let _ = drain_display_events(&mut display.rx);
        drain_renderer_controls(&peer);

        store.update(|s| s.global.transition.kind = TransitionKind::Fade);
        router.resync_presentation_configs().await;
        let snapshot = last_presentation_config(&mut display.rx)
            .expect("enabling transitions should send a presentation snapshot");
        assert_eq!(snapshot.config.transition.kind, TransitionKind::Fade);
        let (message, _) = crate::wallframe::ipc::uds::recv_control(&peer)
            .expect("enabling transitions should request a current frame");
        assert_eq!(message, ControlMsg::RequestFrame);

        store.update(|s| s.global.transition.duration_ms = 900);
        router.resync_presentation_configs().await;
        let snapshot = last_presentation_config(&mut display.rx)
            .expect("duration change should send a presentation snapshot");
        assert_eq!(snapshot.config.transition.duration_ms, 900);
        peer.set_read_timeout(Some(Duration::from_millis(10)))
            .unwrap();
        let extra = crate::wallframe::ipc::uds::recv_control(&peer);
        assert!(
            matches!(
                &extra,
                Err(crate::wallframe::ipc::uds::CodecError::Io(error))
                    if matches!(
                        error.kind(),
                        std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut
                    )
            ) || matches!(
                &extra,
                Err(crate::wallframe::ipc::uds::CodecError::Nix(
                    nix::errno::Errno::EAGAIN
                ))
            ),
            "retuning an enabled transition should not request a frame: {extra:?}"
        );
    }

    #[tokio::test]
    async fn paused_binding_is_reflected_in_initial_registration_snapshot() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(settings_with_pause_effect(blur_pause_effect(30)).await);
        let renderer = RendererHandle::test_stub("r1", "image");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        router.set_manual_pause(true).await;

        let mut registration = reg("HDMI-A-1", 1920, 1080);
        registration.pause_effect_caps = PAUSE_EFFECT_CAP_BLUR;
        let mut display = router.register_display(registration).await;

        assert!(display.presentation.state.pause_effect.active);
        assert_eq!(
            display.presentation.state.config_generation,
            display.presentation.config.generation
        );
        assert!(last_presentation_state(&mut display.rx).is_none());
    }

    #[tokio::test]
    async fn shared_renderer_pause_activates_all_bound_displays_but_mute_does_not() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(settings_with_pause_effect(blur_pause_effect(30)).await);
        let renderer = RendererHandle::test_stub("r1", "image");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let mut a_registration = reg("A", 1920, 1080);
        a_registration.pause_effect_caps = PAUSE_EFFECT_CAP_BLUR;
        let mut b_registration = reg("B", 1920, 1080);
        b_registration.pause_effect_caps = PAUSE_EFFECT_CAP_BLUR;
        let mut a = router.register_display(a_registration).await;
        let mut b = router.register_display(b_registration).await;
        drain_display_events(&mut a.rx);
        drain_display_events(&mut b.rx);

        router.set_manual_mute(true).await;
        assert!(router.is_muted("r1").await);
        assert!(last_presentation_state(&mut a.rx).is_none());
        assert!(b.rx.try_recv().is_err());

        router.set_manual_mute(false).await;
        router.set_manual_pause(true).await;
        assert!(last_presentation_state(&mut a.rx).is_some_and(|config| config.pause_effect.active));
        assert!(last_presentation_state(&mut b.rx).is_some_and(|config| config.pause_effect.active));

        router.set_manual_pause(false).await;
        assert!(
            last_presentation_state(&mut a.rx).is_some_and(|config| !config.pause_effect.active)
        );
        assert!(
            last_presentation_state(&mut b.rx).is_some_and(|config| !config.pause_effect.active)
        );
    }

    #[tokio::test]
    async fn unsupported_display_downgrades_pause_effect_to_none() {
        let store = settings_with_pause_effect(blur_pause_effect(64)).await;
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(store.clone());
        let renderer = RendererHandle::test_stub("r1", "image");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let mut display = router
            .register_display(reg("layer-shell", 1920, 1080))
            .await;
        assert_eq!(
            display.presentation.config.pause_effect.kind,
            PauseEffectKind::None
        );
        drain_display_events(&mut display.rx);

        router.set_manual_pause(true).await;
        store.update(|s| s.global.pause_effect.blur.radius = 10);
        router.resync_presentation_configs().await;
        assert!(display.rx.try_recv().is_err());
    }

    #[tokio::test]
    async fn pause_effect_tracks_auto_pause_while_waiting_for_initial_frame() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let settings = settings_with_pause_effect(blur_pause_effect(30)).await;
        settings.update(|s| {
            s.global.auto_replay = Some(auto_replay(&[(
                AutoCondition::Fullscreen,
                AutoAction::Pause,
            )]));
        });
        router.attach_settings(settings);

        let (renderer, _records) = RendererHandle::test_stub_with_frame_records("r1", "scene");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let mut registration = reg("HDMI-A-1", 1920, 1080);
        registration.pause_effect_caps = PAUSE_EFFECT_CAP_BLUR;
        let mut display = router.register_display(registration).await;
        drain_display_events(&mut display.rx);

        router
            .update_display_window_state(display.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_FULLSCREEN)
            .await;

        assert!(
            router
                .snapshot_display(display.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert!(!router.is_paused("r1").await);
        assert!(last_presentation_state(&mut display.rx)
            .is_some_and(|config| config.pause_effect.active));

        router.on_renderer_frame("r1", 1, 0, 1, 1).await;
        assert!(drain_display_events(&mut display.rx)
            .iter()
            .any(|event| matches!(event, DisplayOutEvent::Frame { seq: 1, .. })));
        assert!(router.is_paused("r1").await);

        router
            .update_display_window_state(display.id, ar::FLAG_NON_MINIMIZED)
            .await;
        assert!(!router.is_paused("r1").await);
        assert!(
            !router
                .snapshot_display(display.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert!(last_presentation_state(&mut display.rx)
            .is_some_and(|config| !config.pause_effect.active));
    }

    #[tokio::test]
    async fn initial_window_state_is_reconciled_before_acceptance() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let settings = settings_with_pause_effect(blur_pause_effect(30)).await;
        settings.update(|s| {
            s.global.auto_replay = Some(auto_replay(&[(
                AutoCondition::Fullscreen,
                AutoAction::Pause,
            )]));
        });
        router.attach_settings(settings);

        let (renderer, _records) = RendererHandle::test_stub_with_frame_records("r1", "scene");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let mut registration = reg("HDMI-A-1", 1920, 1080);
        registration.pause_effect_caps = PAUSE_EFFECT_CAP_BLUR;
        registration.window_state_flags = ar::FLAG_NON_MINIMIZED | ar::FLAG_FULLSCREEN;
        let mut display = router.register_display(registration).await;

        assert!(
            router
                .snapshot_display(display.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert!(!router.is_paused("r1").await);
        assert!(display.presentation.state.pause_effect.active);
        assert!(last_presentation_state(&mut display.rx).is_none());

        router.on_renderer_frame("r1", 1, 0, 1, 1).await;
        assert!(drain_display_events(&mut display.rx)
            .iter()
            .any(|event| matches!(event, DisplayOutEvent::Frame { seq: 1, .. })));
        assert!(router.is_paused("r1").await);
    }

    #[tokio::test]
    async fn pause_effect_deactivates_when_auto_stop_removes_binding() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let settings = settings_with_pause_effect(blur_pause_effect(30)).await;
        settings.update(|s| {
            s.global.auto_replay = Some(auto_replay(&[(
                AutoCondition::Fullscreen,
                AutoAction::Stop,
            )]));
        });
        router.attach_settings(settings);

        let renderer = RendererHandle::test_stub("r1", "image");
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let mut registration = reg("HDMI-A-1", 1920, 1080);
        registration.pause_effect_caps = PAUSE_EFFECT_CAP_BLUR;
        let mut display = router.register_display(registration).await;
        drain_display_events(&mut display.rx);

        router.set_manual_pause(true).await;
        assert!(last_presentation_state(&mut display.rx)
            .is_some_and(|config| config.pause_effect.active));

        router
            .update_display_window_state(display.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_FULLSCREEN)
            .await;
        assert!(last_presentation_state(&mut display.rx)
            .is_some_and(|config| !config.pause_effect.active));
    }

    fn auto_replay(actions: &[(AutoCondition, AutoAction)]) -> AutoReplayPolicy {
        let mut policy = AutoReplayPolicy::default();
        policy.resume_delay_ms = 0;
        for (condition, action) in actions {
            policy.set_action(*condition, *action);
        }
        policy
    }

    #[tokio::test]
    async fn auto_replay_pauses_renderer_when_fullscreen_flag_set() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(
            settings_with_auto_replay(auto_replay(&[(
                AutoCondition::Fullscreen,
                AutoAction::Pause,
            )]))
            .await,
        );
        let (r, _records) = RendererHandle::test_stub_with_frame_records("r1", "scene");
        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r.clone()).await;
        let mut h = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        publish_initial_test_frame(&router, &r, &mut h).await;
        // No auto replay condition yet; renderer plays.
        assert!(!router.is_paused("r1").await);

        // Fullscreen window appears; daemon should pause immediately.
        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_FULLSCREEN)
            .await;
        assert!(router.is_paused("r1").await);
    }

    #[tokio::test]
    async fn window_observation_ignores_unfiltered_registration_and_stale_reports() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let mut policy = auto_replay(&[(AutoCondition::Fullscreen, AutoAction::Pause)]);
        policy.window_exclusions.application_ids = vec!["cat".into()];
        router.attach_settings(settings_with_auto_replay(policy).await);
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let mut registration = reg("HDMI-A-1", 1920, 1080);
        registration.window_observation_caps = Some(3);
        registration.window_state_flags = ar::FLAG_FULLSCREEN;
        let mut display = router.register_display(registration).await;
        assert!(
            !router
                .snapshot_display(display.id)
                .await
                .unwrap()
                .effective_paused
        );
        let configs = std::iter::from_fn(|| display.rx.try_recv().ok())
            .filter_map(|event| match event {
                DisplayOutEvent::SetWindowObservationConfig(config) => Some(config),
                _ => None,
            })
            .collect::<Vec<_>>();
        assert_eq!(configs.len(), 1);
        assert_eq!(configs[0].generation, 1);
        router
            .update_display_window_state(display.id, ar::FLAG_FULLSCREEN)
            .await;
        router
            .update_window_observation(display.id, 0, ar::FLAG_FULLSCREEN)
            .await
            .unwrap();
        assert!(
            !router
                .snapshot_display(display.id)
                .await
                .unwrap()
                .effective_paused
        );
        router
            .update_window_observation(display.id, 1, ar::FLAG_FULLSCREEN)
            .await
            .unwrap();
        assert!(
            router
                .snapshot_display(display.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert!(router
            .update_window_observation(display.id, 2, 0)
            .await
            .is_err());
        assert!(
            router
                .snapshot_display(display.id)
                .await
                .unwrap()
                .effective_paused
        );
        router
            .update_window_observation(display.id, 1, 0)
            .await
            .unwrap();
        assert!(
            !router
                .snapshot_display(display.id)
                .await
                .unwrap()
                .effective_paused
        );
    }

    #[tokio::test]
    async fn scoped_auto_pause_merges_sources_and_preserves_manual_pause() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let mut policy = auto_replay(&[(AutoCondition::Fullscreen, AutoAction::Pause)]);
        policy.fullscreen_scope = crate::settings::AutoScope::AllDisplays;
        router.attach_settings(settings_with_auto_replay(policy).await);
        let (r1, _records1) = RendererHandle::test_stub_with_frame_records("r1", "video");
        mgr.register_test_handle(r1.clone()).await;
        router.register_renderer(r1.clone()).await;
        let mut a = router.register_display(reg("A", 1920, 1080)).await;
        let (r2, _records2) = RendererHandle::test_stub_with_frame_records("r2", "video");
        mgr.register_test_handle(r2.clone()).await;
        router.register_renderer(r2.clone()).await;
        let mut b = router.register_display(reg("B", 1920, 1080)).await;
        router.relink_displays_to(&[b.id], "r2").await;
        publish_initial_test_frame(&router, &r1, &mut a).await;
        publish_initial_test_frame(&router, &r2, &mut b).await;
        router
            .update_display_window_state(a.id, ar::FLAG_FULLSCREEN)
            .await;
        assert!(router.is_paused("r1").await && router.is_paused("r2").await);
        assert!(
            router
                .snapshot_display(b.id)
                .await
                .unwrap()
                .effective_paused
        );
        let mut c = router.register_display(reg("C", 1920, 1080)).await;
        assert!(
            router
                .snapshot_display(c.id)
                .await
                .unwrap()
                .effective_paused
        );
        router.on_renderer_frame("r1", 1, 0, 2, 2).await;
        assert!(drain_display_events(&mut c.rx)
            .iter()
            .any(|event| matches!(event, DisplayOutEvent::Frame { seq: 2, .. })));
        router
            .update_display_window_state(b.id, ar::FLAG_FULLSCREEN)
            .await;
        router.update_display_window_state(a.id, 0).await;
        assert!(router.is_paused("r1").await && router.is_paused("r2").await);
        router.set_display_paused(a.id, true).await.unwrap();
        router.unregister_display(b.id).await;
        assert!(router.snapshot_display(a.id).await.unwrap().manual_paused);
        assert!(
            !router
                .snapshot_display(c.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert!(!router.inner.lock().await.auto_effects.pause_all);
    }

    #[tokio::test]
    async fn scoped_auto_mute_is_global_and_survives_local_pause() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(
            settings_with_auto_replay(auto_replay(&[
                (AutoCondition::Focused, AutoAction::Mute),
                (AutoCondition::Fullscreen, AutoAction::Pause),
            ]))
            .await,
        );
        let (r1, _records1) = RendererHandle::test_stub_with_frame_records("r1", "video");
        mgr.register_test_handle(r1.clone()).await;
        router.register_renderer(r1.clone()).await;
        let mut a = router.register_display(reg("A", 1920, 1080)).await;
        let (r2, _records2) = RendererHandle::test_stub_with_frame_records("r2", "video");
        mgr.register_test_handle(r2.clone()).await;
        router.register_renderer(r2.clone()).await;
        let mut b = router.register_display(reg("B", 1920, 1080)).await;
        router.relink_displays_to(&[b.id], "r2").await;
        publish_initial_test_frame(&router, &r1, &mut a).await;
        publish_initial_test_frame(&router, &r2, &mut b).await;
        router
            .update_display_window_state(a.id, ar::FLAG_ACTIVE | ar::FLAG_FULLSCREEN)
            .await;
        assert!(router.is_paused("r1").await);
        assert!(!router.is_muted("r1").await);
        assert!(router.is_muted("r2").await);
        router
            .update_display_window_state(a.id, ar::FLAG_ACTIVE)
            .await;
        assert!(!router.is_paused("r1").await);
        assert!(router.is_muted("r1").await && router.is_muted("r2").await);
        router.update_display_window_state(a.id, 0).await;
        assert!(!router.is_muted("r1").await && !router.is_muted("r2").await);
    }

    #[tokio::test]
    async fn scoped_session_policy_ignores_display_overrides_and_handles_new_renderers() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let policy = auto_replay(&[(AutoCondition::SessionLocked, AutoAction::Stop)]);
        let settings = settings_with_auto_replay(policy.clone()).await;
        settings.update(|s| {
            let mut override_policy = policy;
            override_policy.session_locked = AutoAction::None;
            s.displays.entry("A".into()).or_default().auto_replay = Some(override_policy);
        });
        router.attach_settings(settings);
        router.update_session_state(Some(true), None).await;
        assert!(router.inner.lock().await.auto_effects.stop);
        let renderer = RendererHandle::test_stub("r1", "video");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        assert!(mgr.get("r1").await.is_none());
        let a = router.register_display(reg("A", 1920, 1080)).await;
        assert!(router
            .snapshot_display(a.id)
            .await
            .unwrap()
            .links
            .iter()
            .all(|l| !l.active));
        router.update_session_state(Some(false), None).await;
        assert!(!router.inner.lock().await.auto_effects.stop);
    }

    #[tokio::test]
    async fn gamemode_policy_is_global_and_opt_in() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr);
        router.attach_settings(
            settings_with_auto_replay(auto_replay(&[(AutoCondition::GameMode, AutoAction::Stop)]))
                .await,
        );

        router.update_gamemode_state(true).await;
        assert!(router.inner.lock().await.auto_effects.stop);

        router.update_gamemode_state(false).await;
        assert!(!router.inner.lock().await.auto_effects.stop);
    }

    #[tokio::test]
    async fn fullscreen_stop_scopes_share_renderer_and_release_independently() {
        for scope in [
            crate::settings::AutoScope::CurrentDisplay,
            crate::settings::AutoScope::AllDisplays,
        ] {
            let mgr = Arc::new(RendererManager::new_default());
            let router = Router::new(mgr.clone());
            let mut policy = auto_replay(&[(AutoCondition::Fullscreen, AutoAction::Stop)]);
            policy.fullscreen_scope = scope;
            router.attach_settings(settings_with_auto_replay(policy).await);
            let r1 = RendererHandle::test_stub("r1", "video");
            mgr.register_test_handle(r1.clone()).await;
            router.register_renderer(r1).await;
            let a = router.register_display(reg("A", 1920, 1080)).await;
            let b = router.register_display(reg("B", 1920, 1080)).await;
            let r2 = RendererHandle::test_stub("r2", "video");
            mgr.register_test_handle(r2.clone()).await;
            router.register_renderer(r2).await;
            let c = router.register_display(reg("C", 1920, 1080)).await;
            router.relink_displays_to(&[c.id], "r2").await;
            router
                .update_display_window_state(a.id, ar::FLAG_FULLSCREEN)
                .await;
            assert!(mgr.get("r1").await.is_none());
            assert_eq!(
                mgr.get("r2").await.is_none(),
                scope == crate::settings::AutoScope::AllDisplays
            );
            assert!(router
                .inner
                .lock()
                .await
                .table
                .links_for_display(b.id)
                .iter()
                .all(|link| !link.enabled));
            router
                .update_display_window_state(b.id, ar::FLAG_FULLSCREEN)
                .await;
            router.update_display_window_state(a.id, 0).await;
            assert!(router
                .inner
                .lock()
                .await
                .table
                .links_for_display(a.id)
                .iter()
                .all(|link| !link.enabled));
            router.update_display_window_state(b.id, 0).await;
            assert!(router
                .inner
                .lock()
                .await
                .table
                .links_for_display(a.id)
                .iter()
                .all(|link| link.enabled));
            assert!(router.inner.lock().await.auto_stopped_renderers.is_empty());
        }
    }

    #[tokio::test]
    async fn scoped_auto_stop_preserves_pause_mute_and_manual_stop() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let mut policy = auto_replay(&[
            (AutoCondition::Fullscreen, AutoAction::Stop),
            (AutoCondition::Maximized, AutoAction::Pause),
            (AutoCondition::Focused, AutoAction::Mute),
        ]);
        policy.maximized_scope = crate::settings::AutoScope::AllDisplays;
        policy.fullscreen_scope = crate::settings::AutoScope::AllDisplays;
        router.attach_settings(settings_with_auto_replay(policy).await);
        let r1 = RendererHandle::test_stub("r1", "video");
        mgr.register_test_handle(r1.clone()).await;
        router.register_renderer(r1).await;
        let a = router.register_display(reg("A", 1920, 1080)).await;
        let r2 = RendererHandle::test_stub("r2", "video");
        mgr.register_test_handle(r2.clone()).await;
        router.register_renderer(r2).await;
        let b = router.register_display(reg("B", 1920, 1080)).await;
        router.relink_displays_to(&[b.id], "r2").await;
        router
            .update_display_window_state(b.id, ar::FLAG_MAXIMIZED)
            .await;
        router
            .update_display_window_state(a.id, ar::FLAG_FULLSCREEN | ar::FLAG_ACTIVE)
            .await;
        assert!(mgr.get("r1").await.is_none() && mgr.get("r2").await.is_none());
        assert!(
            !router
                .snapshot_display(b.id)
                .await
                .unwrap()
                .effective_paused
        );
        router.set_manual_stop(true).await;
        router
            .update_display_window_state(a.id, ar::FLAG_ACTIVE)
            .await;
        {
            let inner = router.inner.lock().await;
            assert!(inner.manual_stopped);
            assert!(!inner.auto_effects.stop);
            assert!(inner.auto_effects.pause_all && inner.auto_effects.mute);
        }
        router.update_display_window_state(b.id, 0).await;
        let inner = router.inner.lock().await;
        assert!(!inner.auto_effects.pause_all);
        assert!(inner.auto_effects.mute && inner.manual_stopped);
        assert!(inner
            .table
            .links_for_display(a.id)
            .iter()
            .all(|l| !l.enabled));
    }

    #[tokio::test(start_paused = true)]
    async fn scoped_auto_pause_delays_each_source_and_rejects_stale_tokens() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let mut policy = auto_replay(&[(AutoCondition::Fullscreen, AutoAction::Pause)]);
        policy.fullscreen_scope = crate::settings::AutoScope::AllDisplays;
        policy.resume_delay_ms = 100;
        router.attach_settings(settings_with_auto_replay(policy).await);
        let a = router.register_display(reg("A", 1920, 1080)).await;
        let b = router.register_display(reg("B", 1920, 1080)).await;
        router
            .update_display_window_state(a.id, ar::FLAG_FULLSCREEN)
            .await;
        router
            .update_display_window_state(b.id, ar::FLAG_FULLSCREEN)
            .await;
        router.update_display_window_state(a.id, 0).await;
        let stale = router.inner.lock().await.displays[&a.id]
            .auto_replay
            .resume_token;
        router
            .update_display_window_state(a.id, ar::FLAG_FULLSCREEN)
            .await;
        router
            .finish_auto_replay_resume(ar::Source::Display(a.id), stale)
            .await;
        assert!(router.inner.lock().await.auto_effects.pause_all);
        router.update_display_window_state(a.id, 0).await;
        tokio::time::advance(Duration::from_millis(100)).await;
        router.refresh_auto_policy(false).await;
        assert!(router.inner.lock().await.auto_effects.pause_all);
        router.update_display_window_state(b.id, 0).await;
        assert!(
            router
                .snapshot_display(a.id)
                .await
                .unwrap()
                .effective_paused
        );
        tokio::time::advance(Duration::from_millis(100)).await;
        router.refresh_auto_policy(false).await;
        assert!(!router.inner.lock().await.auto_effects.pause_all);
    }

    #[tokio::test]
    async fn auto_replay_stop_retains_renderer_slot() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(
            settings_with_auto_replay(auto_replay(&[(
                AutoCondition::Fullscreen,
                AutoAction::Stop,
            )]))
            .await,
        );
        let r = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r.clone()).await;
        let h = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        assert!(mgr.get("r1").await.is_some());

        router
            .update_display_window_state(h.id, ar::FLAG_FULLSCREEN)
            .await;

        let display = router.snapshot_display(h.id).await.unwrap();
        assert_eq!(display.links.len(), 1);
        assert!(!display.links[0].active);
        assert!(mgr.get("r1").await.is_none());
        let snapshot = router.snapshot_renderer("r1").await.unwrap();
        assert!(matches!(
            snapshot.state,
            RendererLifecycleState::Stopped { keep: true, .. }
        ));
        assert_eq!(snapshot.pid, 0);
        assert!(snapshot.runtime_tags.is_empty());

        let mut request = crate::wallframe::renderer_manager::SpawnRequest {
            wp_type: "video".into(),
            renderer_name: Some("video".into()),
            ..Default::default()
        };
        request.extras.insert("path".into(), "/new.mp4".into());
        let retained_id = router
            .apply_assignment(ApplyAssignment {
                wallpaper_id: "1".into(),
                spawn_request: request,
                targets: assignment_targets(vec![h.id]),
                duplicate_renderers: false,
                wallpaper_display: WallpaperDisplayOverrides::default(),
                preempt_pending_start: false,
            })
            .await
            .unwrap()
            .renderer_id;
        assert_eq!(retained_id, "r1");
        assert!(mgr.get("r1").await.is_none());
        let inner = router.inner.lock().await;
        let slot = inner.renderer_slots.get("r1").unwrap();
        assert_eq!(slot.spawn_request.wp_type, "video");
        assert_eq!(slot.spawn_request.extras.get("path").unwrap(), "/new.mp4");
        assert_eq!(slot.spec_revision, 2);
    }

    #[tokio::test]
    async fn auto_stop_inhibits_all_displays_from_one_source() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(
            settings_with_auto_replay(auto_replay(&[(
                AutoCondition::Fullscreen,
                AutoAction::Stop,
            )]))
            .await,
        );
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let first = router.register_display(reg("DP-1", 1920, 1080)).await;
        let second = router.register_display(reg("DP-2", 1920, 1080)).await;

        router
            .update_display_window_state(first.id, ar::FLAG_FULLSCREEN)
            .await;
        assert!(mgr.get("r1").await.is_none());
        assert!(router
            .snapshot_display(second.id)
            .await
            .unwrap()
            .links
            .iter()
            .all(|link| !link.active));

        router
            .update_display_window_state(second.id, ar::FLAG_FULLSCREEN)
            .await;
        assert!(mgr.get("r1").await.is_none());
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Stopped { keep: true, .. }
        ));
    }

    #[tokio::test]
    async fn disabled_assignment_is_not_an_orphan() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(
            settings_with_auto_replay(auto_replay(&[(
                AutoCondition::Fullscreen,
                AutoAction::Stop,
            )]))
            .await,
        );
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let display = router.register_display(reg("DP-1", 1920, 1080)).await;

        router
            .update_display_window_state(display.id, ar::FLAG_FULLSCREEN)
            .await;

        assert!(router.mark_orphans(None).await.is_empty());
        assert!(router.snapshot_renderer("r1").await.is_some());
        let display = router.snapshot_display(display.id).await.unwrap();
        assert_eq!(display.links.len(), 1);
        assert!(!display.links[0].active);
    }

    #[tokio::test]
    async fn explicit_restart_preserves_assignment_when_replacement_fails() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let display = router.register_display(reg("DP-1", 1920, 1080)).await;

        let error = router
            .restart_renderers_orderly(&["r1".into()], Duration::ZERO, Duration::ZERO)
            .await
            .expect_err("replacement is absent from the test registry");

        assert!(matches!(error, crate::error::Error::RendererSpawnFailed(_)));
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Failed { .. }
        ));
        let display = router.snapshot_display(display.id).await.unwrap();
        assert_eq!(display.links.len(), 1);
        assert_eq!(display.links[0].renderer_id, "r1");
        assert!(display.links[0].active);
    }

    #[tokio::test]
    async fn retained_apply_during_stop_commits_latest_spec() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let display = router.register_display(reg("DP-1", 1920, 1080)).await;
        {
            let mut inner = router.inner.lock().await;
            inner.manual_stopped = true;
            inner
                .renderer_slots
                .get_mut("r1")
                .unwrap()
                .transition(RendererLifecycleEvent::StopRequested { keep: true });
            for link in inner.table.links_for_renderer("r1") {
                inner.table.set_link_enabled(link.id, false);
            }
        }
        let mut request = crate::wallframe::renderer_manager::SpawnRequest {
            wp_type: "video".into(),
            renderer_name: Some("video".into()),
            ..Default::default()
        };
        request.extras.insert("path".into(), "/latest.mp4".into());

        let retained_id = router
            .apply_assignment(ApplyAssignment {
                wallpaper_id: "1".into(),
                spawn_request: request,
                targets: assignment_targets(vec![display.id]),
                duplicate_renderers: false,
                wallpaper_display: WallpaperDisplayOverrides::default(),
                preempt_pending_start: false,
            })
            .await
            .unwrap()
            .renderer_id;

        assert_eq!(retained_id, "r1");
        let exit = mgr.stop("r1").await.unwrap();
        router.on_renderer_process_exit(exit).await;
        let inner = router.inner.lock().await;
        let slot = inner.renderer_slots.get("r1").unwrap();
        assert!(matches!(
            slot.state,
            RendererLifecycleState::Stopped { keep: true, .. }
        ));
        assert_eq!(
            slot.spawn_request.extras.get("path").unwrap(),
            "/latest.mp4"
        );
        assert_eq!(slot.spec_revision, 2);
    }

    #[tokio::test]
    async fn manual_pause_intent_survives_retained_stop() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;

        assert!(router.set_renderer_paused("r1", true).await);
        router
            .inner
            .lock()
            .await
            .renderer_slots
            .get_mut("r1")
            .unwrap()
            .transition(RendererLifecycleEvent::StopRequested { keep: true });
        let exit = mgr.stop("r1").await.unwrap();
        router.on_renderer_process_exit(exit).await;

        assert!(router
            .inner
            .lock()
            .await
            .renderer_manual_paused
            .contains("r1"));
        let resumed = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(resumed.clone()).await;
        {
            let mut inner = router.inner.lock().await;
            let slot = inner.renderer_slots.get_mut("r1").unwrap();
            assert_eq!(
                slot.transition(RendererLifecycleEvent::StartRequested {
                    generation: resumed.process_generation,
                    start_token: 1,
                    reactivate_failed: false,
                }),
                RendererTransition::Changed
            );
        }
        assert!(
            router
                .register_renderer_current(
                    resumed.clone(),
                    Some((1, resumed.process_generation, 1)),
                )
                .await
        );
        assert!(router.is_paused("r1").await);
    }

    #[tokio::test]
    async fn resume_during_stopping_starts_after_old_process_exits() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        router.register_display(reg("DP-1", 1920, 1080)).await;

        router.begin_retained_stop("r1").await;
        router
            .request_renderer_start("r1", RendererStartCause::ManualStopResume)
            .await
            .unwrap();
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Stopping { keep: true, .. }
        ));

        let exit = mgr.stop("r1").await.unwrap();
        router.on_renderer_process_exit(exit).await;

        let inner = router.inner.lock().await;
        let slot = inner.renderer_slots.get("r1").unwrap();
        assert!(matches!(slot.state, RendererLifecycleState::Failed { .. }));
        assert!(slot
            .state
            .last_exit()
            .is_some_and(|exit| exit.reason.contains("test-stub")));
        assert!(inner
            .renderer_slots
            .get("r1")
            .is_some_and(|slot| slot.pending_start.is_none()));
    }

    #[tokio::test]
    async fn killed_process_is_retained_and_stale_exit_is_ignored() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;

        router
            .on_renderer_process_exit(crate::wallframe::renderer_manager::RendererProcessExit {
                renderer_id: "r1".into(),
                process_generation: 0,
                kind: crate::wallframe::renderer_manager::RendererProcessExitKind::Killed,
                code: None,
                signal: Some(libc::SIGKILL),
                reason: "stale".into(),
            })
            .await;
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Running { .. }
        ));

        router
            .on_renderer_process_exit(crate::wallframe::renderer_manager::RendererProcessExit {
                renderer_id: "r1".into(),
                process_generation: 1,
                kind: crate::wallframe::renderer_manager::RendererProcessExitKind::Killed,
                code: None,
                signal: Some(libc::SIGKILL),
                reason: "signal: 9".into(),
            })
            .await;
        let snapshot = router.snapshot_renderer("r1").await.unwrap();
        assert!(matches!(
            snapshot.state,
            RendererLifecycleState::Killed { keep: true, .. }
        ));
        assert_eq!(
            snapshot.state.last_exit().and_then(|exit| exit.signal),
            Some(libc::SIGKILL)
        );
    }

    #[tokio::test]
    async fn killing_stopped_renderer_drops_slot() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        router
            .inner
            .lock()
            .await
            .renderer_slots
            .get_mut("r1")
            .unwrap()
            .transition(RendererLifecycleEvent::StopRequested { keep: true });
        let exit = mgr.stop("r1").await.unwrap();
        router.on_renderer_process_exit(exit).await;
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Stopped { keep: true, .. }
        ));

        router.kill_renderer_drop("r1").await.unwrap();
        assert!(router.snapshot_renderer("r1").await.is_none());
    }

    #[tokio::test]
    async fn auto_replay_falls_back_to_default_policy() {
        let tmp = tempfile::tempdir().unwrap();
        let store = SettingsStore::load_or_default(tmp.path().join("settings.toml")).await;
        store.update(|s| {
            s.global.auto_replay = None;
        });
        std::mem::forget(tmp);

        let policy = store.resolved_auto_replay("HDMI-A-1");
        assert_eq!(policy.any_window, AutoAction::None);
        assert_eq!(policy.fullscreen, AutoAction::Pause);
    }

    #[tokio::test]
    async fn renderer_without_links_is_paused_on_register() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let r = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(r.clone()).await;

        router.register_renderer(r.clone()).await;

        assert!(router.is_paused("r1").await);
    }

    #[tokio::test]
    async fn renderer_with_active_link_gets_initial_unmute() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let display = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        router
            .inner
            .lock()
            .await
            .table
            .add_link("r1".into(), display.id);

        let (renderer, peer) = RendererHandle::test_stub_with_peer("r1", "scene");
        peer.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;

        let (msg, _) = crate::wallframe::ipc::uds::recv_control(&peer).unwrap();
        assert!(matches!(msg, ControlMsg::Unmute { .. }));
    }

    #[tokio::test]
    async fn external_audio_mutes_renderer_during_registration() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let display = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        router
            .inner
            .lock()
            .await
            .table
            .add_link("r1".into(), display.id);
        router.set_other_playback_active(true).await;

        let (renderer, peer) = RendererHandle::test_stub_with_peer("r1", "scene");
        peer.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;

        let (msg, _) = crate::wallframe::ipc::uds::recv_control(&peer).unwrap();
        assert!(matches!(msg, ControlMsg::Mute { .. }));
    }

    #[tokio::test]
    async fn manual_pause_is_daemon_state() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let r = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r.clone()).await;
        let _h = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;

        assert!(!router.is_paused("r1").await);
        router.set_manual_pause(true).await;
        assert!(router.is_paused("r1").await);
        router.set_manual_pause(false).await;
        assert!(!router.is_paused("r1").await);
    }

    #[tokio::test]
    async fn manual_lifecycle_state_tracks_toggles() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr);

        assert_eq!(
            router.manual_lifecycle_state().await,
            ManualLifecycleState {
                paused: false,
                muted: false,
                stopped: false,
            }
        );
        assert!(router.toggle_manual_pause().await);
        assert!(router.toggle_manual_mute().await);
        assert_eq!(
            router.manual_lifecycle_state().await,
            ManualLifecycleState {
                paused: true,
                muted: true,
                stopped: false,
            }
        );
        assert!(!router.toggle_manual_pause().await);
        assert!(!router.toggle_manual_mute().await);
        assert_eq!(
            router.manual_lifecycle_state().await,
            ManualLifecycleState {
                paused: false,
                muted: false,
                stopped: false,
            }
        );
    }

    #[tokio::test]
    async fn manual_stop_retains_slots_and_reactivates_assignments() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let display = router.register_display(reg("DP-1", 1920, 1080)).await;

        router.set_manual_stop(true).await;

        let renderer = router.snapshot_renderer("r1").await.unwrap();
        assert!(matches!(
            renderer.state,
            RendererLifecycleState::Stopped { keep: true, .. }
        ));
        assert!(mgr.get("r1").await.is_none());
        assert!(!router.snapshot_display(display.id).await.unwrap().links[0].active);
        assert!(router.manual_lifecycle_state().await.stopped);

        router.set_manual_stop(false).await;

        assert!(router.snapshot_display(display.id).await.unwrap().links[0].active);
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Failed { .. }
        ));
        assert!(!router.manual_lifecycle_state().await.stopped);
    }

    #[tokio::test]
    async fn clearing_manual_stop_does_not_reactivate_failed_renderer() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let _display = router.register_display(reg_iid("DP-1", "display-1")).await;
        let generation = router
            .snapshot_renderer("r1")
            .await
            .unwrap()
            .state
            .generation()
            .unwrap();
        router
            .on_renderer_process_exit(crate::wallframe::renderer_manager::RendererProcessExit {
                renderer_id: "r1".into(),
                process_generation: generation,
                kind: crate::wallframe::renderer_manager::RendererProcessExitKind::Failed,
                code: Some(1),
                signal: None,
                reason: "initial failure".into(),
            })
            .await;

        router.set_manual_stop(true).await;
        router.set_manual_stop(false).await;

        let snapshot = router.snapshot_renderer("r1").await.unwrap();
        assert!(matches!(
            snapshot.state,
            RendererLifecycleState::Failed { .. }
        ));
        assert_eq!(
            snapshot.state.last_exit().map(|exit| exit.reason.as_str()),
            Some("initial failure")
        );
        assert!(router
            .inner
            .lock()
            .await
            .renderer_slots
            .get("r1")
            .is_some_and(|slot| slot.pending_start.is_none()));
    }

    #[tokio::test]
    async fn display_reconnect_restores_and_reactivates_failed_assignment() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let display = router.register_display(reg_iid("DP-1", "display-1")).await;
        let generation = router
            .snapshot_renderer("r1")
            .await
            .unwrap()
            .state
            .generation()
            .unwrap();
        router
            .on_renderer_process_exit(crate::wallframe::renderer_manager::RendererProcessExit {
                renderer_id: "r1".into(),
                process_generation: generation,
                kind: crate::wallframe::renderer_manager::RendererProcessExitKind::Failed,
                code: Some(1),
                signal: None,
                reason: "initial failure".into(),
            })
            .await;
        router.unregister_display(display.id).await;

        let reconnected = router.register_display(reg_iid("DP-1", "display-1")).await;

        let display = router.snapshot_display(reconnected.id).await.unwrap();
        assert_eq!(display.links.len(), 1);
        assert_eq!(display.links[0].renderer_id, "r1");
        let snapshot = router.snapshot_renderer("r1").await.unwrap();
        assert!(matches!(
            snapshot.state,
            RendererLifecycleState::Failed { .. }
        ));
        assert_ne!(
            snapshot.state.last_exit().map(|exit| exit.reason.as_str()),
            Some("initial failure")
        );
    }

    #[tokio::test]
    async fn active_apply_reuses_and_reactivates_failed_assignment() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let display = router.register_display(reg("DP-1", 1920, 1080)).await;
        let generation = router
            .snapshot_renderer("r1")
            .await
            .unwrap()
            .state
            .generation()
            .unwrap();
        router
            .on_renderer_process_exit(crate::wallframe::renderer_manager::RendererProcessExit {
                renderer_id: "r1".into(),
                process_generation: generation,
                kind: crate::wallframe::renderer_manager::RendererProcessExitKind::Failed,
                code: Some(1),
                signal: None,
                reason: "initial failure".into(),
            })
            .await;
        let mut request = crate::wallframe::renderer_manager::SpawnRequest {
            wp_type: "video".into(),
            renderer_name: Some("video".into()),
            ..Default::default()
        };
        request.extras.insert("path".into(), "/new.mp4".into());

        let result = router
            .apply_assignment(ApplyAssignment {
                wallpaper_id: "1".into(),
                spawn_request: request,
                targets: assignment_targets(vec![display.id]),
                duplicate_renderers: false,
                wallpaper_display: WallpaperDisplayOverrides::default(),
                preempt_pending_start: true,
            })
            .await;

        assert!(result.is_err());
        let inner = router.inner.lock().await;
        let slot = inner.renderer_slots.get("r1").unwrap();
        assert_eq!(slot.spec_revision, 2);
        assert_eq!(slot.spawn_request.wp_type, "video");
        assert_eq!(slot.spawn_request.extras.get("path").unwrap(), "/new.mp4");
        assert!(matches!(slot.state, RendererLifecycleState::Failed { .. }));
    }

    #[tokio::test]
    async fn manual_stop_stops_renderer_without_display_assignment() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;

        router.set_manual_stop(true).await;

        assert!(mgr.get("r1").await.is_none());
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Stopped { keep: true, .. }
        ));
    }

    #[tokio::test]
    async fn retained_apply_without_displays_replaces_the_logical_assignment() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        router.set_manual_stop(true).await;
        let mut request = crate::wallframe::renderer_manager::SpawnRequest {
            wp_type: "video".into(),
            renderer_name: Some("video".into()),
            ..Default::default()
        };
        request.extras.insert("path".into(), "/new.mp4".into());

        let renderer_id = router
            .apply_assignment(ApplyAssignment {
                wallpaper_id: "1".into(),
                spawn_request: request,
                targets: assignment_targets(Vec::new()),
                duplicate_renderers: false,
                wallpaper_display: WallpaperDisplayOverrides::default(),
                preempt_pending_start: false,
            })
            .await
            .unwrap()
            .renderer_id;

        assert_eq!(renderer_id, "r1");
        let inner = router.inner.lock().await;
        assert_eq!(inner.renderer_slots.len(), 1);
        let slot = inner.renderer_slots.get("r1").unwrap();
        assert_eq!(slot.spec_revision, 2);
        assert_eq!(slot.spawn_request.extras.get("path").unwrap(), "/new.mp4");
    }

    #[tokio::test]
    async fn clearing_manual_stop_preserves_auto_stop_inhibit() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(
            settings_with_auto_replay(auto_replay(&[(
                AutoCondition::Fullscreen,
                AutoAction::Stop,
            )]))
            .await,
        );
        let renderer = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let display = router.register_display(reg("DP-1", 1920, 1080)).await;

        router.set_manual_stop(true).await;
        router
            .update_display_window_state(display.id, ar::FLAG_FULLSCREEN)
            .await;
        router.set_manual_stop(false).await;

        assert!(!router.snapshot_display(display.id).await.unwrap().links[0].active);
        assert!(matches!(
            router.snapshot_renderer("r1").await.unwrap().state,
            RendererLifecycleState::Stopped { keep: true, .. }
        ));
    }

    #[tokio::test]
    async fn manual_mute_uses_global_audio_fade() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let settings = test_settings_store().await;
        settings.update(|s| {
            s.global.audio_fade_ms = 750;
        });
        router.attach_settings(settings);

        let (r, peer) = RendererHandle::test_stub_with_peer("r1", "scene");
        peer.set_read_timeout(Some(std::time::Duration::from_secs(2)))
            .unwrap();
        let reader = std::thread::spawn(move || {
            let mut got = Vec::new();
            while got.len() < 2 {
                let (msg, _fds) =
                    crate::wallframe::ipc::uds::recv_control(&peer).expect("recv control");
                match msg {
                    ControlMsg::Mute { transition } => got.push(("mute", transition.fade_ms)),
                    ControlMsg::Unmute { transition } => got.push(("unmute", transition.fade_ms)),
                    _ => {}
                }
            }
            got
        });

        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r.clone()).await;
        let _h = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;

        router.set_manual_mute(true).await;
        router.set_manual_mute(false).await;

        let got = reader.join().expect("reader joined");
        assert_eq!(got, vec![("mute", 750), ("unmute", 750)]);
    }

    #[tokio::test]
    async fn external_audio_composes_with_manual_mute() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());

        let (renderer, peer) = RendererHandle::test_stub_with_peer("r1", "scene");
        peer.set_read_timeout(Some(std::time::Duration::from_secs(2)))
            .unwrap();
        let reader = std::thread::spawn(move || {
            let mut got = Vec::new();
            while got.len() < 2 {
                let (msg, _fds) =
                    crate::wallframe::ipc::uds::recv_control(&peer).expect("recv control");
                match msg {
                    ControlMsg::Mute { .. } => got.push("mute"),
                    ControlMsg::Unmute { .. } => got.push("unmute"),
                    _ => {}
                }
            }
            got
        });

        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        let _display = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;

        router.set_other_playback_active(true).await;
        router.set_manual_mute(true).await;
        router.set_other_playback_active(false).await;
        assert!(router.is_muted("r1").await);
        router.set_manual_mute(false).await;

        assert_eq!(
            reader.join().expect("reader joined"),
            vec!["mute", "unmute"]
        );
    }

    #[tokio::test(start_paused = true)]
    async fn auto_replay_pause_to_mute_restores_playback() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let settings = settings_with_auto_replay(auto_replay(&[
            (AutoCondition::Maximized, AutoAction::Pause),
            (AutoCondition::Focused, AutoAction::Mute),
        ]))
        .await;
        settings.update(|s| {
            s.global.audio_fade_ms = 750;
        });
        router.attach_settings(settings);

        let (r, peer, _records) =
            RendererHandle::test_stub_with_peer_and_frame_records("r1", "scene");
        peer.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r.clone()).await;
        let mut h = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        publish_initial_test_frame(&router, &r, &mut h).await;
        drain_renderer_controls(&peer);

        let reader = std::thread::spawn(move || {
            let mut got = Vec::new();
            while got.len() < 4 {
                let (msg, _fds) =
                    crate::wallframe::ipc::uds::recv_control(&peer).expect("recv control");
                match msg {
                    ControlMsg::Pause { transition } => got.push(("pause", transition.fade_ms)),
                    ControlMsg::Play { transition } => got.push(("play", transition.fade_ms)),
                    ControlMsg::Mute { transition } => got.push(("mute", transition.fade_ms)),
                    ControlMsg::Unmute { transition } => got.push(("unmute", transition.fade_ms)),
                    _ => {}
                }
            }
            got
        });

        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_MAXIMIZED)
            .await;
        assert!(router.is_paused("r1").await);

        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_ACTIVE)
            .await;
        assert!(router.is_muted("r1").await);

        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED)
            .await;

        assert!(!router.is_paused("r1").await);
        assert!(!router.is_muted("r1").await);
        let got = reader.join().expect("reader joined");
        assert_eq!(
            got,
            vec![("pause", 750), ("mute", 0), ("play", 0), ("unmute", 750)]
        );
    }

    #[tokio::test(start_paused = true)]
    async fn auto_replay_mute_to_pause_clears_mute_before_resume() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let settings = settings_with_auto_replay(auto_replay(&[
            (AutoCondition::Focused, AutoAction::Mute),
            (AutoCondition::Maximized, AutoAction::Pause),
        ]))
        .await;
        settings.update(|s| {
            s.global.audio_fade_ms = 640;
        });
        router.attach_settings(settings);

        let (r, peer, _records) =
            RendererHandle::test_stub_with_peer_and_frame_records("r1", "scene");
        peer.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r.clone()).await;
        let mut h = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        publish_initial_test_frame(&router, &r, &mut h).await;
        drain_renderer_controls(&peer);

        let reader = std::thread::spawn(move || {
            let mut got = Vec::new();
            while got.len() < 4 {
                let (msg, _fds) =
                    crate::wallframe::ipc::uds::recv_control(&peer).expect("recv control");
                match msg {
                    ControlMsg::Pause { transition } => got.push(("pause", transition.fade_ms)),
                    ControlMsg::Play { transition } => got.push(("play", transition.fade_ms)),
                    ControlMsg::Mute { transition } => got.push(("mute", transition.fade_ms)),
                    ControlMsg::Unmute { transition } => got.push(("unmute", transition.fade_ms)),
                    _ => {}
                }
            }
            got
        });

        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_ACTIVE)
            .await;
        assert!(router.is_muted("r1").await);

        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_MAXIMIZED)
            .await;
        assert!(router.is_paused("r1").await);

        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED)
            .await;

        assert!(!router.is_paused("r1").await);
        assert!(!router.is_muted("r1").await);
        let got = reader.join().expect("reader joined");
        assert_eq!(
            got,
            vec![("mute", 640), ("pause", 0), ("unmute", 0), ("play", 640)]
        );
    }

    #[tokio::test]
    async fn auto_replay_state_applies_after_relink_to_playing_renderer() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(
            settings_with_auto_replay(auto_replay(&[(
                AutoCondition::Fullscreen,
                AutoAction::Pause,
            )]))
            .await,
        );

        let (r1, _peer1, _records1) =
            RendererHandle::test_stub_with_peer_and_frame_records("r1", "scene");
        mgr.register_test_handle(r1.clone()).await;
        router.register_renderer(r1.clone()).await;
        let (r2, _peer2, _records2) =
            RendererHandle::test_stub_with_peer_and_frame_records("r2", "scene");
        mgr.register_test_handle(r2.clone()).await;
        router.register_renderer(r2.clone()).await;

        let mut a = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        let mut b = router.register_display(reg("DP-1", 1920, 1080)).await;
        router.relink_displays_to(&[b.id], "r2").await;
        publish_initial_test_frame(&router, &r1, &mut a).await;
        publish_initial_test_frame(&router, &r2, &mut b).await;
        assert!(!router.is_paused("r2").await);

        router
            .update_display_window_state(a.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_FULLSCREEN)
            .await;
        assert!(router.is_paused("r1").await);
        assert!(!router.is_paused("r2").await);

        router.relink_displays_to(&[a.id], "r2").await;
        router.on_renderer_frame("r2", 1, 0, 2, 2).await;
        assert!(drain_display_events(&mut a.rx)
            .iter()
            .any(|event| matches!(event, DisplayOutEvent::Frame { seq: 2, .. })));

        assert!(!router.is_paused("r2").await);
        assert!(
            router
                .snapshot_display(a.id)
                .await
                .unwrap()
                .effective_paused
        );
        assert!(
            !router
                .snapshot_display(b.id)
                .await
                .unwrap()
                .effective_paused
        );
    }

    async fn playing_scene_with_fullscreen_pause(
        resume_delay_ms: u32,
    ) -> (Arc<Router>, DisplayHandle, std::os::unix::net::UnixStream) {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let mut policy = auto_replay(&[(AutoCondition::Fullscreen, AutoAction::Pause)]);
        policy.resume_delay_ms = resume_delay_ms;
        router.attach_settings(settings_with_auto_replay(policy).await);
        let (renderer, peer, _records) =
            RendererHandle::test_stub_with_peer_and_frame_records("r1", "scene");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer.clone()).await;
        let mut display = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        publish_initial_test_frame(&router, &renderer, &mut display).await;
        (router, display, peer)
    }

    async fn expect_delayed_resume(router: &Arc<Router>, display: DisplayId, delay_ms: u64) {
        let deadline = tokio::time::Instant::now() + Duration::from_millis(delay_ms);
        assert_eq!(
            router.inner.lock().await.displays[&display]
                .auto_replay
                .next_deadline(),
            Some(deadline)
        );
        tokio::time::advance(Duration::from_millis(delay_ms - 1)).await;
        assert!(router.is_paused("r1").await);

        let mut events = router.subscribe_events();
        tokio::time::advance(Duration::from_millis(1)).await;
        while let Some(event) = recv_event(&mut events).await {
            if matches!(event, RouterEvent::RendererUpsert(snap)
                if snap.id == "r1" && snap.state.activity() == Some(RendererActivity::Playing))
            {
                return;
            }
        }
        panic!("renderer did not resume after the configured delay");
    }

    #[tokio::test(start_paused = true)]
    async fn auto_replay_resume_waits_for_configured_delay() {
        let (router, h, _peer) = playing_scene_with_fullscreen_pause(250).await;
        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_FULLSCREEN)
            .await;
        assert!(router.is_paused("r1").await);

        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED)
            .await;
        assert!(router.is_paused("r1").await);
        expect_delayed_resume(&router, h.id, 250).await;
    }

    #[tokio::test(start_paused = true)]
    async fn auto_replay_resume_is_cancelled_when_condition_returns() {
        let (router, h, _peer) = playing_scene_with_fullscreen_pause(250).await;
        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_FULLSCREEN)
            .await;
        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED)
            .await;
        tokio::time::advance(Duration::from_millis(100)).await;
        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_FULLSCREEN)
            .await;
        assert!(router.inner.lock().await.displays[&h.id]
            .auto_replay
            .next_deadline()
            .is_none());

        tokio::time::advance(Duration::from_millis(250)).await;
        assert!(router.is_paused("r1").await);

        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED)
            .await;
        expect_delayed_resume(&router, h.id, 250).await;
    }

    #[tokio::test]
    async fn auto_replay_pause_reapplies_after_immediate_resume() {
        let (router, h, _peer) = playing_scene_with_fullscreen_pause(0).await;

        // Pause, resume, then immediately re-enter fullscreen.
        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_FULLSCREEN)
            .await;
        assert!(router.is_paused("r1").await);
        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED)
            .await;
        assert!(!router.is_paused("r1").await);
        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_FULLSCREEN)
            .await;
        assert!(router.is_paused("r1").await);
    }

    #[test]
    fn renderer_resume_retry_delay_increases_and_caps() {
        assert_eq!(resume_retry_delay(1), Duration::from_millis(100));
        assert_eq!(resume_retry_delay(2), Duration::from_secs(2));
        assert_eq!(resume_retry_delay(3), Duration::from_secs(5));
        assert_eq!(resume_retry_delay(4), Duration::from_secs(10));
        assert_eq!(resume_retry_delay(32), RESUME_RETRY_MAX);
    }

    async fn resume_failures(router: &Router) -> Option<u32> {
        router
            .inner
            .lock()
            .await
            .resume_retries
            .get("r1")
            .map(|retry| retry.failures)
    }

    async fn expect_first_resume_retry(router: &Router, expected: Option<u32>) {
        assert_eq!(resume_failures(router).await, Some(1));
        tokio::time::sleep(RESUME_RETRY_INITIAL).await;
        // The socket write runs on a blocking thread even when Tokio time is paused.
        tokio::time::timeout(Duration::from_secs(1), async {
            while resume_failures(router).await != expected {
                tokio::time::sleep(Duration::from_millis(1)).await;
            }
        })
        .await
        .expect("first resume retry did not reach the expected state");
    }

    #[tokio::test(start_paused = true)]
    async fn renderer_resume_failures_increase_retry_count() {
        let (router, h, peer) = playing_scene_with_fullscreen_pause(0).await;
        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_FULLSCREEN)
            .await;
        assert!(router.is_paused("r1").await);
        assert_eq!(resume_failures(&router).await, None);
        drop(peer);
        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED)
            .await;
        expect_first_resume_retry(&router, Some(2)).await;
    }

    #[tokio::test(start_paused = true)]
    async fn renderer_resume_retry_clears_after_success() {
        let (router, _display, peer) = playing_scene_with_fullscreen_pause(0).await;
        // Distinguish the retry from the Play sent when the display registered.
        let fade_ms = 123;
        router
            .schedule_resume_retry("r1", ResumeControl::Play { fade_ms })
            .await;
        expect_first_resume_retry(&router, None).await;
        peer.set_nonblocking(true).unwrap();
        loop {
            let (message, _) = crate::wallframe::ipc::uds::recv_control(&peer)
                .expect("missing retried Play command");
            if matches!(message, ControlMsg::Play { transition } if transition.fade_ms == fade_ms) {
                break;
            }
        }
    }

    #[tokio::test(start_paused = true)]
    async fn renderer_resume_retry_is_cancelled_by_pause() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let (r, _peer) = RendererHandle::test_stub_with_peer("r1", "scene");
        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r).await;
        let _display = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;

        router
            .schedule_resume_retry("r1", ResumeControl::Play { fade_ms: 0 })
            .await;
        router.set_manual_pause(true).await;
        assert!(!router.inner.lock().await.resume_retries.contains_key("r1"));

        tokio::time::advance(RESUME_RETRY_INITIAL).await;
        for _ in 0..10 {
            tokio::task::yield_now().await;
        }
        assert!(router.is_paused("r1").await);
        assert!(!router.inner.lock().await.resume_retries.contains_key("r1"));
    }

    #[tokio::test]
    async fn auto_replay_none_action_is_inert() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        router.attach_settings(
            settings_with_auto_replay(auto_replay(&[(
                AutoCondition::Fullscreen,
                AutoAction::None,
            )]))
            .await,
        );
        let r = RendererHandle::test_stub("r1", "scene");
        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r.clone()).await;
        let h = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;

        router
            .update_display_window_state(h.id, ar::FLAG_NON_MINIMIZED | ar::FLAG_FULLSCREEN)
            .await;
        assert!(!router.is_paused("r1").await);
    }

    #[tokio::test]
    async fn update_display_metrics_zero_dim_ignored() {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let r = RendererHandle::test_stub("r1", "scene");
        r.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(r.clone()).await;
        router.register_renderer(r.clone()).await;

        let mut h = router.register_display(reg("HDMI-A-1", 1920, 1080)).await;
        let _ = last_composition_config(&mut h.rx);

        // Zero dim → drop on the floor; field stays at 1920x1080.
        router
            .set_display_metrics(
                h.id,
                DisplayMetrics {
                    width: 0,
                    height: 720,
                    refresh_mhz: 60_000,
                },
            )
            .await;
        router
            .set_display_metrics(
                h.id,
                DisplayMetrics {
                    width: 1280,
                    height: 0,
                    refresh_mhz: 60_000,
                },
            )
            .await;
        assert!(last_composition_config(&mut h.rx).is_none());
        let snap = router.snapshot_display(h.id).await.unwrap();
        assert_eq!((snap.width, snap.height), (1920, 1080));
    }
}
