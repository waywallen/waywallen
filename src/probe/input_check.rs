use super::stat::{self, Dependency};
use crate::error::{Error, Result};
use crate::model::repo;

pub(super) async fn cache_hit(
    state: &repo::ProbeState,
    kind: &str,
    root: &Dependency,
) -> Result<bool> {
    let Some(signature) = &state.signature else {
        return Ok(false);
    };
    if state.input_kind != kind || state.status.is_none() {
        return Ok(false);
    }
    let Ok(mut saved) = serde_json::from_str::<Vec<Dependency>>(&state.dependencies) else {
        return Ok(false);
    };
    let Some(index) = saved.iter().position(|d| d.path == root.path) else {
        return Ok(false);
    };
    if !stat::valid_signature(kind, &saved, signature)
        || saved.swap_remove(index).cache_key() != root.cache_key()
    {
        return Ok(false);
    }
    if saved.is_empty() {
        return Ok(true);
    }
    tokio::task::spawn_blocking(move || {
        saved
            .iter()
            .all(|d| d.cache_key() == stat::snapshot(&d.path).cache_key())
    })
    .await
    .map_err(|e| Error::Internal(e.into()))
}

pub async fn inputs_changed(
    db: &sea_orm::DatabaseConnection,
    probe: &super::media::ProbeService,
) -> Result<bool> {
    let programs = probe.prepare_programs().await?;
    let mut states = repo::probe_states(db).await?;
    for entry in repo::load_entries(db).await? {
        let root = entry.resource.clone();
        let library = entry.library_root.clone();
        let (root, present) = tokio::task::spawn_blocking(move || {
            (
                stat::snapshot(&root),
                std::path::Path::new(&library).is_dir(),
            )
        })
        .await
        .map_err(|e| Error::Internal(e.into()))?;
        if !present {
            continue;
        }
        if entry.file_mtime_ns != root.mtime_ns {
            return Ok(true);
        }
        let Some(kind) = programs.input_kind(&entry.plugin_name, &entry.wp_type, &entry.sub_type)
        else {
            continue;
        };
        let Some(state) = states.remove(&entry.item_id) else {
            return Ok(true);
        };
        if !cache_hit(&state, &kind, &root).await? {
            return Ok(true);
        }
    }
    Ok(false)
}
