//! Installable renderer plugins.
//!
//! Renderers are separate packages, so a wallpaper whose type nothing can
//! draw is a normal state rather than a broken installation. This catalog
//! names what can be installed and points at each package's update manifest,
//! which already carries the per-architecture URL and checksum.

use futures_util::{stream, StreamExt};
use serde::Deserialize;

use crate::plugin::update::{self, PluginUpdateInfo, PluginUpdateManifest, PluginUpdateState};

/// Where the catalog lives. Overridable for tests and for builds that point
/// at a staging copy.
const CATALOG_URL: &str =
    "https://raw.githubusercontent.com/waywallen/waywallen/main/plugins/catalog.json";

/// Hosts a package or manifest may come from. Everything the daemon installs
/// executes as the user, and each redirect must stay on these hosts.
const ALLOWED_HOSTS: &[&str] = &[
    "raw.githubusercontent.com",
    "github.com",
    "objects.githubusercontent.com",
    "release-assets.githubusercontent.com",
];

/// Redirects are followed only between the hosts above: a package url that
/// bounces to an arbitrary host is refused rather than fetched.
pub(crate) fn redirect_policy() -> reqwest::redirect::Policy {
    reqwest::redirect::Policy::custom(|attempt| {
        if attempt.previous().len() > 5 {
            return attempt.error("too many plugin catalog redirects");
        }
        let url = attempt.url();
        match url.host_str() {
            Some(host) if url.scheme() == "https" && ALLOWED_HOSTS.contains(&host) => {
                attempt.follow()
            }
            _ => attempt.error("plugin catalog redirect is outside the HTTPS allowlist"),
        }
    })
}

fn is_loopback(url: &reqwest::Url) -> bool {
    match url.host_str() {
        Some("localhost") => true,
        _ => match url.host() {
            Some(url::Host::Ipv4(address)) => address.is_loopback(),
            Some(url::Host::Ipv6(address)) => address.is_loopback(),
            _ => false,
        },
    }
}

pub(crate) fn checked_url(raw: &str) -> Result<reqwest::Url, String> {
    let allow_loopback = reqwest::Url::parse(&catalog_url()).is_ok_and(|url| is_loopback(&url));
    checked_url_with_loopback(raw, allow_loopback)
}

fn checked_url_with_loopback(raw: &str, allow_loopback: bool) -> Result<reqwest::Url, String> {
    let url = reqwest::Url::parse(raw).map_err(|error| format!("invalid url '{raw}': {error}"))?;
    // Local manifests and archives are only allowed with a local catalog
    // override. A production catalog cannot switch installation to loopback.
    if allow_loopback && is_loopback(&url) && matches!(url.scheme(), "http" | "https") {
        return Ok(url);
    }
    if url.scheme() != "https" {
        return Err(format!("refusing non-https url '{raw}'"));
    }
    match url.host_str() {
        Some(host) if ALLOWED_HOSTS.contains(&host) => Ok(url),
        Some(host) => Err(format!("refusing url from host '{host}'")),
        None => Err(format!("refusing url without a host '{raw}'")),
    }
}

#[derive(Debug, Clone, Deserialize, PartialEq, Eq)]
pub struct CatalogEntry {
    pub id: String,
    pub name: String,
    /// Wallpaper types this package can render.
    #[serde(default)]
    pub types: Vec<String>,
    /// Update manifest of the package, carrying url + sha256 per architecture.
    pub manifest_url: String,
    /// A planned package is hidden until its first manifest is published.
    #[serde(default)]
    optional: bool,
}

#[derive(Debug, Deserialize)]
struct CatalogFile {
    #[serde(default)]
    plugins: Vec<CatalogEntry>,
}

fn catalog_url() -> String {
    std::env::var("WAYWALLEN_PLUGIN_CATALOG_URL")
        .ok()
        .filter(|value| !value.is_empty())
        .unwrap_or_else(|| CATALOG_URL.to_string())
}

fn catalog_client() -> Result<reqwest::Client, String> {
    reqwest::Client::builder()
        .user_agent("Mozilla/5.0 (X11; Linux x86_64) waywallen")
        .redirect(redirect_policy())
        .build()
        .map_err(|error| format!("build catalog client: {error}"))
}

