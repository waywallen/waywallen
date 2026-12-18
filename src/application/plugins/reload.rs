use std::sync::Arc;

use anyhow::anyhow;

use crate::error::{Error, Result};
use crate::events::GlobalEvent;
use crate::model::repo;
use crate::plugin::renderer_registry::{PluginPackageMeta, PluginScan, RendererRegistry};
use crate::DaemonContext;

fn registry_from_scan(scan: &PluginScan) -> RendererRegistry {
    let mut registry = RendererRegistry::new();
    for definition in &scan.renderers {
        registry.register(definition.clone());
    }
    registry
}

struct SourcePluginSuspendGuard {
    manager: Arc<crate::plugin::source::SourceManager>,
    committed: bool,
}

impl SourcePluginSuspendGuard {
    fn new(manager: Arc<crate::plugin::source::SourceManager>) -> Self {
        Self {
            manager,
            committed: false,
        }
    }

    async fn suspend(&self) {
        self.manager.suspend_plugins().await;
    }

    fn commit(&mut self) {
        self.committed = true;
    }
}

impl Drop for SourcePluginSuspendGuard {
    fn drop(&mut self) {
        if !self.committed {
            self.manager.resume_plugins();
        }
    }
}

/// One entry that failed to load during a scan.
struct SourceLoadFailure {
    plugin_id: String,
    message: String,
    /// The package ships a source whose Lua name is already taken. Expected
    /// while an older package still carries the source the daemon now ships;
    /// the package is still useful for its renderers.
    shadowed: bool,
}

/// Whether a failure should fail the install. A shadowed source does not:
/// another package already provides it, and the new package's renderers are
/// independent of it.
fn installed_source_problem(failures: &[SourceLoadFailure], installed: &str) -> Option<String> {
    let fatal: Vec<&str> = failures
        .iter()
        .filter(|failure| !failure.shadowed && failure.plugin_id == installed)
        .map(|failure| failure.message.as_str())
        .collect();
    if fatal.is_empty() {
        return None;
    }
    Some(fatal.join("; "))
}

async fn reload_source_entries(
    app: &Arc<DaemonContext>,
    mut entries: Vec<crate::plugin::renderer_registry::EntryRef>,
    installed_plugin_id: &str,
) -> Result<()> {
    // A root is read in directory order, which is not defined. Load the
    // built-in Workshop source first so it always owns its name and the legacy
    // package is the one that gets shadowed, whichever root each came from.
    entries.sort_by_key(crate::plugin::renderer_registry::source_load_rank);
    app.qr_login.cancel_all_and_wait().await?;
    app.browser_login.cancel_all_and_wait().await?;
    let mut suspended = SourcePluginSuspendGuard::new(app.source_manager.clone());
    suspended.suspend().await;
    let installed_plugin_id = installed_plugin_id.to_string();
    let db = app.db.clone();
    let settings = app.settings.clone();
    let load_result = tokio::task::spawn_blocking(move || {
        let source_manager = crate::plugin::source::SourceManager::new()?;
        source_manager.attach_db(db);
        source_manager.attach_settings(settings);

        let mut failures: Vec<SourceLoadFailure> = Vec::new();
        for entry in &entries {
            match source_manager.load_entry(entry) {
                Ok(_) => {}
                // The one package that may legitimately ship a source the
                // daemon now provides itself: the old Workshop bundle, whose
                // renderers are still worth keeping. Any other duplicate name
                // is a real conflict and must fail the install.
                Err(Error::SourceNameTaken(name))
                    if entry.plugin_id == crate::plugin::LEGACY_WORKSHOP_PACKAGE =>
                {
                    log::warn!(
                        "package '{}' ships source '{}' which is already provided; \
                         its source is skipped and its renderers are still used",
                        entry.plugin_id,
                        name
                    );
                    failures.push(SourceLoadFailure {
                        plugin_id: entry.plugin_id.clone(),
                        message: name.to_string(),
                        shadowed: true,
                    });
                }
                Err(error) => {
                    let message = format!("load entry {}: {error:#}", entry.entry.display());
                    log::warn!("{message}");
                    failures.push(SourceLoadFailure {
                        plugin_id: entry.plugin_id.clone(),
                        message,
                        shadowed: false,
                    });
                }
            }
        }
        Ok((source_manager, failures))
    })
    .await;

    let (replacement, failures) = match load_result {
        Ok(Ok(replacement)) => replacement,
        Ok(Err(error)) => return Err(error),
        Err(error) => return Err(Error::Internal(anyhow!("source reload join: {error}"))),
    };
    if let Some(message) = installed_source_problem(&failures, &installed_plugin_id) {
        return Err(Error::PluginInstallFailed(format!(
            "installed source plugin reload failed: {message}"
        )));
    }
    let failed_plugin_ids = failures
        .into_iter()
        .filter(|failure| !failure.shadowed)
        .map(|failure| failure.plugin_id)
        .collect::<std::collections::HashSet<_>>();
    replacement.retain_plugins_from(&app.source_manager, &failed_plugin_ids)?;
    app.source_manager.replace_plugins(replacement)?;
    app.probe
        .replace_programs(app.source_manager.probe_programs());
    suspended.commit();

    let infos = app.source_manager.plugins()?;
    for info in &infos {
        repo::upsert_plugin(&app.db, &info.name, &info.version)
            .await
            .map_err(|error| Error::Internal(anyhow!("upsert plugin {}: {error:#}", info.name)))?;
    }
    *app.source_plugins.write().await = infos;
    Ok(())
}

