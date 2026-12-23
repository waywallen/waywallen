use super::*;
use crate::wallframe::routing::VideoPlayback;
use tokio::time::advance;

struct Playback {
    engine: Engine,
    port: ApplyPort,
    applied: Arc<Mutex<Vec<ApplyRequest>>>,
    videos: Arc<Mutex<HashMap<DisplayId, VideoPlayback>>>,
    changes: watch::Sender<()>,
    shutdown: watch::Sender<bool>,
}

impl Playback {
    async fn new(definition: Definition, targets: Vec<Target>) -> Self {
        let (apply, applied) = capture_port();
        let (changes, updates) = watch::channel(());
        let videos = Arc::new(Mutex::new(HashMap::new()));
        let snapshot = videos.clone();
        let port = apply.with_playback(
            updates,
            move |_| {
                let snapshot = snapshot.clone();
                async move { snapshot.lock().await.clone() }
            },
            || {},
        );
        let engine = Engine::new();
        let (tx, shutdown) = watch::channel(false);
        engine
            .activate(
                Activation {
                    definition,
                    targets,
                    resume_by_display: HashMap::new(),
                    first_frame_timeout: None,
                },
                port.clone(),
                shutdown,
            )
            .await
            .unwrap();
        tokio::task::yield_now().await;
        applied.lock().await.clear();
        Self {
            engine,
            port,
            applied,
            videos,
            changes,
            shutdown: tx,
        }
    }

    async fn update(&self, ids: &[DisplayId], wallpaper: &str, finished: bool, terminal: bool) {
        let mut videos = self.videos.lock().await;
        for id in ids {
            videos.insert(
                *id,
                VideoPlayback {
                    wallpaper_id: wallpaper.to_string(),
                    finished_at: finished.then(|| Instant::now().into_std()),
                    terminal,
                },
            );
        }
        drop(videos);
        self.changed().await;
    }

    async fn changed(&self) {
        self.changes.send_replace(());
        tokio::task::yield_now().await;
    }

    async fn tick(&self, secs: u64) {
        advance(Duration::from_secs(secs)).await;
        tokio::task::yield_now().await;
    }

    async fn status(&self, id: DisplayId) -> DisplayStatus {
        self.engine
            .status()
            .await
            .into_iter()
            .find(|d| d.display_id == id)
            .unwrap()
    }
}

fn enabled() -> Definition {
    Definition {
        mode: Mode::Sequential,
        interval_secs: 10,
        advance_on_video_end: true,
        ..definition(1, false)
    }
}

#[tokio::test(start_paused = true)]
async fn sequential_waits_past_interval_and_advances_once_per_loop() {
    let p = Playback::new(enabled(), vec![target(10), target(20)]).await;
    p.update(&[10, 20], "a", false, false).await;
    p.tick(35).await;
    assert!(p.applied.lock().await.is_empty());
    let status = p.status(20).await;
    assert!(status.waiting_for_video_end && !status.waiting);
    assert_eq!(status.remaining_secs, 0);
    p.update(&[10, 20], "a", true, false).await;
    p.changed().await;
    let requests = p.applied.lock().await;
    assert_eq!(requests.len(), 1);
    assert_eq!(requests[0].source, ApplySource::Rotation);
    assert_eq!(requests[0].assignments[0].entry_id, "b");
    assert_eq!(requests[0].assignments[0].targets.len(), 2);
    drop(requests);
    assert!(!p.status(10).await.waiting_for_video_end);
    p.tick(10).await;
    assert_eq!(p.status(20).await.current_id.as_deref(), Some("c"));
}

#[tokio::test(start_paused = true)]
async fn independent_video_canvas_and_image_keep_separate_deadlines() {
    let definition = Definition {
        mode: Mode::Shuffle,
        ..enabled()
    };
    let canvas = Target {
        id: TargetId::Canvas("wide".into()),
        display_ids: vec![10, 11],
    };
    let p = Playback::new(definition, vec![canvas.clone(), target(20)]).await;
    let video = p.status(10).await.current_id.unwrap();
    p.update(&[10, 11], &video, false, false).await;
    p.tick(3).await;
    p.update(&[10, 11], &video, true, true).await;
    p.tick(7).await;
    let requests = p.applied.lock().await;
    assert_eq!(requests.len(), 2);
    assert_eq!(requests[0].assignments[0].targets, vec![canvas.id]);
    assert_eq!(
        requests[1].assignments[0].targets,
        vec![TargetId::Display(20)]
    );
}