async fn fetch_entries(client: &reqwest::Client) -> Result<Vec<CatalogEntry>, String> {
    let url = checked_url(&catalog_url())?;
    let file: CatalogFile = update::fetch_json(client, url.as_str(), "plugin catalog", false)
        .await?
        .ok_or_else(|| "plugin catalog is missing".to_string())?;
    Ok(file.plugins)
}

async fn fetch_entry_manifest(
    client: &reqwest::Client,
    entry: &CatalogEntry,
) -> Result<Option<PluginUpdateManifest>, String> {
    let url = checked_url(&entry.manifest_url)?;
    update::fetch_manifest_optional(client, url.as_str(), entry.optional).await
}

/// A pre-split manifest has no type list and uses the catalog's capabilities.
/// Published split manifests narrow those capabilities to their own package.
fn apply_manifest_types(entry: &mut CatalogEntry, manifest: &PluginUpdateManifest) {
    if let Some(types) = &manifest.types {
        entry.types.retain(|kind| types.contains(kind));
    }
}

/// Return useful entries even if another publisher manifest is unavailable.
pub async fn fetch() -> Result<(Vec<CatalogEntry>, String), String> {
    let client = catalog_client()?;
    let entries = fetch_entries(&client).await?;
    let resolved = stream::iter(entries)
        .map(|mut entry| {
            let client = &client;
            async move {
                match fetch_entry_manifest(client, &entry).await {
                    Ok(Some(manifest)) => {
                        package_from_manifest(&entry.id, &manifest)?;
                        apply_manifest_types(&mut entry, &manifest);
                        Ok((!entry.types.is_empty()).then_some(entry))
                    }
                    Ok(None) => Ok(None),
                    Err(error) => Err(format!("{}: {error}", entry.name)),
                }
            }
        })
        .buffered(8)
        .collect::<Vec<_>>()
        .await;

    let mut entries = Vec::new();
    let mut errors = Vec::new();
    for result in resolved {
        match result {
            Ok(Some(entry)) => entries.push(entry),
            Ok(None) => {}
            Err(error) => errors.push(error),
        }
    }
    Ok((entries, errors.join("\n")))
}

/// Resolves the package for this architecture from the entry manifest and
/// applies the same compatibility gates the update path uses: a package built
/// against a protocol this daemon does not speak is refused before the
/// download instead of failing its handshake afterwards.
pub(crate) fn package_from_manifest(
    plugin_id: &str,
    manifest: &PluginUpdateManifest,
) -> Result<PluginUpdateInfo, String> {
    // 0 means the package carries no Lua entry; see info_from_manifest.
    if manifest.entry_version != 0
        && !crate::plugin::source::supports_entry_version(manifest.entry_version)
    {
        return Err(format!(
            "plugin '{plugin_id}' needs entry_version {}; this daemon supports {:?}",
            manifest.entry_version,
            crate::plugin::source::SUPPORTED_ENTRY_VERSIONS
        ));
    }
    if manifest.spawn_version != crate::wallframe::renderer_manager::SPAWN_VERSION {
        return Err(format!(
            "plugin '{plugin_id}' needs spawn_version {}; this daemon speaks {}",
            manifest.spawn_version,
            crate::wallframe::renderer_manager::SPAWN_VERSION
        ));
    }
    let package = manifest
        .package_for_current_arch()
        .ok_or_else(|| format!("plugin '{plugin_id}' has no package for this architecture"))?;
    checked_url(&package.zip_url)?;
    Ok(PluginUpdateInfo {
        plugin_id: plugin_id.to_string(),
        state: PluginUpdateState::Available,
        latest_version: manifest.version.clone(),
        zip_url: package.zip_url,
        sha256: package.sha256,
        error: String::new(),
        checked_at_ms: 0,
    })
}