pub(super) async fn apply_scan(
    app: &Arc<DaemonContext>,
    scan: PluginScan,
    installed_plugin_id: &str,
) -> Result<Vec<PluginPackageMeta>> {
    let registry = registry_from_scan(&scan);
    let packages = scan.packages();
    let translation_documents = scan.translation_documents().map_err(|error| {
        Error::PluginInstallFailed(format!("load plugin translations: {error}"))
    })?;

    app.browser_login.replace_helpers(scan.web_helpers);

    reload_source_entries(app, scan.entries, installed_plugin_id).await?;
    app.renderer_manager.replace_registry(registry.clone());
    *app.plugins.write().await = packages.clone();
    *app.inactive_system.write().await = scan.inactive_system.clone();
    *app.inactive_user.write().await = scan.inactive_user.clone();
    {
        let mut translations = app.plugin_translations.write().await;
        translations.generation = translations.generation.saturating_add(1);
        translations.documents = translation_documents;
    }
    app.plugin_updates.write().await.remove(installed_plugin_id);

    if app.settings.reconcile(&registry) {
        app.events
            .publish(crate::events::GlobalEvent::SettingsChanged);
        app.settings.flush_now().await;
    }

    app.events.publish(GlobalEvent::PluginChanged);
    Ok(packages)
}
#[cfg(test)]
mod tests {
    use super::*;

    fn failure(plugin_id: &str, shadowed: bool) -> SourceLoadFailure {
        SourceLoadFailure {
            plugin_id: plugin_id.to_string(),
            message: "duplicate name".to_string(),
            shadowed,
        }
    }

    fn entry(plugin_id: &str, system: bool) -> crate::plugin::renderer_registry::EntryRef {
        crate::plugin::renderer_registry::EntryRef {
            plugin_id: plugin_id.to_string(),
            plugin_version: "1.0.0".to_string(),
            plugin_system: system,
            entry: std::path::PathBuf::from("main.lua"),
            entry_version: 4,
            prepare: None,
            probe: None,
        }
    }

    #[test]
    fn the_builtin_source_loads_before_the_legacy_package() {
        // Same directory, listed in the wrong order: the built-in source must
        // still own its name so the legacy package is the shadowed one.
        let mut entries = vec![
            entry(crate::plugin::LEGACY_WORKSHOP_PACKAGE, true),
            entry("org.example.other", false),
            entry(crate::plugin::BUILTIN_WORKSHOP_PLUGIN, false),
        ];
        entries.sort_by_key(crate::plugin::renderer_registry::source_load_rank);
        assert_eq!(entries[0].plugin_id, crate::plugin::BUILTIN_WORKSHOP_PLUGIN);
        assert_eq!(entries[1].plugin_id, crate::plugin::LEGACY_WORKSHOP_PACKAGE);
        assert_eq!(entries[2].plugin_id, "org.example.other");
    }

    #[test]
    fn a_shadowed_source_does_not_fail_the_install() {
        let failures = vec![failure("org.example.old", true)];
        assert!(installed_source_problem(&failures, "org.example.old").is_none());
    }

    #[test]
    fn a_broken_source_still_fails_the_install() {
        let failures = vec![failure("org.example.new", false)];
        assert!(installed_source_problem(&failures, "org.example.new").is_some());
    }

    #[test]
    fn another_plugins_failure_is_not_the_installs_problem() {
        let failures = vec![failure("org.example.other", false)];
        assert!(installed_source_problem(&failures, "org.example.new").is_none());
    }
}
