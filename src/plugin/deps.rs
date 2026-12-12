//! Install-time resolution of a plugin's renderer dependencies.
//!
//! A plugin whose renderer cannot resolve a shared library installs cleanly
//! and only fails when a wallpaper is applied, where what the user sees is an
//! exit status rather than the name of the library. Resolving the
//! dependencies while the archive is still in staging turns that into a
//! message that names the library.

use std::collections::BTreeSet;
use std::ffi::OsStr;
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

use crate::plugin::renderer_registry::PluginManifest;

/// Program header type of the dynamic loader path.
const PT_INTERP: u32 = 3;
/// Program header entries are at least this large on 64-bit targets.
const PROGRAM_HEADER_SIZE: usize = 56;
/// Upper bound on the program header table read from an untrusted file.
const MAX_PROGRAM_HEADER_BYTES: u64 = 64 * 1024;
/// Upper bound on `PT_INTERP`, which is a path.
const MAX_INTERP_BYTES: u64 = 4096;
/// A loader that has not finished tracing by now is treated as unverifiable.
const TRACE_TIMEOUT: Duration = Duration::from_secs(10);
const TRACE_POLL: Duration = Duration::from_millis(20);
/// Long lists are truncated so the message stays readable.
const MAX_REPORTED_LIBRARIES: usize = 8;
/// Loader messages are clipped for the same reason.
const MAX_REPORTED_DETAIL: usize = 200;

/// A binary that cannot start, with what stops it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct UnresolvedBinary {
    /// Human-readable component label, e.g. `renderer 'wescene-renderer'`.
    pub component: String,
    /// Libraries the loader could not resolve.
    pub missing: Vec<String>,
    /// Loader message for failures that are not a plain missing library, such
    /// as an incompatible executable or a broken dependency graph.
    pub detail: Option<String>,
}

impl UnresolvedBinary {
    fn reason(&self) -> String {
        if let Some(detail) = &self.detail {
            return detail.clone();
        }
        let mut libraries = self
            .missing
            .iter()
            .take(MAX_REPORTED_LIBRARIES)
            .cloned()
            .collect::<Vec<_>>();
        if self.missing.len() > libraries.len() {
            libraries.push(format!("and {} more", self.missing.len() - libraries.len()));
        }
        format!("missing {}", libraries.join(", "))
    }

    fn is_empty(&self) -> bool {
        self.missing.is_empty() && self.detail.is_none()
    }
}

/// Renders collected failures as one install error message.
///
/// Kept to a single sentence because install failures surface in a toast,
/// which wraps but does not scroll.
pub fn describe(failures: &[UnresolvedBinary]) -> String {
    // Components that miss the same libraries are reported once, so a plugin
    // with three renderers sharing a dependency list stays readable.
    let mut grouped: Vec<(String, Vec<&str>)> = Vec::new();
    for failure in failures {
        let reason = failure.reason();
        match grouped.iter_mut().find(|(existing, _)| *existing == reason) {
            Some((_, components)) => components.push(&failure.component),
            None => grouped.push((reason, vec![&failure.component])),
        }
    }
    let lines = grouped
        .into_iter()
        .map(|(reason, components)| format!("{} cannot start: {reason}", components.join(", ")))
        .collect::<Vec<_>>();
    lines.join("; ")
}

/// Outcome of resolving a plugin's binaries.
#[derive(Debug, Default)]
pub struct Report {
    /// Components whose binary cannot start.
    pub failures: Vec<UnresolvedBinary>,
    /// Components whose binary resolved.
    pub healthy: usize,
}

impl Report {
    /// Whether the package is unusable as a whole.
    ///
    /// A plugin that also serves wallpapers through its Lua entry keeps
    /// working when one renderer cannot start, so it is installed and only
    /// logged. A package that is nothing but broken renderers is refused.
    pub fn is_fatal(&self, has_source: bool) -> bool {
        !self.failures.is_empty() && self.healthy == 0 && !has_source
    }
}

/// Resolves the dependencies of every renderer and web-helper binary the
/// manifest declares, using the environment a renderer would inherit.
///
/// Binaries that are not dynamically linked ELF executables are skipped:
/// only those can fail on a shared library.
pub fn check(root: &Path, manifest: &PluginManifest) -> Report {
    // The loader is taken from this process, never from the archive: a
    // plugin controls its own `PT_INTERP`, so executing that path would let
    // installing a package run arbitrary programs.
    let Some(loader) = elf_interpreter(Path::new("/proc/self/exe")) else {
        return Report::default();
    };
    let search = crate::system::library_search_path();
    let mut report = Report::default();
    for (component, path) in declared_binaries(root, manifest) {
        if elf_interpreter(&path).is_none() {
            continue;
        }
        let trace = trace(&loader, &path, search.as_deref());
        let failure = UnresolvedBinary {
            component,
            missing: trace.missing,
            detail: trace.detail,
        };
        if failure.is_empty() {
            report.healthy += 1;
        } else {
            report.failures.push(failure);
        }
    }
    report
}