/// Resolves the package for this architecture from the entry manifest.
pub async fn install_info(plugin_id: &str) -> Result<PluginUpdateInfo, String> {
    let client = catalog_client()?;
    let entry = fetch_entries(&client)
        .await?
        .into_iter()
        .find(|entry| entry.id == plugin_id)
        .ok_or_else(|| format!("plugin '{plugin_id}' is not in the catalog"))?;
    let manifest = fetch_entry_manifest(&client, &entry)
        .await?
        .ok_or_else(|| format!("plugin '{plugin_id}' has no published package yet"))?;
    // Same narrowing the list applies: a manifest that dropped this entry's
    // wallpaper types is not installable through the panel, so the command
    // line must not install it either.
    let mut narrowed = entry.clone();
    apply_manifest_types(&mut narrowed, &manifest);
    if narrowed.types.is_empty() {
        return Err(format!(
            "plugin '{plugin_id}' no longer offers the wallpaper types it is listed for"
        ));
    }
    package_from_manifest(plugin_id, &manifest)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_a_catalog() {
        let file: CatalogFile = serde_json::from_str(
            r#"{"plugins":[{"id":"a.b","name":"A","types":["scene","web"],"manifest_url":"https://example.invalid/u.json"}]}"#,
        )
        .expect("catalog parses");
        assert_eq!(file.plugins.len(), 1);
        assert_eq!(file.plugins[0].types, vec!["scene", "web"]);
    }

    fn manifest(
        entry_version: u32,
        spawn_version: u32,
    ) -> crate::plugin::update::PluginUpdateManifest {
        let package = update::PluginUpdatePackage {
            zip_url: "https://github.com/x/y/releases/download/v9/y.zip".to_string(),
            sha256: "a".repeat(64),
        };
        PluginUpdateManifest {
            version: "9.9.9".to_string(),
            entry_version,
            spawn_version,
            types: None,
            x86_64: Some(package.clone()),
            aarch64: Some(package),
        }
    }

    #[test]
    fn a_renderer_package_without_an_entry_is_accepted() {
        let info = package_from_manifest("org.example.r", &manifest(0, 10)).expect("accepted");
        assert_eq!(
            info.state,
            crate::plugin::update::PluginUpdateState::Available
        );
    }

    #[test]
    fn the_scene_package_stops_offering_web_after_the_split() {
        let catalog: CatalogFile = serde_json::from_str(include_str!("../../plugins/catalog.json"))
            .expect("built-in catalog parses");
        let [mut scene, mut web] = catalog.plugins.try_into().expect("two OWE packages");
        assert!(web.optional);
        assert_ne!(scene.id, web.id);

        apply_manifest_types(&mut scene, &manifest(5, 10));
        assert_eq!(scene.types, ["scene", "web"]);
        let mut scene_manifest = manifest(0, 10);
        scene_manifest.types = Some(vec!["scene".into(), "video".into()]);
        apply_manifest_types(&mut scene, &scene_manifest);
        assert_eq!(scene.types, ["scene"]);

        let mut web_manifest = manifest(0, 10);
        web_manifest.types = Some(vec!["web".into()]);
        apply_manifest_types(&mut web, &web_manifest);
        assert_eq!(web.types, ["web"]);
    }

    #[test]
    fn production_catalog_does_not_accept_loopback_assets() {
        assert!(checked_url_with_loopback("http://localhost/archive.zip", false).is_err());
        assert!(checked_url_with_loopback("https://127.0.0.1/archive.zip", false).is_err());
        assert!(checked_url_with_loopback("http://[::1]/archive.zip", true).is_ok());
    }

    #[test]
    fn an_incompatible_spawn_protocol_is_refused() {
        let error = package_from_manifest("org.example.r", &manifest(0, 99)).unwrap_err();
        assert!(error.contains("spawn_version"), "{error}");
    }

    #[test]
    fn a_package_for_another_architecture_is_refused() {
        let mut m = manifest(0, 10);
        m.x86_64 = None;
        m.aarch64 = None;
        let error = package_from_manifest("org.example.r", &m).unwrap_err();
        assert!(error.contains("architecture"), "{error}");
    }
    #[test]
    fn a_plain_http_url_is_refused() {
        assert!(checked_url("http://github.com/x.zip").is_err());
    }

    #[test]
    fn a_loopback_catalog_may_use_http() {
        assert!(checked_url_with_loopback("http://127.0.0.1:8080/catalog.json", true).is_ok());
        assert!(checked_url_with_loopback("http://localhost/x.json", true).is_ok());
    }

    #[test]
    fn an_unknown_host_is_refused() {
        assert!(checked_url("https://example.invalid/x.zip").is_err());
    }

    #[test]
    fn a_github_release_url_is_allowed() {
        assert!(checked_url(
            "https://github.com/waywallen/open-wallpaper-engine/releases/download/v1/x.zip"
        )
        .is_ok());
    }

    #[test]
    fn a_malformed_catalog_is_an_error() {
        assert!(serde_json::from_str::<CatalogFile>("not json").is_err());
    }
}
