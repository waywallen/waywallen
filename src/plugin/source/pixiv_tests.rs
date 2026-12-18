use super::*;

fn entry(resource: &Path, library_root: &Path) -> WallpaperEntry {
    serde_json::from_value(serde_json::json!({
        "item_id": 1,
        "name": "Pixiv image",
        "wp_type": "image",
        "resource": resource.to_string_lossy(),
        "plugin_name": "pixiv",
        "library_root": library_root.to_string_lossy(),
        "external_id": "153029936",
    }))
    .unwrap()
}

#[tokio::test]
async fn pixiv_removal_deletes_flat_download_and_sidecar() {
    let directory = tempfile::tempdir().unwrap();
    let plugin_path =
        Path::new(env!("CARGO_MANIFEST_DIR")).join("plugins/org.waywallen.pixiv/main.lua");
    let image = directory.path().join("pixiv-153029936-p0.jpg");
    let sidecar = directory.path().join("pixiv-153029936-p0.jpg.json");
    std::fs::write(&image, b"image").unwrap();
    std::fs::write(&sidecar, b"{}").unwrap();

    let manager = SourceManager::new().unwrap();
    assert_eq!(
        manager
            .load_plugin(&plugin_path, "org.waywallen.pixiv", "0.1.0", ENTRY_VERSION)
            .unwrap(),
        "pixiv"
    );
    let entry = entry(&image, directory.path());
    assert_eq!(
        manager.entry_removal(&entry),
        Some(ItemRemoval::Download),
        "Pixiv downloads are flat remote files"
    );

    manager
        .remove_item(
            "pixiv",
            &entry,
            &[directory.path().to_string_lossy().to_string()],
        )
        .await
        .unwrap();

    assert!(!image.exists());
    assert!(!sidecar.exists());
}
