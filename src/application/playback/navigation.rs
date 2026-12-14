use std::sync::Arc;

use crate::error::Result;
use crate::playback::Mode;
use crate::DaemonContext;

pub async fn step_active(app: &Arc<DaemonContext>, delta: i32) -> Result<()> {
    if super::playlist::step_sessions(app, delta).await? {
        return Ok(());
    }
    super::queue::step(app, delta).await.map(|_| ())
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PlaybackControls {
    pub playlist: Option<(i64, String)>,
    pub shuffle: bool,
    pub interval_secs: u32,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PlaybackAction {
    ToggleShuffle,
    SetInterval(u32),
}

pub async fn active_playback(app: &Arc<DaemonContext>) -> Vec<PlaybackControls> {
    let playlists = app.playlists.active_playlists().await;
    if playlists.is_empty() {
        let global = app.settings.global();
        return vec![PlaybackControls {
            playlist: None,
            shuffle: global.queue_mode == "shuffle",
            interval_secs: global.rotation_secs,
        }];
    }
    playlists
        .into_iter()
        .map(|p| PlaybackControls {
            playlist: Some((p.id, p.name)),
            shuffle: p.mode == Mode::Shuffle,
            interval_secs: p.interval_secs,
        })
        .collect()
}

pub async fn change_active_playback(
    app: &Arc<DaemonContext>,
    playlist_id: Option<i64>,
    action: PlaybackAction,
) -> Result<()> {
    let _edit = app.playlist_mutation.lock().await;
    // A host may deliver a click from a menu that predates a display or playlist change.
    let Some(current) = active_playback(app)
        .await
        .into_iter()
        .find(|c| c.playlist.as_ref().map(|(id, _)| *id) == playlist_id)
    else {
        return Ok(());
    };
    match (playlist_id, action) {
        (Some(id), PlaybackAction::ToggleShuffle) => {
            let mode = if current.shuffle {
                Mode::Sequential
            } else {
                Mode::Shuffle
            };
            super::playlist::set_playlist_mode(app, id, mode).await?;
        }
        (None, PlaybackAction::ToggleShuffle) => {
            super::queue::set_shuffle(app, !current.shuffle).await;
        }
        (_, PlaybackAction::SetInterval(secs)) if secs == current.interval_secs => {}
        (Some(id), PlaybackAction::SetInterval(secs)) => {
            super::playlist::set_playlist_interval(app, id, secs).await?;
        }
        (None, PlaybackAction::SetInterval(secs)) => {
            super::queue::set_rotation_interval(app, secs).await;
        }
    }
    Ok(())
}