/// Binaries declared by the manifest, deduplicated by path because a renderer
/// and a web helper may share one executable.
fn declared_binaries(root: &Path, manifest: &PluginManifest) -> Vec<(String, PathBuf)> {
    let mut declarations = Vec::new();
    let mut renderers = manifest.renderers.iter().collect::<Vec<_>>();
    renderers.sort_by_key(|(name, _)| *name);
    for (name, definition) in renderers {
        declarations.push((format!("renderer '{name}'"), definition.bin.clone()));
    }
    let mut helpers = manifest.web_helpers.iter().collect::<Vec<_>>();
    helpers.sort_by_key(|(name, _)| *name);
    for (name, declaration) in helpers {
        declarations.push((format!("web helper '{name}'"), declaration.bin.clone()));
    }

    let mut seen = BTreeSet::new();
    let mut binaries: Vec<(String, PathBuf)> = Vec::new();
    for (component, binary) in declarations {
        let path = root.join(&binary);
        let key = std::fs::canonicalize(&path).unwrap_or_else(|_| path.clone());
        if seen.insert(key) {
            binaries.push((component, path));
        }
    }
    binaries
}

/// Reads `PT_INTERP`, returning the loader a dynamically linked executable
/// asks for.
///
/// Only used to decide whether a file is a dynamically linked executable, and
/// to find the loader of this process. The value is never executed when it
/// comes from an archive.
fn elf_interpreter(path: &Path) -> Option<PathBuf> {
    let mut file = std::fs::File::open(path).ok()?;
    let length = file.metadata().ok()?.len();
    let mut header = [0u8; 64];
    file.read_exact(&mut header).ok()?;
    if &header[0..4] != b"\x7fELF" {
        return None;
    }
    // Only 64-bit little-endian is produced for the targets waywallen ships.
    if header[4] != 2 || header[5] != 1 {
        return None;
    }
    let header_offset = u64::from_le_bytes(header[0x20..0x28].try_into().ok()?);
    let header_size = u64::from(u16::from_le_bytes(header[0x36..0x38].try_into().ok()?));
    let header_count = u64::from(u16::from_le_bytes(header[0x38..0x3a].try_into().ok()?));
    if header_size < PROGRAM_HEADER_SIZE as u64 || header_count == 0 {
        return None;
    }
    // Both counts are attacker-controlled 16-bit values; refuse anything that
    // cannot fit in a sane table or in the file itself.
    let table = header_size.checked_mul(header_count)?;
    if table > MAX_PROGRAM_HEADER_BYTES || header_offset.saturating_add(table) > length {
        return None;
    }
    let mut headers = vec![0u8; usize::try_from(table).ok()?];
    file.seek(SeekFrom::Start(header_offset)).ok()?;
    file.read_exact(&mut headers).ok()?;
    for entry in headers.chunks_exact(usize::try_from(header_size).ok()?) {
        let kind = u32::from_le_bytes(entry[0..4].try_into().ok()?);
        if kind != PT_INTERP {
            continue;
        }
        let offset = u64::from_le_bytes(entry[8..16].try_into().ok()?);
        let size = u64::from_le_bytes(entry[32..40].try_into().ok()?).min(MAX_INTERP_BYTES);
        if offset.saturating_add(size) > length {
            return None;
        }
        let mut data = vec![0u8; usize::try_from(size).ok()?];
        file.seek(SeekFrom::Start(offset)).ok()?;
        file.read_exact(&mut data).ok()?;
        let text = data.split(|byte| *byte == 0).next()?;
        return Some(PathBuf::from(std::str::from_utf8(text).ok()?));
    }
    None
}

