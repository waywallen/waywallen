use std::collections::{BTreeMap, HashMap};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::{Duration, SystemTime};

use anyhow::{anyhow, Context, Result};
use base64::Engine;
use futures_util::StreamExt;
use sha2::{Digest, Sha256};
use tokio::io::AsyncWriteExt;
use tokio::sync::{mpsc, watch};
use tokio::task::JoinHandle;
use tokio::time::Instant;
use zbus::fdo::{DBusProxy, PropertiesProxy};
use zbus::zvariant::OwnedValue;

use crate::tasks::TaskKind;
use crate::wallframe::ipc::proto::{MediaControl, MprisTimeline};
use crate::wallframe::renderer_manager::{
    MprisSnapshot, RendererEventKind, RendererId, RendererSubscriptionSnapshot,
};
use crate::DaemonContext;

const MPRIS_PREFIX: &str = "org.mpris.MediaPlayer2.";
const MPRIS_PATH: &str = "/org/mpris/MediaPlayer2";
const MPRIS_PLAYER_IFACE: &str = "org.mpris.MediaPlayer2.Player";

const STATE_STOPPED: u32 = 0;
const STATE_PLAYING: u32 = 1;
const STATE_PAUSED: u32 = 2;
const LOG_TEXT_MAX_CHARS: usize = 80;
const MAX_ART_BYTES: u64 = 8 * 1024 * 1024;
const MAX_ART_CACHE_BYTES: u64 = 64 * 1024 * 1024;
const MAX_DATA_URI_BYTES: usize = 12 * 1024 * 1024;
const MAX_ART_DOWNLOADS: usize = 2;
const MAX_ART_FAILURES: usize = 128;
const ART_FAILURE_TTL: Duration = Duration::from_secs(30);
const MAX_ART_URI_BYTES: usize = 4096;

#[derive(Debug, Clone, PartialEq)]
struct TimelineAnchor {
    position_us: Option<i64>,
    duration_us: Option<i64>,
    rate: f64,
    sampled_at: Instant,
}

impl TimelineAnchor {
    fn snapshot(&self, state: u32, now: Instant) -> MprisTimeline {
        let position_us = self.position_us.map(|position| {
            let elapsed = if state == STATE_PLAYING {
                now.saturating_duration_since(self.sampled_at).as_secs_f64() * self.rate
            } else {
                0.0
            };
            let position = (position as f64 + elapsed * 1_000_000.0).max(0.0) as i64;
            self.duration_us
                .map_or(position, |duration| position.min(duration))
        });
        MprisTimeline {
            position_us: position_us.unwrap_or(-1),
            duration_us: self.duration_us.unwrap_or(-1),
            rate: self.rate,
        }
    }
}

#[derive(Debug, Clone, Default, PartialEq)]
struct PlayerSnapshot {
    owner: String,
    controls: PlayerControls,
    media: MprisSnapshot,
    timeline: Option<TimelineAnchor>,
    track_id: String,
}

impl PlayerSnapshot {
    fn timeline_at(&self, now: Instant) -> MprisTimeline {
        self.timeline.as_ref().map_or(
            MprisTimeline {
                position_us: -1,
                duration_us: -1,
                rate: 1.0,
            },
            |timeline| timeline.snapshot(self.media.state, now),
        )
    }
}

#[derive(Debug, Clone, Default, PartialEq)]
struct PlayerControls {
    can_control: bool,
    can_pause: bool,
    can_go_previous: bool,
    can_go_next: bool,
}

impl PlayerControls {
    fn method(&self, action: MediaControl) -> Option<&'static str> {
        if !self.can_control {
            return None;
        }
        match action {
            MediaControl::PlayPause if self.can_pause => Some("PlayPause"),
            MediaControl::Previous if self.can_go_previous => Some("Previous"),
            MediaControl::Next if self.can_go_next => Some("Next"),
            _ => None,
        }
    }
}

enum PlayerMsg {
    Snapshot {
        name: String,
        snapshot: PlayerSnapshot,
    },
    Gone {
        name: String,
        owner: String,
    },
    ArtReady {
        key: String,
        request_id: u64,
        success: bool,
    },
}

struct PlayerTask {
    owner: String,
    handle: JoinHandle<()>,
}

struct ArtDownload {
    request_id: u64,
    handle: JoinHandle<()>,
}

/// Resolves MPRIS artwork into local files. The coordinator retains the raw
/// URI in player snapshots; only outgoing renderer snapshots are rewritten.
struct ArtCache {
    dir: PathBuf,
    client: Option<reqwest::Client>,
    in_flight: HashMap<String, ArtDownload>,
    failed: HashMap<String, Instant>,
    next_request_id: u64,
}

impl ArtCache {
    async fn new(dir: PathBuf) -> Self {
        if let Err(error) = tokio::fs::create_dir_all(&dir).await {
            log::warn!("mpris art cache unavailable at {}: {error}", dir.display());
        } else {
            if let Err(error) = cleanup_partial_art_files(&dir).await {
                log::warn!("mpris partial art cleanup failed: {error:#}");
            }
            if let Err(error) = cleanup_art_cache(&dir).await {
                log::warn!("mpris art cache cleanup failed: {error:#}");
            }
        }
        Self {
            dir,
            client: build_art_client()
                .inspect_err(|error| log::warn!("mpris artwork client unavailable: {error:#}"))
                .ok(),
            in_flight: HashMap::new(),
            failed: HashMap::new(),
            next_request_id: 0,
        }
    }

    async fn prepare_snapshot(
        &mut self,
        raw: &MprisSnapshot,
        tx: &mpsc::Sender<PlayerMsg>,
    ) -> MprisSnapshot {
        let mut snapshot = raw.clone();
        snapshot.art_url = self.resolve(&raw.art_url, true, tx).await;
        snapshot.previous_art_url = self.resolve(&raw.previous_art_url, false, tx).await;
        snapshot
    }

    async fn resolve(
        &mut self,
        raw: &str,
        fetch_remote: bool,
        tx: &mpsc::Sender<PlayerMsg>,
    ) -> String {
        if raw.is_empty() || raw.starts_with('/') {
            return raw.to_string();
        }
        if !is_cacheable_art_uri(raw) {
            return String::new();
        }
        let key = art_key(raw);
        let path = self.path_for_key(&key);
        if is_regular_file(&path) {
            self.failed.remove(&key);
            touch(&path);
            return path.to_string_lossy().into_owned();
        }
        if is_data_image_uri(raw) {
            return self.materialize_data(raw, key, path).await;
        }
        if !fetch_remote || self.in_flight.contains_key(&key) || !self.retry_ready(&key) {
            return String::new();
        }
        if self.in_flight.len() >= MAX_ART_DOWNLOADS {
            self.cancel_oldest().await;
        }
        let request_id = self.next_request_id;
        self.next_request_id = self.next_request_id.wrapping_add(1);
        let client = self.client.clone();
        let task_uri = raw.to_string();
        let task_key = key.clone();
        let dir = self.dir.clone();
        let task_path = path;
        let task_tx = tx.clone();
        let handle = tokio::spawn(async move {
            let success = match materialize_art(&task_uri, client.as_ref(), &dir, &task_path).await
            {
                Ok(()) => true,
                Err(error) => {
                    log::warn!("mpris artwork {task_key} failed: {error:#}");
                    false
                }
            };
            let _ = task_tx
                .send(PlayerMsg::ArtReady {
                    key: task_key,
                    request_id,
                    success,
                })
                .await;
        });
        self.in_flight
            .insert(key, ArtDownload { request_id, handle });
        String::new()
    }

    async fn materialize_data(&mut self, uri: &str, key: String, path: PathBuf) -> String {
        if !self.retry_ready(&key) {
            return String::new();
        }
        match materialize_art(uri, None, &self.dir, &path).await {
            Ok(()) => {
                self.failed.remove(&key);
                path.to_string_lossy().into_owned()
            }
            Err(error) => {
                log::warn!("mpris artwork {key} failed: {error:#}");
                self.remember_failure(key);
                String::new()
            }
        }
    }

