use crate::error::{Error, Result};
use std::ffi::OsStr;
use std::io::ErrorKind;
use std::path::{Component, Path, PathBuf};

#[derive(Debug, Clone)]
pub struct PluginArchiveInfo {
    pub id: String,
    pub name: String,
    pub version: String,
    pub update: Option<String>,
    pub has_source: bool,
    pub renderers: Vec<String>,
}

/// The download is capped at 1 GiB, but a ZIP can declare far more than it
/// carries. Refuse an archive whose contents would expand past this.
const MAX_EXTRACTED_BYTES: u64 = 4 * 1024 * 1024 * 1024;

/// Copy at most `budget` bytes. The declared entry size is not trusted: a
/// deflate stream may inflate past it, so the limit has to be enforced on what
/// is actually written.
fn copy_bounded<R: std::io::Read, W: std::io::Write>(
    reader: &mut R,
    writer: &mut W,
    budget: u64,
) -> Result<u64> {
    let mut limited = std::io::Read::take(reader, budget.saturating_add(1));
    let copied = std::io::copy(&mut limited, writer).map_err(|e| install_fail(e.to_string()))?;
    if copied > budget {
        return Err(install_fail(format!(
            "archive expands past the {} byte limit",
            MAX_EXTRACTED_BYTES
        )));
    }
    Ok(copied)
}

fn install_fail(msg: impl Into<String>) -> Error {
    Error::PluginInstallFailed(msg.into())
}

fn delete_fail(msg: impl Into<String>) -> Error {
    Error::PluginDeleteFailed(msg.into())
}

fn user_plugins_dir_path() -> Option<PathBuf> {
    crate::plugin::renderer_registry::standard_plugin_dirs("plugins")
        .into_iter()
        .next_back()
}

fn user_plugins_dir() -> Result<PathBuf> {
    user_plugins_dir_path().ok_or_else(|| install_fail("no user plugin directory"))
}

const INSTALLER_BACKUP_PREFIX: &str = ".install-backup-";
const INSTALLER_COPY_PREFIX: &str = ".install-copy-";
const INSTALLER_TMP_PREFIX: &str = ".install-tmp";

/// Installer-owned siblings inside the user plugin directory. Only these names
/// are hidden from the plugin scanner; a plugin id may legitimately start with
/// a dot.
pub(crate) fn is_internal_install_dir(name: &OsStr) -> bool {
    let name = name.to_string_lossy();
    name.starts_with(INSTALLER_BACKUP_PREFIX)
        || name.starts_with(INSTALLER_COPY_PREFIX)
        || name.starts_with(INSTALLER_TMP_PREFIX)
}

fn read_plugin_id(manifest: &Path) -> std::result::Result<String, String> {
    #[derive(serde::Deserialize)]
    struct Manifest {
        plugin: Plugin,
    }
    #[derive(serde::Deserialize)]
    struct Plugin {
        id: String,
    }
    let text = std::fs::read_to_string(manifest).map_err(|e| e.to_string())?;
    let m: Manifest = toml::from_str(&text).map_err(|e| format!("parse plugin.toml: {e}"))?;
    Ok(m.plugin.id)
}

fn read_plugin_info_from_text(text: &str) -> std::result::Result<PluginArchiveInfo, String> {
    let manifest: crate::plugin::renderer_registry::PluginManifest =
        toml::from_str(text).map_err(|e| format!("parse plugin.toml: {e}"))?;
    plugin_info(&manifest)
}

fn plugin_info(
    manifest: &crate::plugin::renderer_registry::PluginManifest,
) -> std::result::Result<PluginArchiveInfo, String> {
    match (
        manifest.plugin.entry.as_ref(),
        manifest.plugin.entry_version,
    ) {
        (Some(_), Some(version)) if crate::plugin::source::supports_entry_version(version) => {}
        (Some(_), Some(version)) => {
            return Err(format!(
                "entry_version {version} is unsupported; supported versions are {:?}",
                crate::plugin::source::SUPPORTED_ENTRY_VERSIONS
            ));
        }
        (Some(_), None) => return Err("plugin.entry requires plugin.entry_version".into()),
        (None, _) => {}
    }
    let mut renderers: Vec<_> = manifest.renderers.keys().cloned().collect();
    if let Some(probe) = &manifest.plugin.probe {
        probe.validate().map_err(|e| e.to_string())?;
    }
    renderers.sort();
    Ok(PluginArchiveInfo {
        id: manifest.plugin.id.clone(),
        name: manifest.plugin.name.text().to_string(),
        version: manifest.plugin.version.clone(),
        update: manifest.plugin.update.clone(),
        has_source: manifest.plugin.entry.is_some(),
        renderers,
    })
}

fn read_plugin_info(manifest: &Path) -> std::result::Result<PluginArchiveInfo, String> {
    let text = std::fs::read_to_string(manifest).map_err(|e| e.to_string())?;
    read_plugin_info_from_text(&text)
}

fn validate_plugin_dir_name(id: &str) -> Result<()> {
    if id.is_empty() {
        return Err(install_fail("plugin id is empty"));
    }
    let mut components = Path::new(id).components();
    match (components.next(), components.next()) {
        (Some(Component::Normal(_)), None) if !id.contains(['/', '\\']) => Ok(()),
        _ => Err(install_fail(format!("unsafe plugin id '{id}'"))),
    }
}

