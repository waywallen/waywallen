//! Installing a renderer plugin straight from the catalog.
//!
//! Renderers are separate packages, so a user who downloads a scene wallpaper
//! without the scene renderer has nothing that can draw it. This resolves the
//! package from the catalog, downloads it, verifies the checksum published in
//! its update manifest, and installs it -- the same path a plugin update takes.

use std::sync::Arc;

use crate::daemon::DaemonContext;
use crate::error::Result;

pub fn spawn_plugin_catalog_install(
    app: &Arc<DaemonContext>,
    plugin_id: String,
) -> Result<crate::tasks::ProgressTaskSubmission> {
    let plugin_id = plugin_id.trim().to_string();
    if plugin_id.is_empty() {
        return Err(crate::error::Error::InvalidArgument(
            "plugin id is empty".into(),
        ));
    }

    let query_id = format!("plugin/catalog-install/{plugin_id}");
    let event_sender = app.events.sender();
    let sink: crate::tasks::ProgressSink = Arc::new(move |progress| {
        let _ = event_sender.send(crate::events::GlobalEvent::TaskProgress(progress));
    });
    let task_app = app.clone();
    let task_plugin_id = plugin_id.clone();
    Ok(app.tasks.spawn_progress_async_once(
        crate::tasks::TaskKind::Generic,
        query_id.clone(),
        query_id,
        sink,
        move |reporter| async move {
            let info = crate::plugin::catalog::install_info(&task_plugin_id)
                .await
                .map_err(anyhow::Error::msg)?;
            reporter.report(0.05, "");
            let archive = super::download::download_archive(
                &info,
                super::download::ArchiveSource::Catalog,
                reporter.clone(),
            )
            .await
            .map_err(anyhow::Error::from)?;
            let result = super::update::install_downloaded_plugin(
                &task_app,
                &task_plugin_id,
                &archive,
                reporter,
            )
            .await
            .map_err(anyhow::Error::from);
            let _ = tokio::fs::remove_file(&archive).await;
            result
        },
    ))
}