    async fn cancel_oldest(&mut self) {
        let Some(key) = self
            .in_flight
            .iter()
            .min_by_key(|(_, download)| download.request_id)
            .map(|(key, _)| key.clone())
        else {
            return;
        };
        let download = self.in_flight.remove(&key).unwrap();
        log::debug!("canceling oldest MPRIS artwork download {key}");
        download.handle.abort();
        let _ = download.handle.await;
    }

    fn finished(&mut self, key: &str, request_id: u64, success: bool) -> bool {
        if self
            .in_flight
            .get(key)
            .is_none_or(|download| download.request_id != request_id)
        {
            return false;
        }
        self.in_flight.remove(key);
        if success {
            self.failed.remove(key);
        } else {
            self.remember_failure(key.to_string());
        }
        true
    }

    fn retry_ready(&mut self, key: &str) -> bool {
        let Some(retry_at) = self.failed.get(key).copied() else {
            return true;
        };
        if retry_at > Instant::now() {
            return false;
        }
        self.failed.remove(key);
        true
    }

    fn remember_failure(&mut self, key: String) {
        if !self.failed.contains_key(&key) && self.failed.len() >= MAX_ART_FAILURES {
            if let Some(oldest) = self
                .failed
                .iter()
                .min_by_key(|(_, retry_at)| **retry_at)
                .map(|(key, _)| key.clone())
            {
                self.failed.remove(&oldest);
            }
        }
        self.failed.insert(key, Instant::now() + ART_FAILURE_TTL);
    }

    fn path_for_key(&self, key: &str) -> PathBuf {
        self.dir.join(format!("{key}.img"))
    }
}

pub fn spawn(app: Arc<DaemonContext>) {
    let task_app = app.clone();
    app.tasks
        .spawn_async(TaskKind::Service, "service/mpris", async move {
            run(task_app).await
        });
}

async fn run(app: Arc<DaemonContext>) -> Result<()> {
    let conn = match zbus::Connection::session().await {
        Ok(conn) => conn,
        Err(e) => {
            log::warn!("cannot connect to D-Bus session bus: {e}");
            return Ok(());
        }
    };
    log::debug!("connected to D-Bus session bus");
    let dbus = match DBusProxy::new(&conn).await {
        Ok(proxy) => proxy,
        Err(e) => {
            log::warn!("org.freedesktop.DBus proxy unavailable: {e}");
            return Ok(());
        }
    };
    let mut name_stream = match dbus.receive_name_owner_changed().await {
        Ok(stream) => stream,
        Err(e) => {
            log::warn!("NameOwnerChanged subscription failed: {e}");
            return Ok(());
        }
    };

    let Some(mut controls) = app.renderer_manager.take_media_controls() else {
        return Err(anyhow!("MPRIS control receiver already taken"));
    };
    let mut control_calls = tokio::task::JoinSet::new();
    let (tx, mut rx) = mpsc::channel::<PlayerMsg>(64);
    let mut shutdown = app.shutdown_subscribe();
    let mut subscriptions = app.renderer_manager.subscribe_subscriptions();
    let mut tasks: BTreeMap<String, PlayerTask> = BTreeMap::new();
    let mut players: BTreeMap<String, PlayerSnapshot> = BTreeMap::new();
    let mut current = SelectedPlayer::new();
    let mut art_cache = ArtCache::new(crate::settings::mpris_art_cache_dir()).await;
    let mut known_subscribers = BTreeMap::new();
    let mut discovered = 0usize;

    match dbus.list_names().await {
        Ok(names) => {
            for name in names {
                let name = name.as_str().to_string();
                if is_mpris_name(&name) {
                    let Ok(owner) = dbus.get_name_owner(name.as_str().try_into()?).await else {
                        continue;
                    };
                    discovered += 1;
                    spawn_player_watch(
                        &mut tasks,
                        conn.clone(),
                        name,
                        owner.to_string(),
                        tx.clone(),
                        app.shutdown_subscribe(),
                    );
                }
            }
        }
        Err(e) => log::warn!("ListNames failed: {e}"),
    }
    log::debug!("discovered {discovered} existing MPRIS player(s)");
    let initial_subscribers = {
        let snapshot = subscriptions.borrow_and_update();
        mpris_subscribers(&snapshot)
    };
    let initial_targets = updated_subscribers(&known_subscribers, &initial_subscribers);
    known_subscribers = initial_subscribers;
    if !initial_targets.is_empty() {
        publish_to_renderers(
            &app,
            &mut art_cache,
            &current.snapshot,
            &initial_targets,
            "subscription",
            &tx,
        )
        .await;
    }

    loop {
        tokio::select! {
            changed = shutdown.changed() => {
                if changed.is_err() || *shutdown.borrow() {
                    break;
                }
            }
            _ = control_calls.join_next(), if !control_calls.is_empty() => {}
            Some(request) = controls.recv(), if control_calls.is_empty() => {
                let Some(method) = current.control_method(request.action, request.received_at) else {
                    continue;
                };
                let owner = current.snapshot.owner.clone();
                let manager = app.renderer_manager.clone();
                let connection = conn.clone();
                control_calls.spawn(async move {
                    let Some(handle) = manager.get(&request.renderer_id).await else { return };
                    if handle.process_generation != request.process_generation {
                        return;
                    }
                    if let Err(error) = send_media_control(&connection, &owner, method).await {
                        log::debug!("MPRIS {method} on {owner} failed: {error:#}");
                    }
                });
            }
            msg = rx.recv() => {
                let Some(msg) = msg else { break; };
                let mut refresh_art = false;
                match msg {
                    PlayerMsg::Snapshot { name, snapshot } => {
                        if !tasks.get(&name).is_some_and(|task| task.owner == snapshot.owner) {
                            continue;
                        }
                        log::trace!("snapshot from {name}: {}", snapshot_debug(&snapshot.media));
                        players.insert(name, snapshot);
                    }
                    PlayerMsg::Gone { name, owner } => {
                        if !tasks.get(&name).is_some_and(|task| task.owner == owner) {
                            continue;
                        }
                        log::debug!("player gone: {name}");
                        players.remove(&name);
                        if let Some(task) = tasks.remove(&name) {
                            stop_player_task(task).await;
                        }
                    }
                    PlayerMsg::ArtReady {
                        key,
                        request_id,
                        success,
                    } => {
                        let accepted = art_cache.finished(&key, request_id, success);
                        let completed_current = is_cacheable_art_uri(&current.snapshot.media.art_url)
                            && art_key(&current.snapshot.media.art_url) == key;
                        refresh_art = accepted && (success || !completed_current);
                    }
                }
                if current.select(&players) || (refresh_art && !known_subscribers.is_empty()) {
                    publish_current_snapshot(
                        &app,
                        &mut subscriptions,
                        &mut known_subscribers,
                        &current.snapshot,
                        &mut art_cache,
                        &tx,
                    ).await;
                }
            }
            signal = name_stream.next() => {
                let Some(signal) = signal else { break; };
                match signal.args() {
                    Ok(args) => {
                        let name = args.name.as_str().to_string();
                        if !is_mpris_name(&name) {
                            continue;
                        }
                        let owner = args.new_owner.as_ref().map(|owner| owner.to_string());
                        if tasks.get(&name).map(|t| &t.owner) == owner.as_ref() {
                            continue;
                        }
                        if let Some(task) = tasks.remove(&name) {
                            stop_player_task(task).await;
                        }
                        players.remove(&name);
                        if let Some(owner) = owner {
                            spawn_player_watch(
                                &mut tasks,
                                conn.clone(),
                                name,
                                owner,
                                tx.clone(),
                                app.shutdown_subscribe(),
                            );
                        }
                        if current.select(&players) {
                            publish_current_snapshot(
                                &app,
                                &mut subscriptions,
                                &mut known_subscribers,
                                &current.snapshot,
                                &mut art_cache,
                                &tx,
                            ).await;
                        }
                    }
                    Err(e) => log::warn!("bad NameOwnerChanged signal: {e}"),
                }
            }
            changed = subscriptions.changed() => {
                if changed.is_err() {
                    break;
                }
                let next_subscribers = {
                    let snapshot = subscriptions.borrow_and_update();
                    mpris_subscribers(&snapshot)
                };
                let targets = updated_subscribers(&known_subscribers, &next_subscribers);
                known_subscribers = next_subscribers;
                if !targets.is_empty() {
                    publish_to_renderers(&app, &mut art_cache, &current.snapshot, &targets, "subscription", &tx).await;
                }
            }
        }
    }

    for (_, task) in tasks {
        stop_player_task(task).await;
    }
    Ok(())
}