#[tokio::test(start_paused = true)]
async fn jump_and_rebuild_reject_previous_finish_and_ignore_late_renderer() {
    let p = Playback::new(enabled(), vec![target(10)]).await;
    p.tick(1).await;
    p.update(&[10], "a", true, false).await;
    p.tick(1).await;
    p.engine.jump_to(1, "a", p.port.clone()).await.unwrap();
    p.changed().await;
    assert_eq!(p.applied.lock().await.len(), 2);
    assert!(p.status(10).await.waiting_for_video_end);
    let disabled = Definition {
        advance_on_video_end: false,
        ..enabled()
    };
    p.engine.rebuild(disabled, p.port.clone()).await.unwrap();
    p.tick(1).await;
    p.update(&[10], "a", true, false).await;
    assert!(!p.status(10).await.waiting_for_video_end);
    assert_eq!(p.status(10).await.current_id.as_deref(), Some("a"));
    p.tick(9).await;
    assert_eq!(p.status(10).await.current_id.as_deref(), Some("b"));
    p.engine.rebuild(enabled(), p.port.clone()).await.unwrap();
    p.tick(1).await;
    p.update(&[10], "a", true, true).await;
    assert_eq!(p.status(10).await.current_id.as_deref(), Some("b"));
    p.update(&[10], "b", false, false).await;
    assert!(p.status(10).await.waiting_for_video_end);
    p.engine.deactivate_playlist(1).await;
    p.applied.lock().await.clear();
    p.update(&[10], "b", true, true).await;
    p.tick(15).await;
    assert!(p.applied.lock().await.is_empty());
}

#[tokio::test(start_paused = true)]
async fn lost_capability_restarts_fallback_interval_and_stale_eof_cannot_spin() {
    let p = Playback::new(
        Definition {
            items: vec!["a".into()],
            ..enabled()
        },
        vec![target(10)],
    )
    .await;
    p.update(&[10], "a", false, false).await;
    p.tick(20).await;
    p.videos.lock().await.clear();
    p.changed().await;
    p.tick(9).await;
    assert!(p.applied.lock().await.is_empty());
    p.tick(1).await;
    assert_eq!(p.applied.lock().await.len(), 1);
    p.tick(1).await;
    p.update(&[10], "a", true, true).await;
    p.changed().await;
    assert!(!p.status(10).await.waiting_for_video_end);
    assert_eq!(p.applied.lock().await.len(), 2);
}

#[tokio::test(start_paused = true)]
async fn changing_interval_does_not_rearm_video_or_discard_its_finish() {
    let p = Playback::new(
        Definition {
            mode: Mode::Random,
            ..enabled()
        },
        vec![target(10), target(20)],
    )
    .await;
    let video = p.status(10).await.current_id.unwrap();
    p.update(&[10], &video, false, false).await;
    p.tick(2).await;
    p.engine.set_interval(1, 30).await;
    assert!(p.status(10).await.waiting_for_video_end);
    assert_eq!(p.status(20).await.remaining_secs, 30);
    p.update(&[10], &video, true, false).await;
    let requests = p.applied.lock().await;
    assert_eq!(requests.len(), 1);
    assert_eq!(
        requests[0].assignments[0].targets,
        vec![TargetId::Display(10)]
    );
}

#[tokio::test(start_paused = true)]
async fn enabling_sync_shares_the_next_video_trigger_but_not_with_other_playlists() {
    let mut definition = Definition {
        mode: Mode::Shuffle,
        ..enabled()
    };
    let p = Playback::new(definition.clone(), vec![target(10), target(20)]).await;
    p.engine
        .activate(
            Activation {
                definition: Definition { id: 2, ..enabled() },
                targets: vec![target(30)],
                resume_by_display: HashMap::new(),
                first_frame_timeout: None,
            },
            p.port.clone(),
            p.shutdown.subscribe(),
        )
        .await
        .unwrap();
    let video = p.status(10).await.current_id.unwrap();
    p.update(&[10], &video, false, false).await;
    definition.synchronized_selection = true;
    p.engine.rebuild(definition, p.port.clone()).await.unwrap();
    p.tick(1).await;
    assert!(p.status(20).await.waiting_for_video_end);
    p.applied.lock().await.clear();
    p.update(&[10], &video, true, false).await;
    let requests = p.applied.lock().await;
    assert_eq!(requests.len(), 1);
    assert_eq!(
        requests[0].assignments[0].targets,
        vec![TargetId::Display(10), TargetId::Display(20)]
    );
    assert_eq!(p.status(30).await.current_id.as_deref(), Some("a"));
}