fn apply_zip_mode<R: std::io::Read>(entry: &zip::read::ZipFile<'_, R>, path: &Path) -> Result<()> {
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        if let Some(mode) = entry.unix_mode() {
            std::fs::set_permissions(path, std::fs::Permissions::from_mode(mode))
                .map_err(|e| install_fail(format!("chmod {}: {e}", path.display())))?;
        }
    }
    #[cfg(not(unix))]
    {
        let _ = (entry, path);
    }
    Ok(())
}

fn remove_existing(path: &Path) -> Result<()> {
    match std::fs::symlink_metadata(path) {
        Ok(meta) if meta.is_dir() => std::fs::remove_dir_all(path)
            .map_err(|e| install_fail(format!("delete {}: {e}", path.display()))),
        Ok(_) => std::fs::remove_file(path)
            .map_err(|e| install_fail(format!("delete {}: {e}", path.display()))),
        Err(e) if e.kind() == ErrorKind::NotFound => Ok(()),
        Err(e) => Err(install_fail(format!("stat {}: {e}", path.display()))),
    }
}

fn unique_sibling(parent: &Path, prefix: &str) -> Result<PathBuf> {
    for _ in 0..16 {
        let candidate = parent.join(format!("{prefix}{}", uuid::Uuid::new_v4()));
        match std::fs::symlink_metadata(&candidate) {
            Err(error) if error.kind() == ErrorKind::NotFound => return Ok(candidate),
            Ok(_) => continue,
            Err(error) => {
                return Err(install_fail(format!(
                    "stat {}: {error}",
                    candidate.display()
                )))
            }
        }
    }
    Err(install_fail(format!(
        "could not allocate a temporary name in {}",
        parent.display()
    )))
}

fn copy_tree(source: &Path, destination: &Path) -> std::io::Result<()> {
    let metadata = std::fs::symlink_metadata(source)?;
    if metadata.file_type().is_symlink() {
        std::os::unix::fs::symlink(std::fs::read_link(source)?, destination)?;
    } else if metadata.is_dir() {
        std::fs::create_dir(destination)?;
        for entry in std::fs::read_dir(source)? {
            let entry = entry?;
            copy_tree(&entry.path(), &destination.join(entry.file_name()))?;
        }
        std::fs::set_permissions(destination, metadata.permissions())?;
    } else {
        std::fs::copy(source, destination)?;
    }
    Ok(())
}

pub fn inspect_zip(zip_path: &str) -> Result<PluginArchiveInfo> {
    let file =
        std::fs::File::open(zip_path).map_err(|e| install_fail(format!("open {zip_path}: {e}")))?;
    let mut archive =
        zip::ZipArchive::new(file).map_err(|e| install_fail(format!("read zip: {e}")))?;
    let mut manifest = archive
        .by_name("plugin.toml")
        .map_err(|_| install_fail("archive must contain plugin.toml at root"))?;
    let mut text = String::new();
    use std::io::Read;
    manifest
        .read_to_string(&mut text)
        .map_err(|e| install_fail(format!("read plugin.toml: {e}")))?;
    let info = read_plugin_info_from_text(&text).map_err(install_fail)?;
    validate_plugin_dir_name(&info.id)?;
    Ok(info)
}

pub fn inspect_user_plugin(plugin_id: &str) -> Result<Option<PluginArchiveInfo>> {
    validate_plugin_dir_name(plugin_id)?;
    let Some(dest_root) = user_plugins_dir_path() else {
        return Ok(None);
    };
    let manifest = dest_root.join(plugin_id).join("plugin.toml");
    if !manifest.is_file() {
        return Ok(None);
    }
    let info = read_plugin_info(&manifest).map_err(install_fail)?;
    Ok(Some(info))
}

pub struct PreparedPluginInstall {
    staging: PathBuf,
    extract_root: PathBuf,
    dest_root: PathBuf,
    id: String,
}

impl PreparedPluginInstall {
    pub fn plugin_id(&self) -> &str {
        &self.id
    }

    pub fn install(self) -> Result<String> {
        fn rename(from: &Path, to: &Path) -> std::io::Result<()> {
            std::fs::rename(from, to)
        }
        self.install_with(rename)
    }

    fn install_with(self, rename: impl Fn(&Path, &Path) -> std::io::Result<()>) -> Result<String> {
        let target = self.dest_root.join(&self.id);
        let backup = self.move_aside(&target, &rename)?;
        if let Err(error) = self.place_new(&target, &rename) {
            if let Some(backup) = backup {
                if let Err(restore) = rename(&backup, &target) {
                    return Err(install_fail(format!(
                        "{error}; restoring {} failed: {restore}; previous plugin is still at {}",
                        target.display(),
                        backup.display()
                    )));
                }
            }
            return Err(error);
        }
        if let Some(backup) = backup {
            if let Err(error) = remove_existing(&backup) {
                log::warn!(
                    "installed plugin '{}' but could not delete old copy {}: {error}",
                    self.id,
                    backup.display()
                );
            }
        }
        log::info!("installed plugin '{}' into {}", self.id, target.display());
        Ok(self.id.clone())
    }