async fn stop_player_task(task: PlayerTask) {
    task.handle.abort();
    let _ = task.handle.await;
}

async fn send_media_control(conn: &zbus::Connection, owner: &str, method: &str) -> Result<()> {
    // Address the unique owner so a restart cannot redirect a queued action.
    let call = conn.call_method(
        Some(owner),
        MPRIS_PATH,
        Some(MPRIS_PLAYER_IFACE),
        method,
        &(),
    );
    tokio::time::timeout(Duration::from_secs(1), call).await??;
    Ok(())
}

fn spawn_player_watch(
    tasks: &mut BTreeMap<String, PlayerTask>,
    conn: zbus::Connection,
    name: String,
    owner: String,
    tx: mpsc::Sender<PlayerMsg>,
    shutdown: watch::Receiver<bool>,
) {
    if tasks.contains_key(&name) {
        log::debug!("player watch already running for {name}");
        return;
    }
    log::debug!("spawning player watch for {name}");
    let task_name = name.clone();
    let task_owner = owner.clone();
    let handle = tokio::spawn(async move {
        watch_player(conn, &task_name, &task_owner, &tx, shutdown).await;
        let _ = tx
            .send(PlayerMsg::Gone {
                name: task_name,
                owner: task_owner,
            })
            .await;
    });
    tasks.insert(name, PlayerTask { owner, handle });
}

async fn watch_player(
    conn: zbus::Connection,
    name: &str,
    owner: &str,
    tx: &mpsc::Sender<PlayerMsg>,
    mut shutdown: watch::Receiver<bool>,
) {
    let props_builder = match PropertiesProxy::builder(&conn).destination(owner) {
        Ok(builder) => builder,
        Err(e) => {
            log::warn!("properties proxy destination failed for {name}: {e}");
            return;
        }
    };
    let props_builder = match props_builder.path(MPRIS_PATH) {
        Ok(builder) => builder,
        Err(e) => {
            log::warn!("properties proxy path failed for {name}: {e}");
            return;
        }
    };
    let props = match props_builder
        .cache_properties(zbus::proxy::CacheProperties::No)
        .build()
        .await
    {
        Ok(proxy) => proxy,
        Err(e) => {
            log::warn!("properties proxy unavailable for {name}: {e}");
            return;
        }
    };
    let mut changes = match props.receive_properties_changed().await {
        Ok(stream) => stream,
        Err(e) => {
            log::warn!("PropertiesChanged subscription failed for {name}: {e}");
            return;
        }
    };

    let player: zbus::Proxy<'_> = match zbus::proxy::Builder::new(&conn)
        .destination(owner)
        .and_then(|builder| builder.path(MPRIS_PATH))
        .and_then(|builder| builder.interface(MPRIS_PLAYER_IFACE))
    {
        Ok(builder) => match builder
            .cache_properties(zbus::proxy::CacheProperties::No)
            .build()
            .await
        {
            Ok(proxy) => proxy,
            Err(error) => {
                log::warn!("player proxy unavailable for {name}: {error}");
                return;
            }
        },
        Err(error) => {
            log::warn!("player proxy failed for {name}: {error}");
            return;
        }
    };
    let mut seeks = match player.receive_signal("Seeked").await {
        Ok(stream) => stream,
        Err(error) => {
            log::warn!("Seeked subscription failed for {name}: {error}");
            return;
        }
    };

    log::debug!("watching player {name}");
    let mut last_art_url = String::new();
    let mut previous_art_url = String::new();
    let mut last_snapshot = None;
    match read_player_snapshot(&props, None, None, &mut last_art_url, &mut previous_art_url).await {
        Ok(snapshot) => {
            log::trace!(
                "initial snapshot for {name}: {}",
                snapshot_debug(&snapshot.media)
            );
            last_snapshot = Some(snapshot.clone());
            let _ = tx
                .send(PlayerMsg::Snapshot {
                    name: name.to_owned(),
                    snapshot,
                })
                .await;
        }
        Err(error) => log::warn!("initial snapshot failed for {name}: {error:#}"),
    }

    loop {
        tokio::select! {
            changed = shutdown.changed() => {
                if changed.is_err() || *shutdown.borrow() {
                    break;
                }
            }
            signal = changes.next() => {
                let Some(signal) = signal else { break; };
                let args = match signal.args() {
                    Ok(args) => args,
                    Err(error) => {
                        log::warn!("bad PropertiesChanged signal for {name}: {error}");
                        continue;
                    }
                };
                if args.interface_name.as_str() != MPRIS_PLAYER_IFACE {
                    continue;
                }
                let media_changed = args.changed_properties.keys()
                    .any(|name| player_snapshot_property(name))
                    || args.invalidated_properties.iter()
                        .any(|name| player_snapshot_property(name));
                if !media_changed {
                    continue;
                }
                log::trace!("PropertiesChanged for {name}");
                match read_player_snapshot(&props, last_snapshot.as_ref(), None, &mut last_art_url, &mut previous_art_url).await {
                    Ok(snapshot) => {
                        log::trace!(
                            "updated snapshot for {name}: {}",
                            snapshot_debug(&snapshot.media)
                        );
                        last_snapshot = Some(snapshot.clone());
                        let _ = tx.send(PlayerMsg::Snapshot {
                            name: name.to_owned(),
                            snapshot,
                        }).await;
                    }
                    Err(error) => {
                        log::warn!("snapshot refresh failed for {name}, keeping last snapshot: {error:#}");
                    }
                }
            }
            signal = seeks.next() => {
                let Some(signal) = signal else { break; };
                let position = match signal.body().deserialize::<(i64,)>() {
                    Ok((position,)) if position >= 0 => position,
                    _ => {
                        log::warn!("bad Seeked signal for {name}");
                        continue;
                    }
                };
                let seek = (position, Instant::now());
                match read_player_snapshot(&props, last_snapshot.as_ref(), Some(seek), &mut last_art_url, &mut previous_art_url).await {
                    Ok(snapshot) => {
                        last_snapshot = Some(snapshot.clone());
                        let _ = tx.send(PlayerMsg::Snapshot {
                            name: name.to_owned(),
                            snapshot,
                        }).await;
                    }
                    Err(error) => log::warn!("Seeked refresh failed for {name}, keeping last snapshot: {error:#}"),
                }
            }
        }
    }
}

async fn read_player_snapshot(
    props: &PropertiesProxy<'_>,
    previous: Option<&PlayerSnapshot>,
    seek: Option<(i64, Instant)>,
    last_art_url: &mut String,
    previous_art_url: &mut String,
) -> Result<PlayerSnapshot> {
    // A separate Proxy cache can lag behind PropertiesChanged notifications.
    // GetAll reads one complete snapshot without that cache or split reads.
    let properties = props
        .get_all(Some(MPRIS_PLAYER_IFACE.try_into()?).into())
        .await
        .context("read player properties")?;
    player_snapshot_from_properties(
        props.inner().destination().as_str(),
        properties,
        previous,
        seek,
        last_art_url,
        previous_art_url,
    )
}

fn player_snapshot_property(name: &str) -> bool {
    matches!(
        name,
        "PlaybackStatus"
            | "Metadata"
            | "Rate"
            | "Position"
            | "CanControl"
            | "CanPause"
            | "CanGoNext"
            | "CanGoPrevious"
    )
}