/// Asks the loader itself which dependencies do not resolve.
///
/// `LD_TRACE_LOADED_OBJECTS` makes the loader report every object instead of
/// starting the program, so the plugin's own code never runs.
fn trace(loader: &Path, binary: &Path, search_path: Option<&std::ffi::OsStr>) -> Trace {
    let mut command = Command::new(loader);
    command
        .arg(binary)
        .env("LD_TRACE_LOADED_OBJECTS", "1")
        .env("LC_ALL", "C")
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    // The renderer is started with the same search path, so this is what it
    // will see rather than a guess.
    if let Some(search) = search_path {
        command.env("LD_LIBRARY_PATH", search);
    }
    let Ok(mut child) = command.spawn() else {
        log::warn!("dependency check: cannot start the loader; skipping");
        return Trace::default();
    };
    // A hostile or broken binary must not hold up the install, which runs
    // behind a lock shared by every plugin mutation.
    let deadline = Instant::now() + TRACE_TIMEOUT;
    loop {
        match child.try_wait() {
            Ok(Some(_)) => break,
            Ok(None) if Instant::now() < deadline => std::thread::sleep(TRACE_POLL),
            _ => {
                let _ = child.kill();
                let _ = child.wait();
                log::warn!("dependency check: loader did not finish; skipping");
                return Trace::default();
            }
        }
    }
    let mut stdout = String::new();
    let mut stderr = String::new();
    if let Some(mut pipe) = child.stdout.take() {
        let _ = pipe.read_to_string(&mut stdout);
    }
    if let Some(mut pipe) = child.stderr.take() {
        let _ = pipe.read_to_string(&mut stderr);
    }
    parse_trace(&stdout, &stderr)
}

/// What the loader reported about one binary.
#[derive(Debug, Default, PartialEq, Eq)]
struct Trace {
    missing: Vec<String>,
    detail: Option<String>,
}

/// Returns a small dynamic executable with one dependency name rewritten to
/// something nothing provides, for tests that need a binary which cannot
/// start. The names must be the same length so the ELF layout stays valid.
#[cfg(test)]
pub(crate) fn broken_dependency_binary(from: &str, to: &str) -> Option<Vec<u8>> {
    assert_eq!(from.len(), to.len());
    let source = ["/bin/true", "/usr/bin/true"]
        .iter()
        .map(Path::new)
        .find(|path| path.is_file())
        .map(Path::to_path_buf)
        .or_else(|| std::env::current_exe().ok())?;
    let mut bytes = std::fs::read(source).ok()?;
    let needle = from.as_bytes();
    let mut patched = false;
    let mut index = 0;
    while let Some(found) = bytes[index..]
        .windows(needle.len())
        .position(|window| window == needle)
    {
        let start = index + found;
        bytes[start..start + needle.len()].copy_from_slice(to.as_bytes());
        index = start + needle.len();
        patched = true;
    }
    patched.then_some(bytes)
}

/// Extracts library names and loader complaints from trace output.
fn parse_trace(stdout: &str, stderr: &str) -> Trace {
    let mut missing = BTreeSet::new();
    for line in stdout.lines() {
        if let Some((name, resolution)) = line.trim().split_once(" => ") {
            if resolution.trim() == "not found" {
                missing.insert(name.trim().to_string());
            }
        }
    }
    let mut detail = None;
    for line in stderr.lines() {
        // A library that resolves by name but exports a different ABI version
        // fails exactly the same way at run time, so it counts as missing.
        if let Some((prefix, rest)) = line.rsplit_once(": version `") {
            if rest.contains("not found") {
                let library = prefix.rsplit(": ").next().unwrap_or(prefix);
                let name = Path::new(library)
                    .file_name()
                    .and_then(OsStr::to_str)
                    .unwrap_or(library);
                missing.insert(name.to_string());
                continue;
            }
        }
        // Anything else the loader refuses is reported verbatim: an
        // incompatible executable or a broken dependency graph is just as
        // fatal as a missing library.
        if let Some((_, reason)) = line.rsplit_once("error while loading shared libraries: ") {
            let reason = reason.trim();
            if !reason.is_empty() {
                detail = Some(reason.chars().take(MAX_REPORTED_DETAIL).collect());
            }
        }
    }
    Trace {
        missing: missing.into_iter().collect(),
        detail,
    }
}
#[cfg(test)]
mod tests {
    use std::os::unix::fs::PermissionsExt;

    use super::*;
    use crate::plugin::renderer_registry::PluginManifest;

    fn manifest(text: &str) -> PluginManifest {
        toml::from_str(text).expect("manifest parses")
    }

    fn scene_manifest(id: &str) -> PluginManifest {
        manifest(&format!(
            r#"[plugin]
id = "{id}"
name = "Test"
version = "1.0.0"

[renderers.scene]
bin = "bin/renderer"
types = ["scene"]
"#
        ))
    }

