use serde::{de::DeserializeOwned, Deserialize};
use std::borrow::Cow;
use std::cmp::Ordering;
use std::collections::{HashMap, HashSet};
use std::sync::Arc;
use std::time::Duration;

use tokio::sync::RwLock;

use crate::plugin::renderer_registry::PluginPackageMeta;
use crate::plugin::source;
use crate::tasks;
use crate::wallframe::renderer_manager;

const REQUEST_TIMEOUT: Duration = Duration::from_secs(30);
const MAX_METADATA_BYTES: usize = 1024 * 1024;

#[derive(Debug, Clone, Deserialize, PartialEq, Eq)]
pub struct PluginUpdatePackage {
    pub zip_url: String,
    pub sha256: String,
}

#[derive(Debug, Clone, Deserialize, PartialEq, Eq)]
pub struct PluginUpdateManifest {
    pub version: String,
    pub entry_version: u32,
    pub spawn_version: u32,
    #[serde(default)]
    pub types: Option<Vec<String>>,
    #[serde(default)]
    pub x86_64: Option<PluginUpdatePackage>,
    #[serde(default)]
    pub aarch64: Option<PluginUpdatePackage>,
}

impl PluginUpdateManifest {
    pub fn from_json_str(text: &str) -> Result<Self, serde_json::Error> {
        serde_json::from_str(text)
    }

    pub fn package_for_current_arch(&self) -> Option<PluginUpdatePackage> {
        self.package_for_arch(std::env::consts::ARCH)
    }