fn player_snapshot_from_properties(
    owner: &str,
    mut properties: HashMap<String, OwnedValue>,
    previous: Option<&PlayerSnapshot>,
    seek: Option<(i64, Instant)>,
    last_art_url: &mut String,
    previous_art_url: &mut String,
) -> Result<PlayerSnapshot> {
    let status = properties
        .remove("PlaybackStatus")
        .ok_or_else(|| anyhow!("missing PlaybackStatus"))?;
    let status = String::try_from(status).context("decode PlaybackStatus")?;
    let state = playback_state_from_status(&status).ok_or_else(|| {
        anyhow!(
            "unsupported PlaybackStatus {:?}",
            truncate_log_text(&status)
        )
    })?;
    let metadata = properties
        .remove("Metadata")
        .ok_or_else(|| anyhow!("missing Metadata"))?;
    let metadata = HashMap::<String, OwnedValue>::try_from(metadata).context("decode Metadata")?;

    let now = Instant::now();
    let track_id = metadata
        .get("mpris:trackid")
        .and_then(|value| value.try_clone().ok())
        .and_then(|value| zbus::zvariant::OwnedObjectPath::try_from(value).ok())
        .map(|path| path.to_string())
        .unwrap_or_default();
    let previous =
        previous.filter(|previous| !track_id.is_empty() && previous.track_id == track_id);
    let rate = properties
        .get("Rate")
        .and_then(|value| f64::try_from(value).ok())
        .filter(|rate| rate.is_finite() && *rate != 0.0)
        .unwrap_or(1.0);
    let duration_us = metadata
        .get("mpris:length")
        .and_then(|value| i64::try_from(value).ok())
        .filter(|duration| *duration > 0);
    let position_us = properties
        .get("Position")
        .and_then(|value| i64::try_from(value).ok())
        .filter(|position| *position >= 0);
    let (position_us, sampled_at) = if let Some(position) = position_us {
        (Some(position), now)
    } else if let Some((position, sampled_at)) = seek {
        (Some(position), sampled_at)
    } else {
        (
            previous.and_then(|previous| {
                let position = previous.timeline_at(now).position_us;
                (position >= 0).then_some(position)
            }),
            now,
        )
    };
    let timeline = (state != STATE_STOPPED && (position_us.is_some() || duration_us.is_some()))
        .then_some(TimelineAnchor {
            position_us,
            duration_us,
            rate,
            sampled_at,
        });

    let art_url = normalize_metadata_art_url(&metadata_string(&metadata, "mpris:artUrl"));
    if art_url != *last_art_url {
        if !last_art_url.is_empty() {
            *previous_art_url = last_art_url.clone();
        }
        *last_art_url = art_url.clone();
    }

    let capability = |key: &str| {
        properties
            .get(key)
            .and_then(|v| bool::try_from(v).ok())
            .unwrap_or(false)
    };
    Ok(PlayerSnapshot {
        owner: owner.to_owned(),
        controls: PlayerControls {
            can_control: capability("CanControl"),
            can_pause: capability("CanPause"),
            can_go_previous: capability("CanGoPrevious"),
            can_go_next: capability("CanGoNext"),
        },
        timeline,
        track_id,
        media: MprisSnapshot {
            state,
            title: metadata_string(&metadata, "xesam:title"),
            artist: metadata_string_list(&metadata, "xesam:artist"),
            album: metadata_string(&metadata, "xesam:album"),
            album_artist: metadata_string_list(&metadata, "xesam:albumArtist"),
            art_url,
            previous_art_url: previous_art_url.clone(),
        },
    })
}

#[derive(Debug, Clone, Default)]
struct PlayerActivity {
    owner: String,
    last_state: u32,
    last_played_seq: u64,
}

struct SelectedPlayer {
    name: Option<String>,
    snapshot: PlayerSnapshot,
    since: std::time::Instant,
    activity: HashMap<String, PlayerActivity>,
    next_seq: u64,
}

impl SelectedPlayer {
    fn new() -> Self {
        Self {
            name: None,
            snapshot: PlayerSnapshot::default(),
            since: std::time::Instant::now(),
            activity: HashMap::new(),
            next_seq: 0,
        }
    }

    fn bump_seq(&mut self) -> u64 {
        self.next_seq = self.next_seq.saturating_add(1);
        self.next_seq
    }

    fn select(&mut self, players: &BTreeMap<String, PlayerSnapshot>) -> bool {
        self.activity.retain(|name, _| players.contains_key(name));
        let mut playing_seq = None;
        for (name, snapshot) in players {
            let state = snapshot.media.state;
            let entered_playing = match self.activity.get(name) {
                Some(entry) if entry.owner == snapshot.owner => {
                    entry.last_state != STATE_PLAYING && state == STATE_PLAYING
                }
                _ => state == STATE_PLAYING,
            };
            let seq = entered_playing.then(|| *playing_seq.get_or_insert_with(|| self.bump_seq()));
            let entry = self.activity.entry(name.clone()).or_default();
            if entry.owner != snapshot.owner {
                entry.owner = snapshot.owner.clone();
                entry.last_played_seq = 0;
            }
            entry.last_state = state;
            if let Some(seq) = seq {
                entry.last_played_seq = seq;
            }
        }

        let current_name = self.name.as_deref();
        let next = players
            .iter()
            .max_by_key(|(name, snapshot)| {
                let tier = if snapshot.media.state == STATE_PLAYING {
                    2u8
                } else if snapshot_has_media(&snapshot.media) {
                    1u8
                } else {
                    0u8
                };
                let last_played_seq = self
                    .activity
                    .get(name.as_str())
                    .map_or(0, |entry| entry.last_played_seq);
                let is_current = current_name == Some(name.as_str());
                (
                    tier,
                    last_played_seq,
                    is_current,
                    std::cmp::Reverse(name.as_str()),
                )
            })
            .map(|(name, snapshot)| (name.clone(), snapshot.clone()));

        let (next_name, next_snapshot) = match next {
            Some((name, snapshot)) => {
                if snapshot.media.state == STATE_PLAYING {
                    let current_seq = self
                        .activity
                        .get(&name)
                        .map_or(0, |entry| entry.last_played_seq);
                    if self.name.as_deref() != Some(name.as_str()) || current_seq < self.next_seq {
                        let seq = self.bump_seq();
                        if let Some(entry) = self.activity.get_mut(&name) {
                            entry.last_played_seq = seq;
                        }
                    }
                }
                (Some(name), snapshot)
            }
            None => (None, PlayerSnapshot::default()),
        };

        self.name = next_name;
        if self.snapshot == next_snapshot {
            return false;
        }
        if self.snapshot.owner != next_snapshot.owner {
            self.since = std::time::Instant::now();
        }
        self.snapshot = next_snapshot;
        true
    }

    fn control_method(
        &self,
        action: MediaControl,
        received_at: std::time::Instant,
    ) -> Option<&'static str> {
        // Never retarget a request queued behind another player's call.
        if received_at < self.since || received_at.elapsed() > Duration::from_secs(1) {
            return None;
        }
        self.snapshot.controls.method(action)
    }
}

fn snapshot_has_media(s: &MprisSnapshot) -> bool {
    !s.title.is_empty()
        || !s.artist.is_empty()
        || !s.album.is_empty()
        || !s.album_artist.is_empty()
        || !s.art_url.is_empty()
}

type MprisSubscribers = BTreeMap<RendererId, (Option<u64>, Option<u64>)>;

fn mpris_subscribers(snapshot: &RendererSubscriptionSnapshot) -> MprisSubscribers {
    let mut subscribers = MprisSubscribers::new();
    for (id, generation) in
        snapshot.subscribers_with_membership_generation(RendererEventKind::Mpris)
    {
        subscribers.entry(id).or_default().0 = Some(generation);
    }
    for (id, generation) in
        snapshot.subscribers_with_membership_generation(RendererEventKind::MprisV2)
    {
        subscribers.entry(id).or_default().1 = Some(generation);
    }
    subscribers
}

fn updated_subscribers<T: PartialEq>(
    previous: &BTreeMap<RendererId, T>,
    current: &BTreeMap<RendererId, T>,
) -> Vec<RendererId> {
    current
        .iter()
        .filter_map(|(id, revision)| (previous.get(id) != Some(revision)).then(|| id.clone()))
        .collect()
}

async fn publish_current_snapshot(
    app: &DaemonContext,
    subscriptions: &mut watch::Receiver<RendererSubscriptionSnapshot>,
    known_subscribers: &mut MprisSubscribers,
    snapshot: &PlayerSnapshot,
    art_cache: &mut ArtCache,
    tx: &mpsc::Sender<PlayerMsg>,
) {
    let subscribers = {
        let snapshot = subscriptions.borrow_and_update();
        mpris_subscribers(&snapshot)
    };
    let targets: Vec<_> = subscribers.keys().cloned().collect();
    *known_subscribers = subscribers;
    publish_to_renderers(app, art_cache, snapshot, &targets, "state change", tx).await;
}