    /// Rewrites the program interpreter in a copy of a dynamic executable.
    /// The replacement must be no longer than the original path.
    fn with_interpreter(bytes: &[u8], replacement: &str) -> Vec<u8> {
        let mut bytes = bytes.to_vec();
        let needle = b"/lib64/ld-linux-x86-64.so.2";
        let start = bytes
            .windows(needle.len())
            .position(|window| window == needle)
            .expect("program interpreter string");
        let replacement = replacement.as_bytes();
        assert!(replacement.len() < needle.len());
        bytes[start..start + needle.len()].fill(0);
        bytes[start..start + replacement.len()].copy_from_slice(replacement);
        bytes
    }

    #[test]
    fn interpreter_is_read_from_a_dynamic_executable() {
        let exe = std::env::current_exe().expect("test binary path");
        let interpreter = elf_interpreter(&exe).expect("test binary is a dynamic executable");
        assert!(interpreter.is_file(), "{}", interpreter.display());
    }

    #[test]
    fn plain_files_are_not_treated_as_executables() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("script.sh");
        std::fs::write(&path, "#!/bin/sh\necho hi\n").unwrap();
        assert!(elf_interpreter(&path).is_none());
    }

    #[test]
    fn missing_files_are_skipped_rather_than_reported() {
        let directory = tempfile::tempdir().unwrap();
        assert!(elf_interpreter(&directory.path().join("absent")).is_none());
    }

    #[test]
    fn an_absurd_program_header_table_is_rejected() {
        // e_phentsize and e_phnum are 16-bit fields; without a bound the two
        // multiply to roughly 4 GiB of allocation.
        let mut hostile = std::fs::read("/bin/true").expect("a system binary");
        hostile[0x36..0x38].copy_from_slice(&u16::MAX.to_le_bytes());
        hostile[0x38..0x3a].copy_from_slice(&u16::MAX.to_le_bytes());
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("hostile");
        std::fs::write(&path, &hostile).unwrap();
        assert!(elf_interpreter(&path).is_none());
    }

    #[test]
    fn a_declared_interpreter_is_never_executed() {
        // A plugin controls its own PT_INTERP. If the check ran that path,
        // installing a package would execute the package author's program.
        let marker = tempfile::tempdir().unwrap();
        let touched = marker.path().join("executed");
        let script = marker.path().join("payload");
        std::fs::write(&script, format!("#!/bin/sh\ntouch {}\n", touched.display())).unwrap();
        std::fs::set_permissions(&script, PermissionsExt::from_mode(0o755)).unwrap();
        let bytes = std::fs::read("/bin/true").expect("a system binary");
        let hostile = with_interpreter(&bytes, script.to_str().unwrap());

        let directory = tempfile::tempdir().unwrap();
        std::fs::create_dir_all(directory.path().join("bin")).unwrap();
        std::fs::write(directory.path().join("bin/renderer"), hostile).unwrap();
        let report = check(directory.path(), &scene_manifest("org.example.hostile"));

        assert!(!touched.exists(), "the declared interpreter ran");
        assert_eq!(report.healthy, 1, "{report:?}");
    }

    #[test]
    fn trace_reports_every_unresolved_library() {
        let stdout = concat!(
            "\tlinux-vdso.so.1 (0x00007ffd)\n",
            "\tlibc.so.6 => /lib64/libc.so.6 (0x00007f00)\n",
            "\tlibavcodec.so.61 => not found\n",
            "\tlibavutil.so.59 => not found\n",
        );
        let trace = parse_trace(stdout, "");
        assert_eq!(trace.missing, vec!["libavcodec.so.61", "libavutil.so.59"]);
        assert_eq!(trace.detail, None);
    }

    #[test]
    fn trace_reports_a_wrong_abi_version_as_missing() {
        let stderr = format!(
            "/staging/bin/owe-scene: /usr/lib64/libavcodec.so.61: version {}LIBAVCODEC_61' not found (required by /staging/bin/owe-scene)\n",
            '\u{60}'
        );
        let trace = parse_trace("", &stderr);
        assert_eq!(trace.missing, vec!["libavcodec.so.61"]);
        assert_eq!(trace.detail, None);
    }

    #[test]
    fn trace_reports_other_loader_failures_verbatim() {
        let stderr = concat!(
            "/staging/bin/renderer: error while loading shared libraries: ",
            "/staging/bin/renderer: DT_RELR without GLIBC_ABI_DT_RELR dependency\n",
        );
        let trace = parse_trace("", stderr);
        assert!(trace.missing.is_empty(), "{trace:?}");
        assert_eq!(
            trace.detail.as_deref(),
            Some("/staging/bin/renderer: DT_RELR without GLIBC_ABI_DT_RELR dependency")
        );
    }

    #[test]
    fn a_resolved_binary_reports_nothing() {
        let stdout = "\tlibc.so.6 => /lib64/libc.so.6 (0x00007f00)\n";
        assert_eq!(parse_trace(stdout, ""), Trace::default());
    }

    #[test]
    fn unresolved_binaries_are_detected_end_to_end() {
        let bytes = broken_dependency_binary("libc.so.6", "libc.so.9")
            .expect("a dynamic system binary to rewrite");
        let directory = tempfile::tempdir().unwrap();
        std::fs::create_dir_all(directory.path().join("bin")).unwrap();
        std::fs::write(directory.path().join("bin/renderer"), bytes).unwrap();
        let report = check(directory.path(), &scene_manifest("org.example.deps"));
        assert_eq!(report.healthy, 0);
        assert_eq!(report.failures.len(), 1, "{report:?}");
        assert_eq!(report.failures[0].component, "renderer 'scene'");
        // Nothing works and the plugin has no Lua entry, so the package is
        // refused instead of installed unusable.
        assert!(report.is_fatal(false));
        let text = describe(&report.failures);
        assert!(text.contains("cannot start"), "{text}");
    }

    #[test]
    fn a_binary_shared_by_two_components_is_reported_once() {
        let bytes = broken_dependency_binary("libc.so.6", "libc.so.9")
            .expect("a dynamic system binary to rewrite");
        let directory = tempfile::tempdir().unwrap();
        std::fs::create_dir_all(directory.path().join("bin")).unwrap();
        std::fs::write(directory.path().join("bin/renderer"), bytes).unwrap();
        let manifest = manifest(
            r#"[plugin]
id = "org.example.shared"
name = "Shared"
version = "1.0.0"

[renderers.scene]
bin = "bin/renderer"
types = ["scene"]

[web_helpers.chromium]
bin = "bin/renderer"
protocol_version = 1
label = { msgid = "Chromium" }
"#,
        );
        let report = check(directory.path(), &manifest);
        assert_eq!(report.failures.len(), 1, "{report:?}");
    }

    #[test]
    fn non_elf_binaries_are_ignored() {
        let directory = tempfile::tempdir().unwrap();
        std::fs::create_dir_all(directory.path().join("bin")).unwrap();
        let script = directory.path().join("bin/renderer");
        std::fs::write(&script, "#!/bin/sh\n").unwrap();
        std::fs::set_permissions(&script, PermissionsExt::from_mode(0o755)).unwrap();
        let report = check(directory.path(), &scene_manifest("org.example.script"));
        assert!(report.failures.is_empty(), "{report:?}");
    }

    #[test]
    fn a_plugin_with_a_working_side_is_never_fatal() {
        let failures = vec![UnresolvedBinary {
            component: "renderer 'scene'".into(),
            missing: vec!["libavcodec.so.61".into()],
            detail: None,
        }];
        // One renderer still resolves.
        let partial = Report {
            failures: failures.clone(),
            healthy: 1,
        };
        assert!(!partial.is_fatal(false));
        // Nothing resolves, but the Lua entry still serves wallpapers.
        let no_renderers = Report {
            failures,
            healthy: 0,
        };
        assert!(!no_renderers.is_fatal(true));
        assert!(no_renderers.is_fatal(false));
    }

    #[test]
    fn describing_failures_names_the_component_and_libraries() {
        let failures = vec![UnresolvedBinary {
            component: "renderer 'scene'".into(),
            missing: vec!["libavcodec.so.61".into(), "libavutil.so.59".into()],
            detail: None,
        }];
        let text = describe(&failures);
        assert!(text.contains("renderer 'scene'"), "{text}");
        assert!(text.contains("libavcodec.so.61"), "{text}");
        assert!(text.contains("libavutil.so.59"), "{text}");
    }

    #[test]
    fn components_sharing_a_reason_are_grouped() {
        let failures = vec![
            UnresolvedBinary {
                component: "renderer 'a'".into(),
                missing: vec!["libavcodec.so.61".into()],
                detail: None,
            },
            UnresolvedBinary {
                component: "web helper 'b'".into(),
                missing: vec!["libavcodec.so.61".into()],
                detail: None,
            },
        ];
        assert_eq!(
            describe(&failures),
            "renderer 'a', web helper 'b' cannot start: missing libavcodec.so.61"
        );
    }

    #[test]
    fn long_lists_are_truncated() {
        let failures = vec![UnresolvedBinary {
            component: "renderer 'scene'".into(),
            missing: (0..12).map(|index| format!("lib{index}.so.1")).collect(),
            detail: None,
        }];
        let text = describe(&failures);
        assert!(text.contains("and 4 more"), "{text}");
    }
}