    fn move_aside(
        &self,
        target: &Path,
        rename: &impl Fn(&Path, &Path) -> std::io::Result<()>,
    ) -> Result<Option<PathBuf>> {
        match std::fs::symlink_metadata(target) {
            Err(error) if error.kind() == ErrorKind::NotFound => return Ok(None),
            Err(error) => return Err(install_fail(format!("stat {}: {error}", target.display()))),
            Ok(_) => {}
        }
        let backup = unique_sibling(&self.dest_root, ".install-backup-")?;
        rename(target, &backup).map_err(|error| {
            install_fail(format!(
                "move {} aside to {}: {error}",
                target.display(),
                backup.display()
            ))
        })?;
        Ok(Some(backup))
    }

    fn place_new(
        &self,
        target: &Path,
        rename: &impl Fn(&Path, &Path) -> std::io::Result<()>,
    ) -> Result<()> {
        match rename(&self.extract_root, target) {
            Ok(()) => Ok(()),
            Err(error) if error.raw_os_error() == Some(libc::EXDEV) => {
                let copy = unique_sibling(&self.dest_root, ".install-copy-")?;
                let result = copy_tree(&self.extract_root, &copy)
                    .map_err(|error| {
                        install_fail(format!(
                            "copy {} to {}: {error}",
                            self.extract_root.display(),
                            copy.display()
                        ))
                    })
                    .and_then(|()| {
                        rename(&copy, target).map_err(|error| {
                            install_fail(format!(
                                "install {} to {}: {error}",
                                copy.display(),
                                target.display()
                            ))
                        })
                    });
                if result.is_err() {
                    if let Err(error) = remove_existing(&copy) {
                        log::warn!("cleanup {} failed: {error}", copy.display());
                    }
                }
                result
            }
            Err(error) => Err(install_fail(format!(
                "install {} to {}: {error}",
                self.extract_root.display(),
                target.display()
            ))),
        }
    }
}

impl Drop for PreparedPluginInstall {
    fn drop(&mut self) {
        if let Err(error) = std::fs::remove_dir_all(&self.staging) {
            if error.kind() != ErrorKind::NotFound {
                log::warn!("cleanup {} failed: {error}", self.staging.display());
            }
        }
    }
}

pub fn install_zip(zip_path: &str) -> Result<String> {
    prepare_install_zip(zip_path)?.install()
}

pub fn prepare_install_zip(zip_path: &str) -> Result<PreparedPluginInstall> {
    let file =
        std::fs::File::open(zip_path).map_err(|e| install_fail(format!("open {zip_path}: {e}")))?;
    let mut archive =
        zip::ZipArchive::new(file).map_err(|e| install_fail(format!("read zip: {e}")))?;

    let dest_root = user_plugins_dir()?;
    std::fs::create_dir_all(&dest_root)
        .map_err(|e| install_fail(format!("mkdir {}: {e}", dest_root.display())))?;

    let staging_root = dest_root.join(".install-tmp");
    std::fs::create_dir_all(&staging_root)
        .map_err(|e| install_fail(format!("mkdir {}: {e}", staging_root.display())))?;
    let staging = staging_root.join(uuid::Uuid::new_v4().to_string());
    let extract_root = staging.join("archive");
    std::fs::create_dir_all(&extract_root)
        .map_err(|e| install_fail(format!("mkdir {}: {e}", extract_root.display())))?;
    let mut prepared = PreparedPluginInstall {
        staging,
        extract_root: extract_root.clone(),
        dest_root,
        id: String::new(),
    };

    let result = (|| {
        let mut written: u64 = 0;
        let mut declared: u64 = 0;
        for i in 0..archive.len() {
            let entry = archive
                .by_index_raw(i)
                .map_err(|e| install_fail(e.to_string()))?;
            declared = declared.saturating_add(entry.size());
        }
        if declared > MAX_EXTRACTED_BYTES {
            return Err(install_fail(format!(
                "archive expands to {declared} bytes; the limit is {MAX_EXTRACTED_BYTES}"
            )));
        }
        for i in 0..archive.len() {
            let mut entry = archive
                .by_index(i)
                .map_err(|e| install_fail(e.to_string()))?;
            // `enclosed_name` rejects absolute paths and `..` traversal.
            let rel = match entry.enclosed_name() {
                Some(p) => p.to_path_buf(),
                None => {
                    return Err(install_fail(format!(
                        "unsafe path in archive: {}",
                        entry.name()
                    )))
                }
            };
            if rel.as_os_str().is_empty() {
                continue;
            }
            let out = extract_root.join(&rel);
            if entry.is_dir() {
                std::fs::create_dir_all(&out).map_err(|e| install_fail(e.to_string()))?;
                apply_zip_mode(&entry, &out)?;
            } else {
                if let Some(parent) = out.parent() {
                    std::fs::create_dir_all(parent).map_err(|e| install_fail(e.to_string()))?;
                }
                let mut f = std::fs::File::create(&out).map_err(|e| install_fail(e.to_string()))?;
                let remaining = MAX_EXTRACTED_BYTES.saturating_sub(written);
                written = written.saturating_add(copy_bounded(&mut entry, &mut f, remaining)?);
                apply_zip_mode(&entry, &out)?;
            }
        }

        let manifest = extract_root.join("plugin.toml");
        if !manifest.is_file() {
            return Err(install_fail("archive must contain plugin.toml at root"));
        }
        let definition: crate::plugin::renderer_registry::PluginManifest = toml::from_str(
            &std::fs::read_to_string(&manifest).map_err(|e| install_fail(e.to_string()))?,
        )
        .map_err(|e| install_fail(e.to_string()))?;
        let info = plugin_info(&definition).map_err(install_fail)?;
        if let Some(probe) = &definition.plugin.probe {
            let files = crate::plugin::renderer_registry::read_plugin_files(&extract_root)
                .map_err(|e| install_fail(e.to_string()))?;
            crate::probe::program::Program::open(&info.id, &extract_root, probe, &files)
                .map_err(|e| install_fail(format!("invalid plugin.probe: {e:#}")))?;
        }
        let id = info.id;
        validate_plugin_dir_name(&id)?;
        Ok(id)
    })();
    prepared.id = result?;
    Ok(prepared)
}