async fn publish_to_renderers(
    app: &DaemonContext,
    art_cache: &mut ArtCache,
    raw_snapshot: &PlayerSnapshot,
    ids: &[RendererId],
    reason: &str,
    tx: &mpsc::Sender<PlayerMsg>,
) {
    if ids.is_empty() {
        return;
    }
    let snapshot = art_cache.prepare_snapshot(&raw_snapshot.media, tx).await;
    log::debug!(
        "publishing {reason} snapshot to {} renderer(s): {}",
        ids.len(),
        snapshot_debug(&snapshot)
    );
    for id in ids {
        let result = if app
            .renderer_manager
            .subscription_snapshot()
            .wire_revision_for(id, RendererEventKind::MprisV2)
            .is_some()
        {
            app.renderer_manager
                .send_mpris_v2(
                    id,
                    snapshot.clone(),
                    raw_snapshot.timeline_at(Instant::now()),
                )
                .await
        } else {
            app.renderer_manager.send_mpris(id, snapshot.clone()).await
        };
        if let Err(e) = result {
            log::warn!("failed to send snapshot to renderer {id}: {e:#}");
        }
    }
}

fn is_mpris_name(name: &str) -> bool {
    name.starts_with(MPRIS_PREFIX) && name.len() > MPRIS_PREFIX.len()
}

fn playback_state_from_status(status: &str) -> Option<u32> {
    match status {
        "Playing" => Some(STATE_PLAYING),
        "Paused" => Some(STATE_PAUSED),
        "Stopped" => Some(STATE_STOPPED),
        _ => None,
    }
}

fn playback_state_label(state: u32) -> &'static str {
    match state {
        STATE_PLAYING => "Playing",
        STATE_PAUSED => "Paused",
        _ => "Stopped",
    }
}

fn snapshot_debug(snapshot: &MprisSnapshot) -> String {
    format!(
        "state={} title={:?} artist={:?} art={} previous_art={}",
        playback_state_label(snapshot.state),
        truncate_log_text(&snapshot.title),
        truncate_log_text(&snapshot.artist),
        art_url_summary(&snapshot.art_url),
        art_url_summary(&snapshot.previous_art_url),
    )
}

fn truncate_log_text(value: &str) -> String {
    let mut chars = value.chars();
    let mut truncated: String = chars.by_ref().take(LOG_TEXT_MAX_CHARS).collect();
    if chars.next().is_some() {
        truncated.push('…');
    }
    truncated
}

fn art_url_summary(value: &str) -> String {
    let kind = if value.is_empty() {
        return "none".to_string();
    } else if value.starts_with("data:") {
        "data"
    } else if value.starts_with('/') {
        "file"
    } else if value.contains("://") {
        "url"
    } else {
        "value"
    };
    format!("{kind}({} bytes)", value.len())
}

fn metadata_string(metadata: &HashMap<String, OwnedValue>, key: &str) -> String {
    metadata
        .get(key)
        .and_then(owned_value_string)
        .unwrap_or_default()
}

fn metadata_string_list(metadata: &HashMap<String, OwnedValue>, key: &str) -> String {
    metadata
        .get(key)
        .and_then(|v| {
            v.try_clone()
                .ok()
                .and_then(|v| Vec::<String>::try_from(v).ok())
                .map(|items| items.join(", "))
                .or_else(|| owned_value_string(v))
        })
        .unwrap_or_default()
}

fn owned_value_string(value: &OwnedValue) -> Option<String> {
    value
        .try_clone()
        .ok()
        .and_then(|value| String::try_from(value).ok())
}

fn normalize_art_url(raw: &str) -> String {
    let Some(rest) = raw.strip_prefix("file://") else {
        return raw.to_string();
    };
    let path = if let Some(after_localhost) = rest.strip_prefix("localhost/") {
        format!("/{after_localhost}")
    } else if rest.starts_with('/') {
        rest.to_string()
    } else {
        return raw.to_string();
    };
    percent_decode(&path).unwrap_or(path)
}

fn normalize_metadata_art_url(raw: &str) -> String {
    if is_data_image_uri(raw) {
        if raw.len() <= MAX_DATA_URI_BYTES {
            return raw.to_string();
        }
    } else if !is_data_uri(raw) && raw.len() <= MAX_ART_URI_BYTES {
        return normalize_art_url(raw);
    }

    log::debug!(
        "rejecting unsupported or oversized MPRIS artwork URI: {}",
        art_url_summary(raw)
    );
    String::new()
}

fn percent_decode(raw: &str) -> Option<String> {
    let bytes = raw.as_bytes();
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i] == b'%' {
            if i + 2 >= bytes.len() {
                return None;
            }
            let hi = hex_val(bytes[i + 1])?;
            let lo = hex_val(bytes[i + 2])?;
            out.push((hi << 4) | lo);
            i += 3;
        } else {
            out.push(bytes[i]);
            i += 1;
        }
    }
    String::from_utf8(out).ok()
}

fn hex_val(b: u8) -> Option<u8> {
    match b {
        b'0'..=b'9' => Some(b - b'0'),
        b'a'..=b'f' => Some(b - b'a' + 10),
        b'A'..=b'F' => Some(b - b'A' + 10),
        _ => None,
    }
}

fn is_cacheable_art_uri(raw: &str) -> bool {
    is_data_image_uri(raw)
        || reqwest::Url::parse(raw)
            .map(|url| matches!(url.scheme(), "http" | "https"))
            .unwrap_or(false)
}

fn is_data_image_uri(raw: &str) -> bool {
    raw.get(..11)
        .is_some_and(|prefix| prefix.eq_ignore_ascii_case("data:image/"))
}

fn is_data_uri(raw: &str) -> bool {
    raw.get(..5)
        .is_some_and(|prefix| prefix.eq_ignore_ascii_case("data:"))
}

fn art_key(uri: &str) -> String {
    let mut hasher = Sha256::new();
    hasher.update(uri.as_bytes());
    format!("{:x}", hasher.finalize())
}

fn is_regular_file(path: &Path) -> bool {
    std::fs::metadata(path)
        .map(|metadata| metadata.is_file())
        .unwrap_or(false)
}

fn touch(path: &Path) {
    let _ = std::fs::File::open(path)
        .and_then(|file| file.set_times(std::fs::FileTimes::new().set_modified(SystemTime::now())));
}

fn build_art_client() -> Result<reqwest::Client> {
    reqwest::Client::builder()
        .redirect(reqwest::redirect::Policy::limited(3))
        .connect_timeout(Duration::from_secs(5))
        .timeout(Duration::from_secs(15))
        .user_agent("waywallen-mpris-art/1")
        .build()
        .context("build MPRIS artwork client")
}

async fn materialize_art(
    uri: &str,
    client: Option<&reqwest::Client>,
    dir: &Path,
    path: &Path,
) -> Result<()> {
    let bytes = if is_data_uri(uri) {
        let uri = uri.to_string();
        tokio::task::spawn_blocking(move || decode_data_image(&uri))
            .await
            .context("join artwork decode task")??
    } else {
        download_art(
            client.ok_or_else(|| anyhow!("artwork HTTP client is unavailable"))?,
            uri,
        )
        .await?
    };
    write_art_file(dir, path, &bytes).await?;
    if let Err(error) = cleanup_art_cache(dir).await {
        log::warn!("mpris art cache cleanup failed: {error:#}");
    }
    Ok(())
}

async fn download_art(client: &reqwest::Client, uri: &str) -> Result<Vec<u8>> {
    let response = client
        .get(uri)
        .send()
        .await
        .context("request artwork")?
        .error_for_status()
        .context("artwork response")?;
    if let Some(length) = response.content_length() {
        if length > MAX_ART_BYTES {
            return Err(anyhow!("artwork exceeds {MAX_ART_BYTES} byte limit"));
        }
    }
    if let Some(content_type) = response.headers().get(reqwest::header::CONTENT_TYPE) {
        let content_type = content_type.to_str().unwrap_or_default();
        if !content_type.to_ascii_lowercase().starts_with("image/") {
            return Err(anyhow!("artwork content type is not an image"));
        }
    }
    let mut bytes = Vec::new();
    let mut stream = response.bytes_stream();
    while let Some(chunk) = stream.next().await {
        let chunk = chunk.context("read artwork response")?;
        if bytes.len().saturating_add(chunk.len()) > MAX_ART_BYTES as usize {
            return Err(anyhow!("artwork exceeds {MAX_ART_BYTES} byte limit"));
        }
        bytes.extend_from_slice(&chunk);
    }
    if bytes.is_empty() {
        return Err(anyhow!("artwork response is empty"));
    }
    Ok(bytes)
}

