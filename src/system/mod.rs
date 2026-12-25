use std::fs;
use std::path::Path;

pub mod audio;
pub mod autostart;
pub(crate) mod dbus;
pub(crate) mod gamemode;
mod gpu;
pub(crate) mod mpris;
pub(crate) mod notifications;
pub(crate) mod power;
pub(crate) mod session;
pub(crate) mod trash;
pub(crate) mod tray;

pub use gpu::{format_drm_dev, parse_drm_dev, GpuInfo, GPU_DRM_DEV_KEY, RENDER_NODE_KEY};

/// Directory holding the shared libraries installed next to this program.
///
/// Renderers link `libwaywallen-bridge.so` while the daemon itself does not,
/// so the daemon has to hand its own library directory to every child. The
/// AppImage launcher exports it through the environment; a source install
/// otherwise depends on the user setting `LD_LIBRARY_PATH` by hand.
pub fn host_library_dir() -> Option<std::path::PathBuf> {
    library_dir_for(&std::env::current_exe().ok()?)
}

/// `<prefix>/lib` for an executable at `<prefix>/bin/<name>`.
fn library_dir_for(exe: &std::path::Path) -> Option<std::path::PathBuf> {
    let directory = exe.parent()?.parent()?.join("lib");
    directory.is_dir().then_some(directory)
}

/// The loader search path a child process needs, with the existing value kept
/// behind it.
pub fn library_search_path() -> Option<std::ffi::OsString> {
    let directory = host_library_dir()?;
    let mut search = std::ffi::OsString::from(directory);
    match std::env::var_os("LD_LIBRARY_PATH") {
        Some(existing) if !existing.is_empty() => {
            search.push(":");
            search.push(existing);
        }
        _ => {}
    }
    Some(search)
}

fn is_flatpak() -> bool {
    std::env::var_os("FLATPAK_ID").is_some_and(|id| !id.is_empty())
}

#[derive(Clone, Debug, Default)]
pub struct SystemInfo {
    os_name: String,
    gpus: Vec<GpuInfo>,
}

impl SystemInfo {
    pub fn load() -> Self {
        let os_name = match fs::read_to_string("/etc/os-release") {
            Ok(content) => parse_os_name(&content).unwrap_or_default(),
            Err(error) => {
                log::warn!("read /etc/os-release: {error}");
                String::new()
            }
        };
        Self {
            os_name,
            gpus: gpu::enumerate(),
        }
    }

    pub fn os_name(&self) -> &str {
        &self.os_name
    }

    pub fn gpus(&self) -> &[GpuInfo] {
        &self.gpus
    }

    pub fn has_render_device(&self, drm_dev: &str) -> bool {
        self.render_node_for_drm_dev(drm_dev).is_some()
    }

    pub fn render_node_for_drm_dev(&self, drm_dev: &str) -> Option<&Path> {
        let (major, minor) = parse_drm_dev(drm_dev)?;
        self.gpus
            .iter()
            .find(|gpu| gpu.matches_render(major, minor))?
            .render_node
            .as_deref()
    }

    #[cfg(test)]
    fn load_from(path: &Path) -> std::io::Result<Self> {
        let content = fs::read_to_string(path)?;
        Ok(Self {
            os_name: parse_os_name(&content).unwrap_or_default(),
            gpus: Vec::new(),
        })
    }
}

fn parse_os_name(content: &str) -> Option<String> {
    content.lines().filter_map(parse_name_line).last()
}

fn parse_name_line(line: &str) -> Option<String> {
    let line = line.trim();
    if line.is_empty() || line.starts_with('#') {
        return None;
    }
    let (key, value) = line.split_once('=')?;
    if key.trim() != "NAME" {
        return None;
    }
    parse_value(value.trim())
}

fn parse_value(value: &str) -> Option<String> {
    if let Some(inner) = value.strip_prefix('"').and_then(|v| v.strip_suffix('"')) {
        return unescape(inner);
    }
    if let Some(inner) = value.strip_prefix('\'').and_then(|v| v.strip_suffix('\'')) {
        return Some(inner.to_owned());
    }
    unescape(value)
}

fn unescape(value: &str) -> Option<String> {
    let mut result = String::with_capacity(value.len());
    let mut chars = value.chars();
    while let Some(ch) = chars.next() {
        if ch == '\\' {
            result.push(chars.next()?);
        } else {
            result.push(ch);
        }
    }
    Some(result)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;
    use std::path::PathBuf;

    #[test]
    fn library_directory_sits_beside_the_prefix() {
        let root = tempfile::tempdir().unwrap();
        let bin = root.path().join("bin");
        std::fs::create_dir_all(&bin).unwrap();
        let exe = bin.join("waywallen");
        std::fs::write(&exe, b"").unwrap();
        // No lib/ yet, so the directory is not usable.
        assert_eq!(library_dir_for(&exe), None);
        let lib = root.path().join("lib");
        std::fs::create_dir_all(&lib).unwrap();
        assert_eq!(library_dir_for(&exe), Some(lib));
    }

    #[test]
    fn parses_os_release_name() {
        assert_eq!(
            parse_os_name("ID=fedora\nNAME=\"Fedora Linux\"\n"),
            Some("Fedora Linux".to_owned())
        );
        assert_eq!(parse_os_name("NAME=Ubuntu\n"), Some("Ubuntu".to_owned()));
        assert_eq!(
            parse_os_name("NAME='Arch Linux'\n"),
            Some("Arch Linux".to_owned())
        );
        assert_eq!(
            parse_os_name("NAME=First\nNAME=Second\\ Linux\n"),
            Some("Second Linux".to_owned())
        );
    }

    #[test]
    fn loads_os_release_from_file() {
        let mut file = tempfile::NamedTempFile::new().unwrap();
        writeln!(file, "NAME=\"Test Linux\"").unwrap();

        let info = SystemInfo::load_from(file.path()).unwrap();

        assert_eq!(info.os_name, "Test Linux");
    }

    #[test]
    fn resolves_render_node_from_system_snapshot() {
        let info = SystemInfo {
            os_name: String::new(),
            gpus: vec![GpuInfo {
                render_node: Some(PathBuf::from("/dev/dri/renderD128")),
                render_major: 226,
                render_minor: 128,
                ..Default::default()
            }],
        };

        assert_eq!(
            info.render_node_for_drm_dev("226:128"),
            Some(Path::new("/dev/dri/renderD128"))
        );
        assert!(!info.has_render_device("226:129"));
        assert!(!info.has_render_device("invalid"));
    }
}