pub fn delete_user_plugin(plugin_id: &str) -> Result<String> {
    if plugin_id.is_empty() {
        return Err(delete_fail("plugin id is empty"));
    }

    let dest_root =
        user_plugins_dir_path().ok_or_else(|| delete_fail("no user plugin directory"))?;
    let entries = match std::fs::read_dir(&dest_root) {
        Ok(entries) => entries,
        Err(e) if e.kind() == ErrorKind::NotFound => {
            return Err(delete_fail(format!("user plugin '{plugin_id}' not found")));
        }
        Err(e) => return Err(delete_fail(format!("read {}: {e}", dest_root.display()))),
    };
    let dest_root_canon = dest_root
        .canonicalize()
        .map_err(|e| delete_fail(format!("canonicalize {}: {e}", dest_root.display())))?;

    let mut fallback = None;
    for entry in entries.flatten() {
        let plugin_dir = entry.path();
        let Ok(file_type) = entry.file_type() else {
            continue;
        };
        if !file_type.is_dir() {
            continue;
        }
        let file_name = entry.file_name();
        if is_internal_install_dir(&file_name) {
            continue;
        }

        let manifest = plugin_dir.join("plugin.toml");
        if !manifest.is_file() {
            continue;
        }
        let id = match read_plugin_id(&manifest) {
            Ok(id) => id,
            Err(e) => {
                log::warn!("skip {} while deleting plugin: {e}", manifest.display());
                continue;
            }
        };
        if id != plugin_id {
            continue;
        }

        if file_name == OsStr::new(plugin_id) {
            return delete_plugin_dir(&dest_root_canon, &plugin_dir, &id);
        }
        if fallback.is_none() {
            fallback = Some((plugin_dir, id));
        }
    }

    if let Some((plugin_dir, id)) = fallback {
        return delete_plugin_dir(&dest_root_canon, &plugin_dir, &id);
    }
    Err(delete_fail(format!("user plugin '{plugin_id}' not found")))
}

fn delete_plugin_dir(dest_root_canon: &Path, plugin_dir: &Path, plugin_id: &str) -> Result<String> {
    let plugin_dir_canon = plugin_dir
        .canonicalize()
        .map_err(|e| delete_fail(format!("canonicalize {}: {e}", plugin_dir.display())))?;
    if !plugin_dir_canon.starts_with(dest_root_canon) {
        return Err(delete_fail(format!(
            "plugin '{plugin_id}' is outside the user plugin directory"
        )));
    }

    std::fs::remove_dir_all(plugin_dir)
        .map_err(|e| delete_fail(format!("delete {}: {e}", plugin_dir.display())))?;
    log::info!(
        "deleted user plugin '{plugin_id}' from {}",
        plugin_dir.display()
    );
    Ok(plugin_id.to_string())
}

/// Recover plugins left mid-install: restore a rollback copy when the live
/// plugin directory is missing, remove it when the live directory is present,
/// and delete incomplete copies. Called before scanning plugins at daemon
/// startup; scanning itself must not mutate the plugin directory.
pub fn recover_interrupted_installs() {
    let Some(dest_root) = user_plugins_dir_path() else {
        return;
    };
    recover_interrupted_installs_in(&dest_root);
}

fn recover_interrupted_installs_in(dest_root: &Path) {
    let entries = match std::fs::read_dir(dest_root) {
        Ok(entries) => entries,
        Err(error) if error.kind() == ErrorKind::NotFound => return,
        Err(error) => {
            log::warn!(
                "read {} while recovering interrupted plugin installs: {error}",
                dest_root.display()
            );
            return;
        }
    };
    for entry in entries.flatten() {
        let Ok(file_type) = entry.file_type() else {
            continue;
        };
        if !file_type.is_dir() {
            continue;
        }
        let name = entry.file_name();
        let name = name.to_string_lossy();
        if name.starts_with(INSTALLER_BACKUP_PREFIX) {
            recover_plugin_backup(dest_root, &entry.path());
        } else if name.starts_with(INSTALLER_COPY_PREFIX) {
            if let Err(error) = remove_existing(&entry.path()) {
                log::warn!(
                    "could not delete incomplete plugin copy {}: {error}",
                    entry.path().display()
                );
            }
        }
    }
}

