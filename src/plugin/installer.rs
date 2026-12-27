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

pub(super) const INSTALLER_TMP_DIR: &str = ".install-tmp";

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
    if id == INSTALLER_TMP_DIR {
        return Err(install_fail(format!("reserved plugin id '{id}'")));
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
        use rustix::fs::{renameat, renameat_with, RenameFlags, CWD};
        use rustix::io::Errno;

        let target = self.dest_root.join(&self.id);
        match renameat(CWD, &self.extract_root, CWD, &target) {
            Ok(()) => {}
            Err(Errno::NOTEMPTY | Errno::EXIST) => {
                // The old plugin moves into staging atomically and is cleaned up by Drop.
                renameat_with(CWD, &self.extract_root, CWD, &target, RenameFlags::EXCHANGE)
                    .map_err(|e| {
                        install_fail(format!(
                            "cannot atomically replace {}; previous plugin kept: {e}",
                            target.display()
                        ))
                    })?;
            }
            Err(e) => return Err(install_fail(format!("install {}: {e}", target.display()))),
        }
        log::info!("installed plugin '{}' into {}", self.id, target.display());
        Ok(self.id.clone())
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

    let staging_root = dest_root.join(INSTALLER_TMP_DIR);
    std::fs::create_dir_all(&staging_root)
        .map_err(|e| install_fail(format!("mkdir {}: {e}", staging_root.display())))?;
    if !std::fs::symlink_metadata(&staging_root)
        .map_err(|e| install_fail(format!("stat {}: {e}", staging_root.display())))?
        .is_dir()
    {
        return Err(install_fail(format!(
            "invalid staging directory {}",
            staging_root.display()
        )));
    }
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
                std::io::copy(&mut entry, &mut f).map_err(|e| install_fail(e.to_string()))?;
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
        let report = crate::plugin::deps::check(&extract_root, &definition);
        if report.is_fatal(info.has_source) {
            return Err(install_fail(crate::plugin::deps::describe(
                &report.failures,
            )));
        }
        if !report.failures.is_empty() {
            log::warn!(
                "plugin '{}' installed with unusable components: {}",
                info.id,
                crate::plugin::deps::describe(&report.failures)
            );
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
        if file_name == INSTALLER_TMP_DIR {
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

    /// Archive writer for entries that are not text, such as renderer
    /// binaries.
    fn write_zip_raw(path: &Path, files: &[(&str, &[u8])]) {
        let file = std::fs::File::create(path).unwrap();
        let mut zip = zip::ZipWriter::new(file);
        let options = zip::write::SimpleFileOptions::default()
            .compression_method(zip::CompressionMethod::Stored)
            .unix_permissions(0o644);
        for (name, body) in files {
            zip.start_file(*name, options).unwrap();
            zip.write_all(body).unwrap();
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
    fn install_zip_rejects_a_renderer_that_cannot_start() {
        // A dynamic executable whose dependency name was rewritten to
        // something nothing provides.
        let Some(binary) = crate::plugin::deps::broken_dependency_binary("libc.so.6", "libc.so.9")
        else {
            return;
        };
        let root = tempfile::tempdir().unwrap();
        let archive = root.path().join("plugin.zip");
        let declared = format!(
            r#"{}
[renderers.scene]
bin = "bin/renderer"
types = ["scene"]
"#,
            manifest("org.example.deps")
        );
        write_zip_raw(
            &archive,
            &[
                ("plugin.toml", declared.as_bytes()),
                (
                    "files.txt",
                    b"plugin.toml\nfiles.txt\nmain.lua\nbin/renderer\n",
                ),
                ("main.lua", b"return {}\n"),
                ("bin/renderer", &binary),
            ],
        );

        with_xdg_data_home(root.path(), || {
            let error = install_zip(archive.to_str().unwrap()).unwrap_err();
            let text = format!("{error}");
            assert!(text.contains("cannot start"), "{text}");
            assert!(text.contains("renderer 'scene'"), "{text}");
            assert!(!root
                .path()
                .join("waywallen/plugins/org.example.deps")
                .exists());
        });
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
    fn install_zip_rejects_the_staging_directory_as_plugin_id() {
        let tmp = tempfile::tempdir().unwrap();
        let zip = tmp.path().join("plugin.zip");
        write_zip(&zip, &[("plugin.toml", &manifest(INSTALLER_TMP_DIR))]);
        with_xdg_data_home(tmp.path(), || {
            let path = zip.to_str().unwrap();
            assert!(inspect_zip(path)
                .unwrap_err()
                .to_string()
                .contains("reserved"));
            assert!(install_zip(path)
                .unwrap_err()
                .to_string()
                .contains("reserved"));
        });
    }

    #[test]
    fn install_zip_rejects_redirected_staging() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("waywallen/plugins");
        std::fs::create_dir_all(&plugins).unwrap();
        std::os::unix::fs::symlink(tmp.path(), plugins.join(INSTALLER_TMP_DIR)).unwrap();
        let zip = tmp.path().join("plugin.zip");
        write_zip(&zip, &[("plugin.toml", &manifest("org.example.redirect"))]);
        with_xdg_data_home(tmp.path(), || {
            let error = install_zip(zip.to_str().unwrap()).unwrap_err();
            assert!(error.to_string().contains("invalid staging directory"));
        });
    }

    #[test]
    fn delete_user_plugin_prefers_the_directory_named_after_the_plugin() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("waywallen/plugins");
        let id = "org.example.delete";
        write_plugin_dir(&plugins, ".install-backup-0000", id);
        write_plugin_dir(&plugins, id, id);

        with_xdg_data_home(tmp.path(), || {
            assert_eq!(delete_user_plugin(id).unwrap(), id);
        });
        assert!(!plugins.join(id).exists());
        assert!(plugins.join(".install-backup-0000/plugin.toml").is_file());
    }

    #[test]
    fn delete_user_plugin_skips_staging() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("waywallen/plugins");
        let id = "org.example.staged";
        write_plugin_dir(&plugins, INSTALLER_TMP_DIR, id);

        with_xdg_data_home(tmp.path(), || {
            let error = delete_user_plugin(id).unwrap_err();
            assert_eq!(
                error.to_string(),
                format!("plugin delete failed: user plugin '{id}' not found")
            );
        });
        assert!(plugins
            .join(INSTALLER_TMP_DIR)
            .join("plugin.toml")
            .is_file());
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
            let staging = tmp.path().join("waywallen/plugins").join(INSTALLER_TMP_DIR);
            assert!(std::fs::read_dir(staging).unwrap().next().is_none());
            assert!(plugin_dir.join("new.lua").is_file());
            assert!(!plugin_dir.join("old.lua").exists());
            assert_eq!(
                std::fs::read_to_string(plugin_dir.join("new.lua")).unwrap(),
                "return 'new'\n"
            );
        });
    }

    #[test]
    fn failed_install_keeps_the_previous_plugin_in_place() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("waywallen/plugins");
        let id = "org.example.keep";
        write_plugin_dir(&plugins, id, id);
        let zip = tmp.path().join("plugin.zip");
        write_zip(&zip, &[("plugin.toml", &manifest(id))]);
        with_xdg_data_home(tmp.path(), || {
            let prepared = prepare_install_zip(zip.to_str().unwrap()).unwrap();
            let staging = prepared.staging.clone();
            std::fs::remove_dir_all(&prepared.extract_root).unwrap();
            assert!(prepared.install().is_err());
            assert!(plugins.join(id).join("main.lua").is_file());
            assert!(!staging.exists());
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