fn decode_data_image(uri: &str) -> Result<Vec<u8>> {
    if uri.len() > MAX_DATA_URI_BYTES {
        return Err(anyhow!("data URI is too large"));
    }
    let (meta, payload) = uri
        .get(5..)
        .filter(|_| is_data_uri(uri))
        .and_then(|value| value.split_once(','))
        .ok_or_else(|| anyhow!("invalid data URI"))?;
    let mime = meta
        .split(';')
        .next()
        .unwrap_or_default()
        .to_ascii_lowercase();
    if !mime.starts_with("image/") || mime == "image/svg+xml" {
        return Err(anyhow!("unsupported data URI media type"));
    }
    let bytes = if meta
        .split(';')
        .any(|parameter| parameter.eq_ignore_ascii_case("base64"))
    {
        base64::engine::general_purpose::STANDARD
            .decode(payload)
            .context("decode base64 artwork")?
    } else {
        percent_decode_bytes(payload).ok_or_else(|| anyhow!("invalid percent-encoded artwork"))?
    };
    if bytes.is_empty() || bytes.len() > MAX_ART_BYTES as usize {
        return Err(anyhow!("decoded data artwork exceeds size limit"));
    }
    Ok(bytes)
}

fn percent_decode_bytes(raw: &str) -> Option<Vec<u8>> {
    let bytes = raw.as_bytes();
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i] == b'%' {
            if i + 2 >= bytes.len() {
                return None;
            }
            out.push((hex_val(bytes[i + 1])? << 4) | hex_val(bytes[i + 2])?);
            i += 3;
        } else {
            out.push(bytes[i]);
            i += 1;
        }
    }
    Some(out)
}

struct PartialArtFile {
    path: Option<PathBuf>,
}

impl PartialArtFile {
    fn new(path: PathBuf) -> Self {
        Self { path: Some(path) }
    }

    fn commit(&mut self) {
        self.path = None;
    }
}

impl Drop for PartialArtFile {
    fn drop(&mut self) {
        if let Some(path) = self.path.take() {
            let _ = std::fs::remove_file(path);
        }
    }
}

async fn write_art_file(dir: &Path, path: &Path, bytes: &[u8]) -> Result<()> {
    tokio::fs::create_dir_all(dir).await?;
    let part = dir.join(format!(".part-{}", uuid::Uuid::new_v4()));
    let mut partial = PartialArtFile::new(part.clone());
    let mut file = tokio::fs::File::create(&part).await?;
    file.write_all(bytes).await?;
    file.flush().await?;
    drop(file);
    tokio::fs::rename(&part, path).await?;
    partial.commit();
    Ok(())
}

async fn cleanup_art_cache(dir: &Path) -> Result<()> {
    cleanup_art_cache_with_limit(dir, MAX_ART_CACHE_BYTES).await
}

async fn cleanup_partial_art_files(dir: &Path) -> Result<()> {
    let mut entries = tokio::fs::read_dir(dir).await?;
    while let Some(entry) = entries.next_entry().await? {
        if entry.file_name().to_string_lossy().starts_with(".part-") {
            tokio::fs::remove_file(entry.path()).await?;
        }
    }
    Ok(())
}