    pub fn package_for_arch(&self, arch: &str) -> Option<PluginUpdatePackage> {
        match arch {
            "x86_64" => self.x86_64.clone(),
            "aarch64" => self.aarch64.clone(),
            _ => None,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PluginUpdateState {
    Unknown,
    NoUrl,
    Checking,
    UpToDate,
    Available,
    Failed,
    Unsupported,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PluginUpdateInfo {
    pub plugin_id: String,
    pub state: PluginUpdateState,
    pub latest_version: String,
    pub zip_url: String,
    pub sha256: String,
    pub error: String,
    pub checked_at_ms: i64,
}

pub type PluginUpdateStore = Arc<RwLock<HashMap<String, PluginUpdateInfo>>>;

pub fn new_store() -> PluginUpdateStore {
    Arc::new(RwLock::new(HashMap::new()))
}

fn update_url(pkg: &PluginPackageMeta) -> Option<&str> {
    if pkg.system {
        return None;
    }
    pkg.update.as_deref().filter(|url| !url.is_empty())
}

pub fn default_info(pkg: &PluginPackageMeta) -> PluginUpdateInfo {
    PluginUpdateInfo {
        plugin_id: pkg.id.clone(),
        state: if update_url(pkg).is_some() {
            PluginUpdateState::Unknown
        } else {
            PluginUpdateState::NoUrl
        },
        latest_version: String::new(),
        zip_url: String::new(),
        sha256: String::new(),
        error: String::new(),
        checked_at_ms: 0,
    }
}

pub fn became_available(previous: Option<&PluginUpdateInfo>, current: &PluginUpdateInfo) -> bool {
    if current.state != PluginUpdateState::Available {
        return false;
    }
    !matches!(
        previous,
        Some(prev)
            if prev.state == PluginUpdateState::Available
                && prev.latest_version == current.latest_version
                && prev.zip_url == current.zip_url
                && prev.sha256 == current.sha256
    )
}

pub async fn snapshot_for_package(
    store: &PluginUpdateStore,
    pkg: &PluginPackageMeta,
) -> PluginUpdateInfo {
    // A system plugin can become active after removing a user copy with the same ID.
    if pkg.system {
        return default_info(pkg);
    }
    store
        .read()
        .await
        .get(&pkg.id)
        .cloned()
        .unwrap_or_else(|| default_info(pkg))
}

pub async fn check_packages(
    store: &PluginUpdateStore,
    packages: Vec<PluginPackageMeta>,
    retain_missing: bool,
) -> Vec<PluginUpdateInfo> {
    check_packages_with_progress(store, packages, retain_missing, |_| {}).await
}

pub async fn check_packages_with_progress<F>(
    store: &PluginUpdateStore,
    packages: Vec<PluginPackageMeta>,
    retain_missing: bool,
    mut on_progress: F,
) -> Vec<PluginUpdateInfo>
where
    F: FnMut(f32) + Send,
{
    {
        let mut w = store.write().await;
        if retain_missing {
            let ids: HashSet<_> = packages.iter().map(|p| p.id.clone()).collect();
            w.retain(|id, _| ids.contains(id));
        }
        for pkg in &packages {
            let info = if update_url(pkg).is_some() {
                checking_info(pkg)
            } else {
                no_url_info(pkg)
            };
            w.insert(pkg.id.clone(), info);
        }
    }
    on_progress(0.0);

    if packages.is_empty() {
        on_progress(1.0);
        return Vec::new();
    }

    let total = packages.len() as f32;
    let client = reqwest::Client::new();
    let mut out = Vec::with_capacity(packages.len());
    for (idx, pkg) in packages.into_iter().enumerate() {
        let info = check_one(&client, &pkg).await;
        store.write().await.insert(pkg.id.clone(), info.clone());
        out.push(info);
        on_progress((idx + 1) as f32 / total);
    }
    out
}

fn checking_info(pkg: &PluginPackageMeta) -> PluginUpdateInfo {
    PluginUpdateInfo {
        plugin_id: pkg.id.clone(),
        state: PluginUpdateState::Checking,
        latest_version: String::new(),
        zip_url: String::new(),
        sha256: String::new(),
        error: String::new(),
        checked_at_ms: 0,
    }
}

fn no_url_info(pkg: &PluginPackageMeta) -> PluginUpdateInfo {
    PluginUpdateInfo {
        plugin_id: pkg.id.clone(),
        state: PluginUpdateState::NoUrl,
        latest_version: String::new(),
        zip_url: String::new(),
        sha256: String::new(),
        error: String::new(),
        checked_at_ms: tasks::now_ms(),
    }
}

async fn check_one(client: &reqwest::Client, pkg: &PluginPackageMeta) -> PluginUpdateInfo {
    let checked_at_ms = tasks::now_ms();
    let Some(url) = update_url(pkg) else {
        return no_url_info(pkg);
    };

    match fetch_manifest(client, url).await {
        Ok(manifest) => info_from_manifest(pkg, manifest, checked_at_ms),
        Err(e) => PluginUpdateInfo {
            plugin_id: pkg.id.clone(),
            state: PluginUpdateState::Failed,
            latest_version: String::new(),
            zip_url: String::new(),
            sha256: String::new(),
            error: e,
            checked_at_ms,
        },
    }
}

pub(crate) async fn fetch_manifest(
    client: &reqwest::Client,
    url: &str,
) -> Result<PluginUpdateManifest, String> {
    fetch_manifest_optional(client, url, false)
        .await?
        .ok_or_else(|| "plugin update manifest is missing".to_string())
}

pub(crate) async fn fetch_manifest_optional(
    client: &reqwest::Client,
    url: &str,
    allow_missing: bool,
) -> Result<Option<PluginUpdateManifest>, String> {
    let url = normalize_update_manifest_url(url);
    fetch_json(
        client,
        url.as_ref(),
        "plugin update manifest",
        allow_missing,
    )
    .await
}

pub(crate) async fn fetch_json<T: DeserializeOwned>(
    client: &reqwest::Client,
    url: &str,
    label: &str,
    allow_missing: bool,
) -> Result<Option<T>, String> {
    let mut response = client
        .get(url)
        .timeout(REQUEST_TIMEOUT)
        .send()
        .await
        .map_err(|error| format!("request {label}: {error}"))?;
    let status = response.status();
    if allow_missing && status == reqwest::StatusCode::NOT_FOUND {
        return Ok(None);
    }
    if !status.is_success() {
        return Err(format!("request {label}: HTTP {status}"));
    }

    let oversized = || format!("{label} exceeds {MAX_METADATA_BYTES} bytes");
    if response
        .content_length()
        .is_some_and(|len| len > MAX_METADATA_BYTES as u64)
    {
        return Err(oversized());
    }
    let mut body = Vec::new();
    while let Some(chunk) = response
        .chunk()
        .await
        .map_err(|error| format!("read {label}: {error}"))?
    {
        if chunk.len() > MAX_METADATA_BYTES - body.len() {
            return Err(oversized());
        }
        body.extend_from_slice(&chunk);
    }
    serde_json::from_slice(&body)
        .map(Some)
        .map_err(|error| format!("parse {label}: {error}"))
}

fn normalize_update_manifest_url(url: &str) -> Cow<'_, str> {
    let Ok(mut parsed) = reqwest::Url::parse(url) else {
        return Cow::Borrowed(url);
    };
    if parsed.host_str() != Some("github.com") {
        return Cow::Borrowed(url);
    }

    let Some(segments) = parsed.path_segments() else {
        return Cow::Borrowed(url);
    };
    let segments = segments.collect::<Vec<_>>();
    if segments.len() < 5
        || segments[0].is_empty()
        || segments[1].is_empty()
        || segments[2] != "blob"
        || segments[3].is_empty()
    {
        return Cow::Borrowed(url);
    }

    let mut raw_segments = Vec::with_capacity(segments.len() + 2);
    raw_segments.extend_from_slice(&segments[..2]);
    raw_segments.extend_from_slice(&["raw", "refs", "heads", segments[3]]);
    raw_segments.extend_from_slice(&segments[4..]);
    parsed.set_path(&format!("/{}", raw_segments.join("/")));
    Cow::Owned(parsed.into())
}

fn info_from_manifest(
    pkg: &PluginPackageMeta,
    manifest: PluginUpdateManifest,
    checked_at_ms: i64,
) -> PluginUpdateInfo {
    if !version_cmp(&manifest.version, &pkg.version).is_gt() {
        return PluginUpdateInfo {
            plugin_id: pkg.id.clone(),
            state: PluginUpdateState::UpToDate,
            latest_version: manifest.version,
            zip_url: String::new(),
            sha256: String::new(),
            error: String::new(),
            checked_at_ms,
        };
    }

    let Some(package) = manifest.package_for_current_arch() else {
        return unsupported_info(
            pkg,
            manifest.version,
            format!("no package for {}", std::env::consts::ARCH),
            checked_at_ms,
        );
    };
    // 0 means the package carries no Lua entry (a renderer-only package), so
    // there is no entry ABI to agree on.
    if manifest.entry_version != 0 && !source::supports_entry_version(manifest.entry_version) {
        return unsupported_info(
            pkg,
            manifest.version,
            format!(
                "entry_version {} is unsupported; supported versions are {:?}",
                manifest.entry_version,
                source::SUPPORTED_ENTRY_VERSIONS
            ),
            checked_at_ms,
        );
    }
    if manifest.spawn_version != renderer_manager::SPAWN_VERSION {
        return unsupported_info(
            pkg,
            manifest.version,
            format!(
                "spawn_version {} is unsupported; expected {}",
                manifest.spawn_version,
                renderer_manager::SPAWN_VERSION
            ),
            checked_at_ms,
        );
    }

    PluginUpdateInfo {
        plugin_id: pkg.id.clone(),
        state: PluginUpdateState::Available,
        latest_version: manifest.version,
        zip_url: package.zip_url,
        sha256: package.sha256,
        error: String::new(),
        checked_at_ms,
    }
}

fn unsupported_info(
    pkg: &PluginPackageMeta,
    latest_version: String,
    error: String,
    checked_at_ms: i64,
) -> PluginUpdateInfo {
    PluginUpdateInfo {
        plugin_id: pkg.id.clone(),
        state: PluginUpdateState::Unsupported,
        latest_version,
        zip_url: String::new(),
        sha256: String::new(),
        error,
        checked_at_ms,
    }
}

fn version_cmp(a: &str, b: &str) -> Ordering {
    match (parse_version(a), parse_version(b)) {
        (Some(a), Some(b)) => a.cmp(&b),
        _ => a.cmp(b),
    }
}

fn parse_version(v: &str) -> Option<semver::Version> {
    semver::Version::parse(v.trim().trim_start_matches(['v', 'V'])).ok()
}

#[cfg(test)]
mod no_entry_tests {
    use super::*;

    fn manifest(entry_version: u32) -> PluginUpdateManifest {
        PluginUpdateManifest {
            version: "9.9.9".to_string(),
            entry_version,
            spawn_version: crate::wallframe::renderer_manager::SPAWN_VERSION,
            types: None,
            x86_64: Some(PluginUpdatePackage {
                zip_url: "https://example.invalid/p.zip".to_string(),
                sha256: "0".repeat(64),
            }),
            aarch64: None,
        }
    }

    fn package(id: &str) -> PluginPackageMeta {
        PluginPackageMeta {
            id: id.to_string(),
            name: crate::plugin::i18n::LocalizedText::default(),
            version: "0.0.1".to_string(),
            update: None,
            has_entry: false,
            system: false,
            incompat: None,
        }
    }

    #[test]
    fn a_renderer_only_manifest_needs_no_entry_abi() {
        let info = info_from_manifest(&package("org.example.renderer"), manifest(0), 0);
        assert_eq!(info.state, PluginUpdateState::Available);
    }

    #[test]
    fn an_unsupported_entry_abi_is_still_refused() {
        let info = info_from_manifest(&package("org.example.renderer"), manifest(99), 0);
        assert_eq!(info.state, PluginUpdateState::Unsupported);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_arch_packages_and_versions() {
        let src = r#"
            {
                "version": "0.2.0",
                "entry_version": 4,
                "spawn_version": 6,
                "x86_64": {
                    "zip_url": "https://example.org/owe/x86_64.zip",
                    "sha256": "x86_64-sha256"
                },
                "aarch64": {
                    "zip_url": "https://example.org/owe/aarch64.zip",
                    "sha256": "aarch64-sha256"
                }
            }
        "#;
        let m = PluginUpdateManifest::from_json_str(src).expect("parses");
        assert_eq!(m.entry_version, 4);
        assert_eq!(m.spawn_version, 6);
        let x86_64 = m.package_for_arch("x86_64").expect("x86_64 package");
        assert_eq!(x86_64.zip_url, "https://example.org/owe/x86_64.zip");
        assert_eq!(x86_64.sha256, "x86_64-sha256");
        let aarch64 = m.package_for_arch("aarch64").expect("aarch64 package");
        assert_eq!(aarch64.zip_url, "https://example.org/owe/aarch64.zip");
        assert_eq!(aarch64.sha256, "aarch64-sha256");
    }

    #[test]
    fn rejects_version_lists() {
        let src = r#"
            {
                "version": "0.2.0",
                "entry_version": [4],
                "spawn_version": [6],
                "x86_64": {
                    "zip_url": "https://example.org/owe/x86_64.zip",
                    "sha256": "x86_64-sha256"
                }
            }
        "#;
        assert!(PluginUpdateManifest::from_json_str(src).is_err());
    }

    #[test]
    fn compares_semver_with_v_prefix() {
        assert!(version_cmp("v1.2.0", "1.1.9").is_gt());
        assert!(version_cmp("1.0.0", "1.0.0").is_eq());
    }

    #[test]
    fn normalizes_github_blob_update_urls() {
        assert_eq!(
            normalize_update_manifest_url(
                "https://github.com/example/plugin/blob/main/update.json"
            ),
            "https://github.com/example/plugin/raw/refs/heads/main/update.json"
        );
        assert_eq!(
            normalize_update_manifest_url(
                "https://github.com/example/plugin/blob/release/meta/update.json"
            ),
            "https://github.com/example/plugin/raw/refs/heads/release/meta/update.json"
        );
    }

    #[test]
    fn leaves_non_github_blob_update_urls_unchanged() {
        let url = "https://example.invalid/plugin/blob/main/update.json";
        assert_eq!(normalize_update_manifest_url(url), url);
        let url = "https://github.com/example/plugin/raw/refs/heads/main/update.json";
        assert_eq!(normalize_update_manifest_url(url), url);
    }

    #[test]
    fn marks_missing_arch_package_unsupported() {
        let pkg = PluginPackageMeta {
            id: "org.test".into(),
            name: "Test".into(),
            version: "1.0.0".into(),
            update: Some("https://example.invalid/update.json".into()),
            has_entry: false,
            system: true,
            incompat: None,
        };
        let manifest = PluginUpdateManifest {
            version: "2.0.0".into(),
            entry_version: source::ENTRY_VERSION,
            spawn_version: renderer_manager::SPAWN_VERSION,
            types: None,
            x86_64: None,
            aarch64: None,
        };
        let info = info_from_manifest(&pkg, manifest, 7);
        assert_eq!(info.state, PluginUpdateState::Unsupported);
        assert_eq!(info.checked_at_ms, 7);
    }

    #[test]
    fn accepts_update_manifests_for_entry_v3_and_v4() {
        let pkg = PluginPackageMeta {
            id: "org.test".into(),
            name: "Test".into(),
            version: "1.0.0".into(),
            update: Some("https://example.invalid/update.json".into()),
            has_entry: true,
            system: true,
            incompat: None,
        };
        let package = PluginUpdatePackage {
            zip_url: "https://example.invalid/plugin.zip".into(),
            sha256: "00".repeat(32),
        };
        for entry_version in [source::ENTRY_VERSION_V3, source::ENTRY_VERSION_V4] {
            let manifest = PluginUpdateManifest {
                version: "2.0.0".into(),
                entry_version,
                spawn_version: renderer_manager::SPAWN_VERSION,
                types: None,
                x86_64: Some(package.clone()),
                aarch64: Some(package.clone()),
            };
            assert_eq!(
                info_from_manifest(&pkg, manifest, 7).state,
                PluginUpdateState::Available
            );
        }

        let manifest = PluginUpdateManifest {
            version: "2.0.0".into(),
            entry_version: source::ENTRY_VERSION_V3 - 1,
            spawn_version: renderer_manager::SPAWN_VERSION,
            types: None,
            x86_64: Some(package.clone()),
            aarch64: Some(package),
        };
        assert_eq!(
            info_from_manifest(&pkg, manifest, 7).state,
            PluginUpdateState::Unsupported
        );
    }

    #[test]
    fn treats_old_manifest_without_arch_package_as_up_to_date() {
        let pkg = PluginPackageMeta {
            id: "org.test".into(),
            name: "Test".into(),
            version: "2.0.0".into(),
            update: Some("https://example.invalid/update.json".into()),
            has_entry: false,
            system: true,
            incompat: None,
        };
        let manifest = PluginUpdateManifest {
            version: "1.0.0".into(),
            entry_version: source::ENTRY_VERSION,
            spawn_version: renderer_manager::SPAWN_VERSION,
            types: None,
            x86_64: None,
            aarch64: None,
        };
        let info = info_from_manifest(&pkg, manifest, 7);
        assert_eq!(info.state, PluginUpdateState::UpToDate);
        assert_eq!(info.latest_version, "1.0.0");
    }

    #[tokio::test]
    async fn preserves_existing_store_entries_for_partial_checks() {
        let store = new_store();
        let a = PluginPackageMeta {
            id: "org.a".into(),
            name: "A".into(),
            version: "1.0.0".into(),
            update: None,
            has_entry: false,
            system: true,
            incompat: None,
        };
        let b = PluginPackageMeta {
            id: "org.b".into(),
            name: "B".into(),
            version: "1.0.0".into(),
            update: None,
            has_entry: false,
            system: true,
            incompat: None,
        };

        check_packages(&store, vec![a.clone(), b.clone()], true).await;
        check_packages(&store, vec![a.clone()], false).await;
        assert!(store.read().await.contains_key("org.b"));

        check_packages(&store, vec![a], true).await;
        assert!(!store.read().await.contains_key("org.b"));
    }

    #[tokio::test]
    async fn system_plugin_updates_are_disabled() {
        let store = new_store();
        let pkg = PluginPackageMeta {
            id: "org.test".into(),
            name: "Test".into(),
            version: "1.0.0".into(),
            update: Some("https://example.invalid/update.json".into()),
            has_entry: true,
            system: true,
            incompat: None,
        };

        assert_eq!(default_info(&pkg).state, PluginUpdateState::NoUrl);
        let checked = check_packages(&store, vec![pkg.clone()], true).await;
        assert_eq!(checked.len(), 1);
        assert_eq!(checked[0].state, PluginUpdateState::NoUrl);

        store.write().await.insert(
            pkg.id.clone(),
            PluginUpdateInfo {
                plugin_id: pkg.id.clone(),
                state: PluginUpdateState::Available,
                latest_version: "2.0.0".into(),
                zip_url: "https://example.invalid/plugin.zip".into(),
                sha256: "abc".into(),
                error: String::new(),
                checked_at_ms: 1,
            },
        );
        assert_eq!(
            snapshot_for_package(&store, &pkg).await.state,
            PluginUpdateState::NoUrl
        );

        let user_pkg = PluginPackageMeta {
            system: false,
            ..pkg
        };
        assert_eq!(default_info(&user_pkg).state, PluginUpdateState::Unknown);
        assert_eq!(
            snapshot_for_package(&store, &user_pkg).await.state,
            PluginUpdateState::Available
        );
    }

    #[test]
    fn became_available_only_for_new_available_state() {
        let current = PluginUpdateInfo {
            plugin_id: "org.test".into(),
            state: PluginUpdateState::Available,
            latest_version: "2.0.0".into(),
            zip_url: "https://example.invalid/plugin.zip".into(),
            sha256: "abc".into(),
            error: String::new(),
            checked_at_ms: 1,
        };
        assert!(became_available(None, &current));

        let mut previous = current.clone();
        previous.checked_at_ms = 0;
        assert!(!became_available(Some(&previous), &current));

        previous.latest_version = "1.9.0".into();
        assert!(became_available(Some(&previous), &current));

        let mut failed = current.clone();
        failed.state = PluginUpdateState::Failed;
        assert!(!became_available(None, &failed));
    }
}