fn recover_plugin_backup(dest_root: &Path, backup: &Path) {
    let manifest = backup.join("plugin.toml");
    let id = match read_plugin_id(&manifest) {
        Ok(id) => id,
        Err(error) => {
            log::warn!("skip plugin backup {}: {error}", backup.display());
            return;
        }
    };
    if let Err(error) = validate_plugin_dir_name(&id) {
        log::warn!("skip plugin backup {}: {error}", backup.display());
        return;
    }
    let target = dest_root.join(&id);
    match std::fs::symlink_metadata(&target) {
        Ok(_) => {
            if let Err(error) = remove_existing(backup) {
                log::warn!(
                    "installed plugin '{id}' is present but old copy {} could not be deleted: {error}",
                    backup.display()
                );
            }
        }
        Err(error) if error.kind() == ErrorKind::NotFound => match std::fs::rename(backup, &target)
        {
            Ok(()) => log::info!(
                "restored plugin '{id}' from interrupted install at {}",
                target.display()
            ),
            Err(error) => log::warn!(
                "could not restore plugin '{id}' from {} to {}: {error}",
                backup.display(),
                target.display()
            ),
        },
        Err(error) => log::warn!(
            "stat {} while recovering plugin '{id}': {error}",
            target.display()
        ),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::OsString;
    use std::io::Write;
    use std::sync::Mutex;

    static ENV_LOCK: Mutex<()> = Mutex::new(());

    struct XdgDataHomeGuard {
        old: Option<OsString>,
    }

    impl XdgDataHomeGuard {
        fn set(path: &Path) -> Self {
            let old = std::env::var_os("XDG_DATA_HOME");
            std::env::set_var("XDG_DATA_HOME", path);
            Self { old }
        }
    }

    impl Drop for XdgDataHomeGuard {
        fn drop(&mut self) {
            if let Some(old) = &self.old {
                std::env::set_var("XDG_DATA_HOME", old);
            } else {
                std::env::remove_var("XDG_DATA_HOME");
            }
        }
    }

    fn with_xdg_data_home<T>(path: &Path, f: impl FnOnce() -> T) -> T {
        let _lock = ENV_LOCK.lock().unwrap();
        let _guard = XdgDataHomeGuard::set(path);
        f()
    }

    fn write_zip(path: &Path, files: &[(&str, &str)]) {
        let file = std::fs::File::create(path).unwrap();
        let mut zip = zip::ZipWriter::new(file);
        let options = zip::write::SimpleFileOptions::default()
            .compression_method(zip::CompressionMethod::Stored)
            .unix_permissions(0o644);
        for (name, body) in files {
            zip.start_file(name, options).unwrap();
            zip.write_all(body.as_bytes()).unwrap();
        }
        zip.finish().unwrap();
    }

    fn manifest(id: &str) -> String {
        format!(
            r#"[plugin]
id = "{id}"
name = "Test"
version = "1.0.0"
"#
        )
    }

    #[test]
    fn extraction_stops_when_a_stream_outgrows_the_budget() {
        // A ZIP can declare a small size and inflate past it, so the limit
        // has to be enforced on the bytes actually written.
        let mut source = std::io::repeat(0u8);
        let mut sink = std::io::sink();
        let error = copy_bounded(&mut source, &mut sink, 1024).expect_err("must stop");
        assert!(error.to_string().contains("expands past"), "{error}");
    }

    #[test]
    fn install_zip_accepts_plugin_root_archive() {
        let tmp = tempfile::tempdir().unwrap();
        let zip_path = tmp.path().join("plugin.zip");
        write_zip(
            &zip_path,
            &[
                ("plugin.toml", &manifest("org.example.root")),
                ("files.txt", "plugin.toml\nfiles.txt\nmain.lua\n"),
                ("main.lua", "return {}\n"),
            ],
        );

        with_xdg_data_home(tmp.path(), || {
            let id = install_zip(zip_path.to_str().unwrap()).unwrap();
            assert_eq!(id, "org.example.root");
            let plugin_dir = tmp.path().join("waywallen/plugins/org.example.root");
            assert!(plugin_dir.join("plugin.toml").is_file());
            assert!(plugin_dir.join("files.txt").is_file());
            assert!(plugin_dir.join("main.lua").is_file());
            assert!(!tmp.path().join("waywallen/plugins/plugin.toml").exists());
        });
    }

    fn write_plugin_dir(plugins: &Path, directory: &str, id: &str) {
        let dir = plugins.join(directory);
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join("plugin.toml"), manifest(id)).unwrap();
        std::fs::write(dir.join("files.txt"), "plugin.toml\nfiles.txt\nmain.lua\n").unwrap();
        std::fs::write(
            dir.join("main.lua"),
            format!("return '{{}}' -- {directory}\n"),
        )
        .unwrap();
    }

    #[test]
    fn recover_interrupted_install_restores_backup_when_plugin_is_missing() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("waywallen/plugins");
        let id = "org.example.recover";
        write_plugin_dir(&plugins, ".install-backup-0000", id);

        with_xdg_data_home(tmp.path(), || {
            recover_interrupted_installs();
            let scan = crate::plugin::renderer_registry::scan_plugins(&plugins, false);
            assert_eq!(scan.plugins.len(), 1);
            assert_eq!(scan.plugins[0].id, id);
        });
        assert!(plugins.join(id).join("plugin.toml").is_file());
        assert!(!plugins.join(".install-backup-0000").exists());
    }

    #[test]
    fn recover_interrupted_install_removes_backup_and_copy_when_plugin_is_present() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("waywallen/plugins");
        let id = "org.example.recover";
        write_plugin_dir(&plugins, ".install-backup-0000", id);
        write_plugin_dir(&plugins, id, id);
        std::fs::write(plugins.join(id).join("main.lua"), "return {} -- new\n").unwrap();
        write_plugin_dir(&plugins, ".install-copy-0000", id);

        with_xdg_data_home(tmp.path(), || {
            recover_interrupted_installs();
        });
        assert_eq!(
            std::fs::read_to_string(plugins.join(id).join("main.lua")).unwrap(),
            "return {} -- new\n"
        );
        assert!(!plugins.join(".install-backup-0000").exists());
        assert!(!plugins.join(".install-copy-0000").exists());
    }

    #[test]
    fn scanning_plugins_does_not_recover_interrupted_installs() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("waywallen/plugins");
        let id = "org.example.scanonly";
        write_plugin_dir(&plugins, ".install-backup-0000", id);

        let scan = crate::plugin::renderer_registry::scan_plugins(&plugins, false);
        assert!(scan.plugins.is_empty());
        assert!(!plugins.join(id).exists());
        assert!(plugins.join(".install-backup-0000").is_dir());
    }

    #[test]
    fn delete_user_plugin_prefers_the_directory_named_after_the_plugin() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("waywallen/plugins");
        let id = "org.example.delete";
        // The rollback copy keeps the same manifest id; deletion must still
        // remove the real plugin directory, not the copy.
        write_plugin_dir(&plugins, ".install-backup-0000", id);
        write_plugin_dir(&plugins, id, id);

        with_xdg_data_home(tmp.path(), || {
            assert_eq!(delete_user_plugin(id).unwrap(), id);
        });
        assert!(!plugins.join(id).exists());
        assert!(plugins.join(".install-backup-0000/plugin.toml").is_file());
    }

    #[test]
    fn delete_user_plugin_skips_installer_internal_directories() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("waywallen/plugins");
        let id = "org.example.onlybackup";
        write_plugin_dir(&plugins, ".install-backup-0000", id);

        with_xdg_data_home(tmp.path(), || {
            let error = delete_user_plugin(id).unwrap_err();
            assert_eq!(
                error.to_string(),
                format!("plugin delete failed: user plugin '{id}' not found")
            );
        });
        assert!(plugins.join(".install-backup-0000/plugin.toml").is_file());
    }

    #[test]
    fn delete_user_plugin_falls_back_to_manifest_id() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("waywallen/plugins");
        let id = "org.example.fallback";
        write_plugin_dir(&plugins, "legacy-directory-name", id);

        with_xdg_data_home(tmp.path(), || {
            assert_eq!(delete_user_plugin(id).unwrap(), id);
        });
        assert!(!plugins.join("legacy-directory-name").exists());
    }

    #[test]
    fn install_zip_accepts_dot_prefixed_plugin_id() {
        let tmp = tempfile::tempdir().unwrap();
        let zip_path = tmp.path().join("plugin.zip");
        write_zip(
            &zip_path,
            &[
                ("plugin.toml", &manifest(".dotplugin")),
                ("files.txt", "plugin.toml\nfiles.txt\nmain.lua\n"),
                ("main.lua", "return {}\n"),
            ],
        );

        with_xdg_data_home(tmp.path(), || {
            let id = install_zip(zip_path.to_str().unwrap()).unwrap();
            assert_eq!(id, ".dotplugin");
            let plugins = tmp.path().join("waywallen/plugins");
            assert!(plugins.join(".dotplugin/plugin.toml").is_file());
            let scan = crate::plugin::renderer_registry::scan_plugins(&plugins, false);
            assert_eq!(scan.plugins.len(), 1);
            assert_eq!(scan.plugins[0].id, ".dotplugin");
        });
    }

    #[test]
    fn invalid_probe_does_not_overwrite_an_installed_plugin() {
        let root = tempfile::tempdir().unwrap();
        let archive = root.path().join("plugin.zip");
        let id = "org.example.probe";
        let valid = manifest(id);
        write_zip(
            &archive,
            &[
                ("plugin.toml", &valid),
                ("files.txt", "plugin.toml\nfiles.txt\nmain.lua\n"),
                ("main.lua", "return {} -- original"),
            ],
        );
        with_xdg_data_home(root.path(), || {
            install_zip(archive.to_str().unwrap()).unwrap();
            let invalid =
                format!("{valid}\n[plugin.probe]\nentry='probe.lua'\nversion=1\ntypes=['scene']\n");
            write_zip(
                &archive,
                &[
                    ("plugin.toml", &invalid),
                    ("files.txt", "plugin.toml\nfiles.txt\nmain.lua\nprobe.lua\n"),
                    ("main.lua", "return {} -- replacement"),
                ],
            );
            assert!(install_zip(archive.to_str().unwrap()).is_err());
            assert_eq!(
                std::fs::read_to_string(
                    root.path()
                        .join("waywallen/plugins")
                        .join(id)
                        .join("main.lua")
                )
                .unwrap(),
                "return {} -- original"
            );
        });
    }

    #[test]
    fn inspect_zip_reads_plugin_root_manifest() {
        let tmp = tempfile::tempdir().unwrap();
        let zip_path = tmp.path().join("plugin.zip");
        write_zip(
            &zip_path,
            &[
                (
                    "plugin.toml",
                    r#"[plugin]
id = "org.example.inspect"
name = "Inspect"
version = "2.1.0"
update = "https://example.org/inspect/update.json"
entry = "main.lua"
entry_version = 4

[renderers.scene]
bin = "bin/renderer"
types = ["scene"]
"#,
                ),
                ("files.txt", "plugin.toml\nfiles.txt\nmain.lua\n"),
                ("main.lua", "return {}\n"),
            ],
        );

        let info = inspect_zip(zip_path.to_str().unwrap()).unwrap();
        assert_eq!(info.id, "org.example.inspect");
        assert_eq!(info.name, "Inspect");
        assert_eq!(info.version, "2.1.0");
        assert_eq!(
            info.update.as_deref(),
            Some("https://example.org/inspect/update.json")
        );
        assert!(info.has_source);
        assert_eq!(info.renderers, vec!["scene".to_string()]);
    }

    #[test]
    fn install_zip_rejects_unsupported_entry_version_before_overwrite() {
        let tmp = tempfile::tempdir().unwrap();
        let current_zip = tmp.path().join("current.zip");
        let unsupported_zip = tmp.path().join("unsupported.zip");
        write_zip(
            &current_zip,
            &[
                (
                    "plugin.toml",
                    r#"[plugin]
id = "org.example.version"
name = "Version"
entry = "main.lua"
entry_version = 4
"#,
                ),
                ("files.txt", "plugin.toml\nfiles.txt\nmain.lua\n"),
                ("main.lua", "return 'current'\n"),
            ],
        );
        write_zip(
            &unsupported_zip,
            &[
                (
                    "plugin.toml",
                    r#"[plugin]
id = "org.example.version"
name = "Version"
entry = "main.lua"
entry_version = 2
"#,
                ),
                ("files.txt", "plugin.toml\nfiles.txt\nmain.lua\n"),
                ("main.lua", "return 'unsupported'\n"),
            ],
        );

        with_xdg_data_home(tmp.path(), || {
            install_zip(current_zip.to_str().unwrap()).unwrap();
            let error = install_zip(unsupported_zip.to_str().unwrap()).unwrap_err();
            assert!(error.to_string().contains("entry_version 2 is unsupported"));
            let entry = tmp
                .path()
                .join("waywallen/plugins/org.example.version/main.lua");
            assert_eq!(
                std::fs::read_to_string(entry).unwrap(),
                "return 'current'\n"
            );
        });
    }

    #[test]
    fn inspect_zip_rejects_missing_entry_version() {
        let tmp = tempfile::tempdir().unwrap();
        let zip_path = tmp.path().join("missing-version.zip");
        write_zip(
            &zip_path,
            &[
                (
                    "plugin.toml",
                    r#"[plugin]
id = "org.example.missing-version"
name = "Missing version"
entry = "main.lua"
"#,
                ),
                ("files.txt", "plugin.toml\nfiles.txt\nmain.lua\n"),
                ("main.lua", "return {}\n"),
            ],
        );

        let error = inspect_zip(zip_path.to_str().unwrap()).unwrap_err();
        assert!(error
            .to_string()
            .contains("plugin.entry requires plugin.entry_version"));
    }

    #[test]
    fn install_zip_overwrites_existing_plugin_directory() {
        let tmp = tempfile::tempdir().unwrap();
        let first_zip = tmp.path().join("first.zip");
        let second_zip = tmp.path().join("second.zip");
        write_zip(
            &first_zip,
            &[
                ("plugin.toml", &manifest("org.example.overwrite")),
                ("files.txt", "plugin.toml\nfiles.txt\nold.lua\n"),
                ("old.lua", "return 'old'\n"),
            ],
        );
        write_zip(
            &second_zip,
            &[
                ("plugin.toml", &manifest("org.example.overwrite")),
                ("files.txt", "plugin.toml\nfiles.txt\nnew.lua\n"),
                ("new.lua", "return 'new'\n"),
            ],
        );

        with_xdg_data_home(tmp.path(), || {
            let id = install_zip(first_zip.to_str().unwrap()).unwrap();
            assert_eq!(id, "org.example.overwrite");
            let id = install_zip(second_zip.to_str().unwrap()).unwrap();
            assert_eq!(id, "org.example.overwrite");

            let plugin_dir = tmp.path().join("waywallen/plugins/org.example.overwrite");
            assert!(plugin_dir.join("new.lua").is_file());
            assert!(!plugin_dir.join("old.lua").exists());
            assert_eq!(
                std::fs::read_to_string(plugin_dir.join("new.lua")).unwrap(),
                "return 'new'\n"
            );
        });
    }

    #[test]
    fn failed_install_restores_the_previous_plugin() {
        let tmp = tempfile::tempdir().unwrap();
        let first_zip = tmp.path().join("first.zip");
        let second_zip = tmp.path().join("second.zip");
        let id = "org.example.rollback";
        write_zip(
            &first_zip,
            &[
                ("plugin.toml", &manifest(id)),
                ("files.txt", "plugin.toml\nfiles.txt\nold.lua\n"),
                ("old.lua", "return 'old'\n"),
            ],
        );
        write_zip(
            &second_zip,
            &[
                ("plugin.toml", &manifest(id)),
                ("files.txt", "plugin.toml\nfiles.txt\nnew.lua\n"),
                ("new.lua", "return 'new'\n"),
            ],
        );

        with_xdg_data_home(tmp.path(), || {
            install_zip(first_zip.to_str().unwrap()).unwrap();
            let plugins = tmp.path().join("waywallen/plugins");
            let prepared = prepare_install_zip(second_zip.to_str().unwrap()).unwrap();
            let extract_root = prepared.extract_root.clone();
            let error = prepared
                .install_with(|from, to| {
                    if from == extract_root.as_path() {
                        Err(std::io::Error::other("injected rename failure"))
                    } else {
                        std::fs::rename(from, to)
                    }
                })
                .unwrap_err();
            assert!(error.to_string().contains("injected rename failure"));
            let plugin_dir = plugins.join(id);
            assert_eq!(
                std::fs::read_to_string(plugin_dir.join("old.lua")).unwrap(),
                "return 'old'\n"
            );
            assert!(!plugin_dir.join("new.lua").exists());
            let leftovers: Vec<_> = std::fs::read_dir(&plugins)
                .unwrap()
                .map(|entry| entry.unwrap().file_name())
                .filter(|name| {
                    let name = name.to_string_lossy();
                    name.starts_with(".install-backup-") || name.starts_with(".install-copy-")
                })
                .collect();
            assert!(leftovers.is_empty(), "{leftovers:?}");
            assert_eq!(
                std::fs::read_dir(plugins.join(".install-tmp"))
                    .unwrap()
                    .count(),
                0
            );
        });
    }

    #[test]
    fn cross_device_install_falls_back_to_copying_inside_the_plugin_directory() {
        let tmp = tempfile::tempdir().unwrap();
        let first_zip = tmp.path().join("first.zip");
        let second_zip = tmp.path().join("second.zip");
        let id = "org.example.cross-device";
        write_zip(
            &first_zip,
            &[
                ("plugin.toml", &manifest(id)),
                ("files.txt", "plugin.toml\nfiles.txt\nold.lua\n"),
                ("old.lua", "return 'old'\n"),
            ],
        );
        write_zip(
            &second_zip,
            &[
                ("plugin.toml", &manifest(id)),
                ("files.txt", "plugin.toml\nfiles.txt\nnew.lua\n"),
                ("new.lua", "return 'new'\n"),
            ],
        );

        with_xdg_data_home(tmp.path(), || {
            install_zip(first_zip.to_str().unwrap()).unwrap();
            let plugins = tmp.path().join("waywallen/plugins");
            let prepared = prepare_install_zip(second_zip.to_str().unwrap()).unwrap();
            let extract_root = prepared.extract_root.clone();
            let installed = prepared
                .install_with(|from, to| {
                    if from == extract_root.as_path() {
                        Err(std::io::Error::from_raw_os_error(libc::EXDEV))
                    } else {
                        std::fs::rename(from, to)
                    }
                })
                .unwrap();
            assert_eq!(installed, id);
            let plugin_dir = plugins.join(id);
            assert_eq!(
                std::fs::read_to_string(plugin_dir.join("new.lua")).unwrap(),
                "return 'new'\n"
            );
            assert!(!plugin_dir.join("old.lua").exists());
            let leftovers: Vec<_> = std::fs::read_dir(&plugins)
                .unwrap()
                .map(|entry| entry.unwrap().file_name())
                .filter(|name| {
                    let name = name.to_string_lossy();
                    name.starts_with(".install-backup-") || name.starts_with(".install-copy-")
                })
                .collect();
            assert!(leftovers.is_empty(), "{leftovers:?}");
        });
    }

    #[test]
    fn install_zip_rejects_top_level_plugin_directory() {
        let tmp = tempfile::tempdir().unwrap();
        let zip_path = tmp.path().join("plugin.zip");
        write_zip(
            &zip_path,
            &[
                ("bundle/plugin.toml", &manifest("org.example.top")),
                ("bundle/files.txt", "plugin.toml\nfiles.txt\nmain.lua\n"),
                ("bundle/main.lua", "return {}\n"),
            ],
        );

        with_xdg_data_home(tmp.path(), || {
            let err = install_zip(zip_path.to_str().unwrap()).unwrap_err();
            assert_eq!(
                err.to_string(),
                "plugin install failed: archive must contain plugin.toml at root"
            );
            assert!(!tmp
                .path()
                .join("waywallen/plugins/org.example.top")
                .exists());
        });
    }
}