async fn cleanup_art_cache_with_limit(dir: &Path, max_bytes: u64) -> Result<()> {
    let mut entries = match tokio::fs::read_dir(dir).await {
        Ok(entries) => entries,
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(()),
        Err(error) => return Err(error.into()),
    };
    let mut files = Vec::new();
    let mut total = 0u64;
    while let Some(entry) = entries.next_entry().await? {
        let path = entry.path();
        let name = entry.file_name();
        if name.to_string_lossy().starts_with(".part-") {
            // A parallel download may still be writing this file.
            continue;
        }
        let metadata = entry.metadata().await?;
        if !metadata.is_file() {
            continue;
        }
        total = total.saturating_add(metadata.len());
        files.push((
            metadata.modified().unwrap_or(SystemTime::UNIX_EPOCH),
            metadata.len(),
            path,
        ));
    }
    files.sort_by_key(|(modified, _, _)| *modified);
    for (_, size, path) in files {
        if total <= max_bytes {
            break;
        }
        if tokio::fs::remove_file(path).await.is_ok() {
            total = total.saturating_sub(size);
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn test_art_cache(dir: PathBuf) -> ArtCache {
        ArtCache {
            dir,
            client: None,
            in_flight: HashMap::new(),
            failed: HashMap::new(),
            next_request_id: 0,
        }
    }

    #[test]
    fn normalizes_local_file_art_url() {
        assert_eq!(
            normalize_art_url("file:///home/me/Cover%20Art.png"),
            "/home/me/Cover Art.png"
        );
        assert_eq!(
            normalize_art_url("file://localhost/tmp/a%23b.jpg"),
            "/tmp/a#b.jpg"
        );
        assert_eq!(
            normalize_art_url("file://remote/tmp/a.jpg"),
            "file://remote/tmp/a.jpg"
        );
    }

    #[test]
    fn preserves_bounded_data_images_for_cache_materialization() {
        let data_image = "data:image/png;base64,aGVsbG8=";
        assert_eq!(normalize_metadata_art_url(data_image), data_image);
        assert_eq!(
            normalize_metadata_art_url("file:///tmp/Cover%20Art.png"),
            "/tmp/Cover Art.png"
        );
        assert!(normalize_metadata_art_url("data:text/plain;base64,aGVsbG8=").is_empty());

        let oversized = format!("data:image/png;base64,{}", "A".repeat(MAX_DATA_URI_BYTES));
        assert!(normalize_metadata_art_url(&oversized).is_empty());
    }

    #[test]
    fn maps_playback_status() {
        assert_eq!(playback_state_from_status("Stopped"), Some(STATE_STOPPED));
        assert_eq!(playback_state_from_status("Playing"), Some(STATE_PLAYING));
        assert_eq!(playback_state_from_status("Paused"), Some(STATE_PAUSED));
        assert_eq!(playback_state_from_status("Other"), None);
    }

    #[test]
    fn chooses_playing_player_first() {
        let mut players = BTreeMap::new();
        players.insert(
            "org.mpris.MediaPlayer2.paused".to_string(),
            PlayerSnapshot {
                media: MprisSnapshot {
                    state: STATE_PAUSED,
                    title: "Paused".to_string(),
                    ..MprisSnapshot::default()
                },
                ..PlayerSnapshot::default()
            },
        );
        players.insert(
            "org.mpris.MediaPlayer2.playing".to_string(),
            PlayerSnapshot {
                media: MprisSnapshot {
                    state: STATE_PLAYING,
                    title: "Playing".to_string(),
                    ..MprisSnapshot::default()
                },
                ..PlayerSnapshot::default()
            },
        );
        let mut selected = SelectedPlayer::new();
        assert!(selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Playing");
        players.clear();
        assert!(selected.select(&players));
        assert_eq!(
            selected.control_method(MediaControl::Next, std::time::Instant::now()),
            None
        );
    }

    fn test_player(owner: &str, state: u32, title: &str) -> PlayerSnapshot {
        PlayerSnapshot {
            owner: owner.to_string(),
            media: MprisSnapshot {
                state,
                title: title.to_string(),
                ..MprisSnapshot::default()
            },
            ..PlayerSnapshot::default()
        }
    }

    #[test]
    fn prefers_most_recently_started_playing_player() {
        let mut selected = SelectedPlayer::new();
        let mut players = BTreeMap::new();
        players.insert(
            "org.mpris.MediaPlayer2.chromium.instance1".to_string(),
            test_player(":1.1", STATE_PLAYING, "Video"),
        );
        assert!(selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Video");

        players.insert(
            "org.mpris.MediaPlayer2.sonora".to_string(),
            test_player(":1.2", STATE_PLAYING, "Track"),
        );
        assert!(selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Track");

        // Updates from an already-playing background player must not steal selection.
        players
            .get_mut("org.mpris.MediaPlayer2.chromium.instance1")
            .unwrap()
            .media
            .title = "Video 2".to_string();
        assert!(!selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Track");
    }

    #[test]
    fn keeps_last_played_player_when_all_players_pause() {
        let chrome = "org.mpris.MediaPlayer2.chromium.instance1".to_string();
        let sonora = "org.mpris.MediaPlayer2.sonora".to_string();
        let mut selected = SelectedPlayer::new();
        let mut players = BTreeMap::new();

        players.insert(chrome.clone(), test_player(":1.1", STATE_PLAYING, "Video"));
        assert!(selected.select(&players));
        players.insert(sonora.clone(), test_player(":1.2", STATE_PLAYING, "Track"));
        assert!(selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Track");

        // Pause Chrome, then pause Sonora: Sonora should remain selected.
        players.get_mut(&chrome).unwrap().media.state = STATE_PAUSED;
        assert!(!selected.select(&players));
        players.get_mut(&sonora).unwrap().media.state = STATE_PAUSED;
        assert!(selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Track");
        assert_eq!(selected.snapshot.media.state, STATE_PAUSED);

        // Reverse order: Sonora plays, Chrome interrupts and pauses while Sonora keeps
        // playing, then Sonora pauses. Sonora was the last active player and should stay.
        players.get_mut(&sonora).unwrap().media.state = STATE_PLAYING;
        assert!(selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Track");

        players.get_mut(&chrome).unwrap().media.state = STATE_PLAYING;
        assert!(selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Video");

        players.get_mut(&chrome).unwrap().media.state = STATE_PAUSED;
        assert!(selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Track");

        players.get_mut(&sonora).unwrap().media.state = STATE_PAUSED;
        assert!(selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Track");
        assert_eq!(selected.snapshot.media.state, STATE_PAUSED);

        // Paused background updates must not take over either.
        players.get_mut(&chrome).unwrap().media.title = "Another Video".to_string();
        assert!(!selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Track");
    }

    #[test]
    fn keeps_current_paused_player_when_earlier_paused_player_appears() {
        let chrome = "org.mpris.MediaPlayer2.chromium.instance1".to_string();
        let sonora = "org.mpris.MediaPlayer2.sonora".to_string();
        let mut selected = SelectedPlayer::new();
        let mut players = BTreeMap::new();

        players.insert(sonora.clone(), test_player(":1.2", STATE_PAUSED, "Track"));
        assert!(selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Track");

        players.insert(chrome.clone(), test_player(":1.1", STATE_PAUSED, "Video"));
        assert!(!selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Track");

        // Losing metadata drops the current player below another player with media.
        players.insert(sonora.clone(), test_player(":1.2", STATE_STOPPED, ""));
        assert!(selected.select(&players));
        assert_eq!(selected.snapshot.media.title, "Video");
    }

    #[test]
    fn media_control_cannot_follow_a_replaced_owner() {
        let mut selected = SelectedPlayer::new();
        let mut player = PlayerSnapshot::default();
        player.controls.can_control = true;
        player.controls.can_go_next = true;
        player.owner = ":1.10".into();
        let mut players = BTreeMap::from([("same-player".to_owned(), player)]);
        assert!(selected.select(&players));
        assert_eq!(
            selected.control_method(MediaControl::Next, selected.since),
            Some("Next")
        );
        selected.since -= Duration::from_millis(1);
        let old_request = selected.since;
        players.get_mut("same-player").unwrap().owner = ":1.11".into();
        assert!(selected.select(&players));
        assert_eq!(
            selected.control_method(MediaControl::Next, old_request),
            None
        );
        assert_eq!(
            selected.control_method(MediaControl::Next, selected.since),
            Some("Next")
        );
    }

    #[test]
    fn media_control_requires_action_capability() {
        let mut controls = PlayerControls::default();
        controls.can_pause = true;
        assert_eq!(controls.method(MediaControl::PlayPause), None);
        controls.can_control = true;
        assert_eq!(controls.method(MediaControl::PlayPause), Some("PlayPause"));
        assert_eq!(controls.method(MediaControl::Next), None);
        assert_eq!(controls.method(MediaControl::Previous), None);
        assert!(player_snapshot_property("CanGoPrevious"));
        assert!(player_snapshot_property("CanControl"));
    }

    struct TestPlayer(mpsc::Sender<MediaControl>);

    #[zbus::interface(name = "org.mpris.MediaPlayer2.Player")]
    impl TestPlayer {
        #[zbus(property)]
        fn playback_status(&self) -> &str {
            "Playing"
        }

        #[zbus(property)]
        fn metadata(&self) -> HashMap<String, OwnedValue> {
            HashMap::new()
        }

        #[zbus(property)]
        fn can_control(&self) -> bool {
            true
        }

        #[zbus(property)]
        fn can_pause(&self) -> bool {
            true
        }

        #[zbus(property)]
        fn can_go_previous(&self) -> bool {
            true
        }

        #[zbus(property)]
        fn can_go_next(&self) -> bool {
            true
        }

        async fn play_pause(&self) {
            self.0.send(MediaControl::PlayPause).await.unwrap();
        }
        async fn next(&self) {
            self.0.send(MediaControl::Next).await.unwrap();
        }
        async fn previous(&self) {
            self.0.send(MediaControl::Previous).await.unwrap();
        }
    }

    #[tokio::test]
    #[ignore = "requires a private dbus-run-session"]
    async fn media_control_private_bus() {
        let (tx, mut rx) = mpsc::channel(4);
        let player = zbus::connection::Builder::session()
            .unwrap()
            .serve_at(MPRIS_PATH, TestPlayer(tx))
            .unwrap()
            .build()
            .await
            .unwrap();
        let conn = zbus::Connection::session().await.unwrap();
        let owner = player.unique_name().unwrap().as_str();
        let (events, mut snapshots) = mpsc::channel(4);
        let (shutdown, stop) = watch::channel(false);
        let mut tasks = BTreeMap::new();
        spawn_player_watch(
            &mut tasks,
            conn.clone(),
            "org.mpris.MediaPlayer2.test".into(),
            owner.to_string(),
            events,
            stop,
        );
        let event = tokio::time::timeout(Duration::from_secs(3), snapshots.recv())
            .await
            .unwrap();
        let Some(PlayerMsg::Snapshot { name, snapshot }) = event else {
            panic!("expected player snapshot");
        };
        assert_eq!(snapshot.owner, owner);
        let mut selected = SelectedPlayer::new();
        assert!(selected.select(&BTreeMap::from([(name, snapshot)])));
        shutdown.send(true).unwrap();
        for task in tasks.into_values() {
            task.handle.await.unwrap();
        }
        for action in [
            MediaControl::PlayPause,
            MediaControl::Previous,
            MediaControl::Next,
        ] {
            send_media_control(
                &conn,
                &selected.snapshot.owner,
                selected
                    .control_method(action, std::time::Instant::now())
                    .unwrap(),
            )
            .await
            .unwrap();
            assert_eq!(rx.try_recv().unwrap(), action);
        }
        assert!(rx.try_recv().is_err());
    }

    #[test]
    fn selects_new_and_resubscribed_renderers_in_stable_order() {
        let previous = BTreeMap::from([
            ("keep".to_string(), 2),
            ("revised".to_string(), 3),
            ("removed".to_string(), 1),
        ]);
        let current = BTreeMap::from([
            ("added".to_string(), 1),
            ("keep".to_string(), 2),
            ("revised".to_string(), 4),
        ]);

        assert_eq!(
            updated_subscribers(&previous, &current),
            vec!["added".to_string(), "revised".to_string()]
        );
        assert!(updated_subscribers(&current, &current).is_empty());
        assert!(updated_subscribers(&current, &BTreeMap::new()).is_empty());
    }

    #[test]
    fn snapshot_debug_bounds_text_and_hides_art_payloads() {
        let long_title = "猫".repeat(LOG_TEXT_MAX_CHARS + 10);
        let payload = "A".repeat(256);
        let art_url = format!("data:image/jpeg;base64,{payload}");
        let snapshot = MprisSnapshot {
            state: STATE_PLAYING,
            title: long_title,
            artist: "Artist".to_string(),
            art_url: art_url.clone(),
            previous_art_url: "/tmp/cover.jpg".to_string(),
            ..MprisSnapshot::default()
        };

        let summary = snapshot_debug(&snapshot);
        assert!(!summary.contains(&payload));
        assert!(summary.contains(&format!("data({} bytes)", art_url.len())));
        assert!(summary.contains("file(14 bytes)"));
        assert_eq!(
            truncate_log_text(&snapshot.title).chars().count(),
            LOG_TEXT_MAX_CHARS + 1
        );
        assert!(truncate_log_text(&snapshot.title).ends_with('…'));
    }

    #[test]
    fn decodes_base64_and_percent_encoded_data_images() {
        assert_eq!(
            decode_data_image("data:image/png;base64,aGVsbG8=").unwrap(),
            b"hello"
        );
        assert_eq!(
            decode_data_image("data:image/png,hello%20world").unwrap(),
            b"hello world"
        );
        assert!(decode_data_image("data:text/plain;base64,aGVsbG8=").is_err());
        assert!(decode_data_image("data:image/svg+xml,%3Csvg%2F%3E").is_err());
    }

    #[test]
    fn cache_accepts_data_images_and_http_artwork() {
        assert!(is_cacheable_art_uri("data:image/png;base64,aGVsbG8="));
        assert!(!is_cacheable_art_uri("data:text/plain;base64,aGVsbG8="));
        assert!(is_cacheable_art_uri("HTTPS://example.invalid/cover.png"));
        assert!(is_cacheable_art_uri("http://example.invalid/cover.png"));
        assert!(!is_cacheable_art_uri("ftp://example.invalid/cover.png"));
    }

    #[tokio::test]
    async fn cache_materializes_data_images_before_preparing_snapshot() {
        let tmp = tempfile::tempdir().unwrap();
        let mut cache = test_art_cache(tmp.path().to_path_buf());
        let (tx, mut rx) = mpsc::channel(1);
        let current = "data:image/png;base64,aGVsbG8=";
        let previous = "data:image/png;base64,d29ybGQ=";

        let prepared = cache
            .prepare_snapshot(
                &MprisSnapshot {
                    art_url: current.to_string(),
                    previous_art_url: previous.to_string(),
                    ..MprisSnapshot::default()
                },
                &tx,
            )
            .await;
        assert_eq!(tokio::fs::read(&prepared.art_url).await.unwrap(), b"hello");
        assert_eq!(
            tokio::fs::read(&prepared.previous_art_url).await.unwrap(),
            b"world"
        );
        assert!(rx.try_recv().is_err());
        assert!(cache.in_flight.is_empty());
    }

    #[tokio::test]
    async fn cache_keeps_http_materialization_in_background() {
        let tmp = tempfile::tempdir().unwrap();
        let mut cache = test_art_cache(tmp.path().to_path_buf());
        let (tx, mut rx) = mpsc::channel(1);
        let uri = "https://example.invalid/cover.png";
        let key = art_key(uri);

        assert!(cache.resolve(uri, true, &tx).await.is_empty());
        let request_id = cache.in_flight[&key].request_id;
        let PlayerMsg::ArtReady {
            key: completed_key,
            request_id: completed_request_id,
            success,
        } = rx.recv().await.unwrap()
        else {
            panic!("unexpected MPRIS message");
        };
        assert_eq!(completed_key, key);
        assert_eq!(completed_request_id, request_id);
        assert!(!success);
        assert!(cache.finished(&key, request_id, success));
    }

    #[tokio::test]
    async fn cache_hit_rewrites_https_art_without_starting_a_download() {
        let tmp = tempfile::tempdir().unwrap();
        let uri = "https://example.invalid/cover.png";
        let path = tmp.path().join(format!("{}.img", art_key(uri)));
        tokio::fs::write(&path, b"cached").await.unwrap();
        let mut cache = ArtCache::new(tmp.path().to_path_buf()).await;
        let (tx, _rx) = mpsc::channel(1);

        let resolved = cache.resolve(uri, true, &tx).await;
        assert_eq!(resolved, path.to_string_lossy());
        assert!(cache.in_flight.is_empty());
    }

    #[tokio::test]
    async fn cache_cancels_oldest_download_before_starting_latest() {
        let tmp = tempfile::tempdir().unwrap();
        let mut cache = test_art_cache(tmp.path().to_path_buf());
        let (tx, _rx) = mpsc::channel(8);
        let first = "https://example.invalid/first.png";
        let second = "https://example.invalid/second.png";
        let third = "https://example.invalid/third.png";

        cache
            .prepare_snapshot(
                &MprisSnapshot {
                    art_url: first.to_string(),
                    ..MprisSnapshot::default()
                },
                &tx,
            )
            .await;
        cache
            .prepare_snapshot(
                &MprisSnapshot {
                    art_url: second.to_string(),
                    previous_art_url: first.to_string(),
                    ..MprisSnapshot::default()
                },
                &tx,
            )
            .await;
        assert_eq!(cache.in_flight.len(), MAX_ART_DOWNLOADS);
        let first_request_id = cache.in_flight[&art_key(first)].request_id;

        cache
            .prepare_snapshot(
                &MprisSnapshot {
                    art_url: third.to_string(),
                    previous_art_url: second.to_string(),
                    ..MprisSnapshot::default()
                },
                &tx,
            )
            .await;
        assert_eq!(cache.in_flight.len(), MAX_ART_DOWNLOADS);
        assert!(!cache.in_flight.contains_key(&art_key(first)));
        assert!(cache.in_flight.contains_key(&art_key(second)));
        assert!(cache.in_flight.contains_key(&art_key(third)));

        cache.resolve(first, true, &tx).await;
        let restarted_request_id = cache.in_flight[&art_key(first)].request_id;
        assert_ne!(restarted_request_id, first_request_id);
        assert!(!cache.finished(&art_key(first), first_request_id, false));
        assert!(cache.in_flight.contains_key(&art_key(first)));
        assert!(!cache.failed.contains_key(&art_key(first)));
    }

    #[tokio::test(start_paused = true)]
    async fn cache_expires_bounded_failure_entries_on_demand() {
        let tmp = tempfile::tempdir().unwrap();
        let mut cache = test_art_cache(tmp.path().to_path_buf());
        let (tx, _rx) = mpsc::channel(1);
        let uri = "https://example.invalid/cover.png";
        let key = art_key(uri);
        cache.remember_failure(key.clone());

        assert!(cache.resolve(uri, true, &tx).await.is_empty());
        assert!(cache.in_flight.is_empty());

        tokio::time::advance(ART_FAILURE_TTL).await;
        assert!(cache.resolve(uri, true, &tx).await.is_empty());
        assert!(cache.in_flight.contains_key(&key));

        for index in 0..(MAX_ART_FAILURES + 16) {
            cache.remember_failure(format!("failure-{index}"));
        }
        assert_eq!(cache.failed.len(), MAX_ART_FAILURES);
    }

    #[tokio::test]
    async fn cache_startup_removes_interrupted_downloads() {
        let tmp = tempfile::tempdir().unwrap();
        let partial = tmp.path().join(".part-interrupted");
        tokio::fs::write(&partial, b"partial").await.unwrap();

        let _cache = ArtCache::new(tmp.path().to_path_buf()).await;
        assert!(!partial.exists());
    }

    #[tokio::test]
    async fn cache_cleanup_evicts_oldest_entries_and_preserves_active_downloads() {
        let tmp = tempfile::tempdir().unwrap();
        let partial = tmp.path().join(".part-active");
        tokio::fs::write(&partial, b"partial").await.unwrap();
        let old = tmp.path().join("old.img");
        let new = tmp.path().join("new.img");
        tokio::fs::write(&old, b"123456").await.unwrap();
        std::fs::File::open(&old)
            .unwrap()
            .set_times(
                std::fs::FileTimes::new().set_modified(
                    SystemTime::now()
                        .checked_sub(Duration::from_secs(60))
                        .unwrap(),
                ),
            )
            .unwrap();
        tokio::fs::write(&new, b"123456").await.unwrap();

        cleanup_art_cache_with_limit(tmp.path(), 10).await.unwrap();
        assert!(!old.exists());
        assert!(new.exists());
        assert!(partial.exists());
    }
}
