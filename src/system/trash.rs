use std::os::fd::AsFd;
use std::os::unix::fs::MetadataExt;
use std::path::Path;

use anyhow::{bail, Context};

pub(crate) async fn trash_file(resource: String) -> anyhow::Result<()> {
    let path = Path::new(&resource);
    if !path.is_absolute() {
        bail!("Only absolute local file paths can be moved to trash");
    }
    let metadata = tokio::fs::symlink_metadata(path).await?;
    if metadata.is_symlink() {
        // Opening a symlink for the portal would select its target.
        if super::is_flatpak() {
            bail!("Cannot safely move a symbolic link to trash through the desktop portal");
        }
        let output = tokio::process::Command::new("gio")
            .args(["trash", "--"])
            .arg(path)
            .env("GIO_USE_PORTALS", "0")
            .kill_on_drop(true)
            .output()
            .await
            .context("Could not start gio to trash the symbolic link")?;
        if !output.status.success() {
            bail!(
                "Could not trash the symbolic link: {}",
                String::from_utf8_lossy(&output.stderr).trim()
            );
        }
        return Ok(());
    }
    if !metadata.is_file() {
        bail!("Only regular files can be moved to trash");
    }
    let file = tokio::fs::OpenOptions::new()
        .read(true)
        .write(super::is_flatpak())
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_NOCTTY)
        .open(path)
        .await?;
    let opened = file.metadata().await?;
    if (opened.dev(), opened.ino()) != (metadata.dev(), metadata.ino()) {
        bail!("The selected file changed before it could be moved to trash");
    }
    ashpd::desktop::trash::trash_file(&file.as_fd())
        .await
        .context("Desktop portal could not move the file to trash")
}
