use std::path::{Path, PathBuf};

use anyhow::Context;
use futures_util::StreamExt;
use sha2::{Digest, Sha256};
use tokio::io::AsyncWriteExt;

use crate::error::{Error, Result};
use crate::plugin::update::PluginUpdateInfo;

/// A plugin package is a few hundred megabytes at most (CEF dominates). The
/// cap exists so a wrong or hostile url cannot fill the disk.
const MAX_PACKAGE_BYTES: u64 = 1024 * 1024 * 1024;
const DOWNLOAD_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(600);

/// Where packages are written while they are being installed.
///
/// A world-writable temp directory lets another local user pre-create the
/// directory and swap the archive between the checksum check and the install,
/// which would defeat the checksum entirely. Prefer the per-session runtime
/// directory and create it private either way.
fn download_dir() -> PathBuf {
    std::env::var_os("XDG_RUNTIME_DIR")
        .map(PathBuf::from)
        .map(|dir| dir.join("waywallen/plugin-install"))
        .unwrap_or_else(|| std::env::temp_dir().join("waywallen-plugin-updates"))
}

fn prepare_dir(dir: &Path) -> Result<()> {
    use std::os::unix::fs::PermissionsExt;
    std::fs::create_dir_all(dir)
        .with_context(|| format!("create plugin download directory {}", dir.display()))?;
    let metadata = std::fs::symlink_metadata(dir)?;
    if !metadata.is_dir() || metadata.file_type().is_symlink() {
        return Err(Error::PluginInstallFailed(format!(
            "plugin download directory {} is not a plain directory",
            dir.display()
        )));
    }
    // Somebody else's directory could be replaced while we write into it.
    let owned = std::os::unix::fs::MetadataExt::uid(&metadata) == nix_uid();
    if !owned {
        return Err(Error::PluginInstallFailed(format!(
            "plugin download directory {} is not owned by this user",
            dir.display()
        )));
    }
    if metadata.permissions().mode() & 0o077 != 0 {
        std::fs::set_permissions(dir, std::fs::Permissions::from_mode(0o700))?;
    }
    Ok(())
}

fn nix_uid() -> u32 {
    // SAFETY: geteuid has no preconditions and cannot fail.
    unsafe { libc::geteuid() }
}

#[derive(Clone, Copy)]
pub(super) enum ArchiveSource {
    InstalledPlugin,
    Catalog,
}

impl ArchiveSource {
    fn request(self, raw_url: &str) -> Result<(reqwest::Client, reqwest::Url)> {
        let mut builder =
            reqwest::Client::builder().user_agent("Mozilla/5.0 (X11; Linux x86_64) waywallen");
        let url = match self {
            // Updates of an already installed plugin keep the behaviour they
            // had: a publisher's archive may be large and slow, and reqwest's
            // timeout covers the whole body, not idle time.
            Self::InstalledPlugin => reqwest::Url::parse(raw_url)
                .with_context(|| format!("invalid plugin update URL {raw_url}"))?,
            Self::Catalog => {
                builder = builder
                    .timeout(DOWNLOAD_TIMEOUT)
                    .redirect(crate::plugin::catalog::redirect_policy());
                crate::plugin::catalog::checked_url(raw_url).map_err(Error::PluginInstallFailed)?
            }
        };
        Ok((
            builder.build().context("build plugin download client")?,
            url,
        ))
    }
}

pub(super) async fn download_archive(
    info: &PluginUpdateInfo,
    source: ArchiveSource,
    reporter: crate::tasks::ProgressReporter,
) -> Result<PathBuf> {
    let tmp_dir = download_dir();
    prepare_dir(&tmp_dir)?;
    let unique = uuid::Uuid::new_v4();
    let part = tmp_dir.join(format!("{unique}.part"));
    let archive = tmp_dir.join(format!("{unique}.zip"));
    let result = download_archive_inner(info, source, &part, &archive, reporter).await;
    if result.is_err() {
        let _ = tokio::fs::remove_file(&part).await;
        let _ = tokio::fs::remove_file(&archive).await;
    }
    result
}

async fn download_archive_inner(
    info: &PluginUpdateInfo,
    source: ArchiveSource,
    part: &Path,
    archive: &Path,
    reporter: crate::tasks::ProgressReporter,
) -> Result<PathBuf> {
    let expected = normalize_sha256(&info.sha256)?;
    let (client, url) = source.request(&info.zip_url)?;
    let response = client
        .get(url)
        .send()
        .await
        .with_context(|| format!("download plugin update {}", info.zip_url))?
        .error_for_status()
        .with_context(|| format!("download plugin update response {}", info.zip_url))?;
    let total = response.content_length();
    let mut stream = response.bytes_stream();
    {
        use std::os::unix::fs::OpenOptionsExt;
        std::fs::OpenOptions::new()
            .write(true)
            .create_new(true)
            .mode(0o600)
            .open(part)?;
    }
    let mut file = tokio::fs::OpenOptions::new().write(true).open(part).await?;
    let mut hasher = Sha256::new();
    let mut received = 0u64;

    reporter.report(0.10, "");
    while let Some(chunk) = stream.next().await {
        let chunk = chunk.context("download plugin update chunk")?;
        received = received.saturating_add(chunk.len() as u64);
        if received > MAX_PACKAGE_BYTES {
            return Err(Error::PluginInstallFailed(format!(
                "plugin '{}' package exceeds {MAX_PACKAGE_BYTES} bytes",
                info.plugin_id
            )));
        }
        file.write_all(&chunk).await?;
        hasher.update(&chunk);
        let progress = total
            .filter(|total| *total > 0)
            .map(|total| received as f32 / total as f32)
            .unwrap_or(0.5);
        reporter.report(0.10 + progress.clamp(0.0, 1.0) * 0.65, "");
    }
    file.flush().await?;
    drop(file);

    if hex_lower(&hasher.finalize()) != expected {
        return Err(Error::PluginInstallFailed(format!(
            "plugin '{}' update sha256 mismatch",
            info.plugin_id
        )));
    }
    reporter.report(0.78, "");
    tokio::fs::rename(part, archive).await?;
    Ok(archive.to_path_buf())
}

fn normalize_sha256(value: &str) -> Result<String> {
    let trimmed = value.trim().to_ascii_lowercase();
    if trimmed.len() == 64 && trimmed.bytes().all(|byte| byte.is_ascii_hexdigit()) {
        Ok(trimmed)
    } else {
        Err(Error::PluginInstallFailed("invalid update sha256".into()))
    }
}

fn hex_lower(bytes: &[u8]) -> String {
    const HEX: &[u8; 16] = b"0123456789abcdef";
    let mut output = String::with_capacity(bytes.len() * 2);
    for byte in bytes {
        output.push(HEX[(byte >> 4) as usize] as char);
        output.push(HEX[(byte & 0x0f) as usize] as char);
    }
    output
}

#[cfg(test)]
mod tests {
    #[test]
    fn only_catalog_downloads_require_a_listed_host() {
        let url = "https://publisher.example.invalid/plugin.zip";
        assert!(super::ArchiveSource::InstalledPlugin.request(url).is_ok());
        assert!(super::ArchiveSource::Catalog.request(url).is_err());
    }

    use super::*;

    #[test]
    fn sha256_normalization_requires_full_hex_digest() {
        assert!(normalize_sha256(&"A".repeat(64)).is_ok());
        assert!(normalize_sha256("abc").is_err());
        assert!(normalize_sha256(&"z".repeat(64)).is_err());
    }
}
