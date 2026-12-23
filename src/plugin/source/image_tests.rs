use super::*;
use crate::probe::media::ProbeService;
use std::os::unix::fs::{symlink, PermissionsExt};

fn file(path: &Path, content: impl AsRef<[u8]>) {
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    std::fs::write(path, content).unwrap();
}

fn manager(env: serde_json::Value) -> (tempfile::TempDir, SourceManager) {
    manager_with_db(env, None)
}

fn manager_with_db(
    env: serde_json::Value,
    db: Option<DatabaseConnection>,
) -> (tempfile::TempDir, SourceManager) {
    let dir = tempfile::tempdir().unwrap();
    for (path, content) in [
        (
            "original.lua",
            include_str!("../../../plugins/org.waywallen.image/main.lua"),
        ),
        (
            "image/source.lua",
            include_str!("../../../plugins/org.waywallen.image/image/source.lua"),
        ),
        (
            "image/system.lua",
            include_str!("../../../plugins/org.waywallen.image/image/system.lua"),
        ),
        (
            "image/wallpaper.lua",
            include_str!("../../../plugins/org.waywallen.image/image/wallpaper.lua"),
        ),
    ] {
        file(&dir.path().join(path), content);
    }
    file(
        &dir.path().join("main.lua"),
        format!(
            r#"
local M = import("original")
local scan, detect = M.source.scan, M.source.auto_detect
local function configure(ctx)
    local values = ctx.json.parse([==[{env}]==])
    ctx.env = function(key) return values[key] end
    local library_settings = ctx.library_settings
    ctx.library_settings = function(path)
        local result = library_settings(path)
        result.scan_mode = values.SCAN_MODE or result.scan_mode
        return result
    end
end
M.source.scan = function(ctx) configure(ctx); return scan(ctx) end
M.source.auto_detect = function(ctx) configure(ctx); return detect(ctx) end
return M
"#
        ),
    );
    let manager = SourceManager::new().unwrap();
    if let Some(db) = db {
        manager.attach_db(db);
    }
    manager
        .load_plugin(
            &dir.path().join("main.lua"),
            "org.waywallen.image",
            "0.5.0",
            ENTRY_VERSION,
        )
        .unwrap();
    (dir, manager)
}

async fn scan(manager: &SourceManager, roots: &[PathBuf]) -> Vec<WallpaperEntry> {
    manager
        .scan_all(&HashMap::from([(
            "image".into(),
            roots
                .iter()
                .map(|p| p.to_str().unwrap().to_owned())
                .collect(),
        )]))
        .await
        .unwrap();
    manager.list()
}

#[tokio::test]
async fn image_system_auto_detect_keeps_modes_and_ignores_data_home() {
    let root = tempfile::tempdir().unwrap();
    for path in [
        "data/wallpapers",
        "data/gnome-background-properties",
        "data/backgrounds",
        "Pictures/Wallpapers",
        "home-data/wallpapers",
    ] {
        std::fs::create_dir_all(root.path().join(path)).unwrap();
    }
    let (_plugin, manager) = manager(serde_json::json!({
        "HOME": root.path(), "XDG_DATA_DIRS": root.path().join("data"), "XDG_DATA_HOME":root.path().join("home-data")
    }));
    let libraries = manager
        .auto_detect_all()
        .await
        .unwrap()
        .remove("image")
        .unwrap();
    assert_eq!(libraries.len(), 3);
    assert_eq!(libraries[0].settings["scan_mode"], "wallpapers");
    assert_eq!(libraries[1].settings["scan_mode"], "wallpapers");
    assert_eq!(libraries[2].settings["scan_mode"], "files");
    assert!(libraries
        .iter()
        .all(|library| !library.path.contains("home-data")));
}

#[tokio::test]
async fn image_system_descriptors_are_one_entry_each() {
    let root = tempfile::tempdir().unwrap();
    file(
        &root.path().join("KDE/metadata.json"),
        r#"{"KPlugin":{"Name":"Pair"}}"#,
    );
    file(
        &root.path().join("KDE/contents/images/1920x1080.png"),
        "image",
    );
    file(
        &root.path().join("KDE/contents/images/3840x2160.png"),
        "image",
    );
    file(
        &root.path().join("KDE/contents/images_dark/1920x1080.png"),
        "image",
    );
    file(
        &root.path().join("gnome/pair.xml"),
        r#"<wallpapers><wallpaper><name>Pair</name><filename>day.png</filename><filename-dark>night.png</filename-dark></wallpaper><wallpaper><filename>other.png</filename></wallpaper></wallpapers>"#,
    );
    file(
        &root.path().join("gnome/timed.xml"),
        r#"<background><static><duration>10</duration><file>day.png</file></static><transition><duration>10</duration><from>day.png</from><to>night.png</to></transition></background>"#,
    );
    file(&root.path().join("gnome/day.png"), "image");
    let (_plugin, manager) = manager(serde_json::json!({"SCAN_MODE":"wallpapers"}));
    let entries = scan(&manager, &[root.path().to_owned()]).await;
    assert_eq!(entries.len(), 3);
    assert!(entries.iter().all(|entry| entry.sub_type == "timeline"
        && entry.preview.is_none()
        && entry.can_remove == Some(false)));
    assert_eq!(
        entries
            .iter()
            .filter(|entry| entry.resource.ends_with(".xml"))
            .count(),
        2
    );
    let kde = entries
        .iter()
        .find(|entry| entry.resource.ends_with("metadata.json"))
        .unwrap();
    assert_eq!((kde.width, kde.height), (None, None));
    let apply = manager.call_apply("image", kde).await.unwrap();
    assert_eq!(apply.extras.len(), 1);
    assert_eq!(apply.extras["path"], kde.resource);
}

#[tokio::test]
async fn image_system_files_mode_does_not_infer_packages() {
    let root = tempfile::tempdir().unwrap();
    file(&root.path().join("metadata.json"), r#"{"KPlugin":{}}"#);
    file(&root.path().join("contents/images/1920x1080.png"), "image");
    file(&root.path().join("ignored.jxl"), "image");
    file(&root.path().join("ignored.xml"), "<wallpapers/>");
    let (_plugin, manager) = manager(serde_json::json!({}));
    let entries = scan(&manager, &[root.path().to_owned()]).await;
    assert_eq!(entries.len(), 1);
    assert_eq!(entries[0].sub_type, "");
    assert!(entries[0].resource.ends_with(".png"));
    assert!(entries[0].preview.is_none());
}

#[tokio::test]
async fn image_system_timeline_metadata_is_deferred_to_native_probe() {
    let root = tempfile::tempdir().unwrap();
    file(
        &root.path().join("metadata.json"),
        r#"{"KPlugin":{"Name":"Size"}}"#,
    );
    file(&root.path().join("contents/images/1920x1080.png"), "image");
    let db = crate::model::connect_url("sqlite::memory:").await.unwrap();
    let (_plugin, manager) = manager_with_db(
        serde_json::json!({"SCAN_MODE":"wallpapers"}),
        Some(db.clone()),
    );
    let path = root.path().to_str().unwrap().to_owned();
    let entries = scan(&manager, &[root.path().to_owned()]).await;
    assert_eq!(entries.len(), 1);
    assert!(entries[0].size.is_none() && entries[0].width.is_none() && entries[0].height.is_none());
    crate::model::sync::sync_plugin_entries(
        &db,
        crate::model::sync::PluginRef {
            name: "image",
            version: "1",
        },
        &entries,
        &[path],
    )
    .await
    .unwrap();
    crate::probe::task::run_pending(&db, Arc::new(ProbeService::with_tool(None)))
        .await
        .unwrap();
    let stored = repo::load_entries(&db).await.unwrap();
    assert!(stored[0].size.is_none() && stored[0].width.is_none() && stored[0].height.is_none());
    assert_eq!(stored[0].resource, entries[0].resource);
}

#[tokio::test]
async fn image_system_reads_saved_library_settings_on_each_scan() {
    let root = tempfile::tempdir().unwrap();
    file(
        &root.path().join("metadata.json"),
        r#"{"KPlugin":{"Name":"Test"}}"#,
    );
    file(&root.path().join("contents/images/1920x1080.png"), "image");
    let db = crate::model::connect_url("sqlite::memory:").await.unwrap();
    let (_plugin, manager) = manager_with_db(serde_json::json!({}), Some(db.clone()));
    let plugin = repo::upsert_plugin(&db, "image", "1").await.unwrap();
    let settings = HashMap::from([("scan_mode".into(), "wallpapers".into())]);
    let path = root.path().to_str().unwrap().to_owned();
    let library = repo::add_configured_library(&db, plugin.id, &path, None, &settings)
        .await
        .unwrap();
    let entries = scan(&manager, &[root.path().to_owned()]).await;
    assert_eq!(entries.len(), 1);
    assert_eq!(entries[0].sub_type, "timeline");
    crate::model::sync::sync_plugin_entries(
        &db,
        crate::model::sync::PluginRef {
            name: "image",
            version: "1",
        },
        &entries,
        std::slice::from_ref(&path),
    )
    .await
    .unwrap();
    let stored = repo::load_entries(&db).await.unwrap();
    assert_eq!(stored.len(), 1);
    assert_eq!(stored[0].sub_type, "timeline");
    assert_eq!(stored[0].resource, entries[0].resource);
    assert!(stored[0].preview.is_none());
    repo::set_library_settings(
        &db,
        library.id,
        &HashMap::from([("scan_mode".into(), "files".into())]),
    )
    .await
    .unwrap();
    manager.scan_source("image", &[path]).await.unwrap();
    let entries = manager.list();
    assert_eq!(entries.len(), 1);
    assert_eq!(entries[0].sub_type, "");
    assert!(entries[0].resource.ends_with(".png"));
}

#[test]
fn image_system_library_settings_validate_independently() {
    let (_plugin, manager) = manager(serde_json::json!({}));
    assert_eq!(
        manager.library_settings("image", HashMap::new()).unwrap()["scan_mode"],
        "files"
    );
    assert!(manager
        .library_settings(
            "image",
            HashMap::from([("scan_mode".into(), "unknown".into())])
        )
        .is_err());
    assert!(manager
        .library_settings("image", HashMap::from([("unknown".into(), "files".into())]))
        .is_err());
}

#[test]
fn image_system_data_dirs_defaults_and_rejects_relative_paths() {
    let lua = Lua::new();
    let module: LuaTable = lua
        .load(include_str!(
            "../../../plugins/org.waywallen.image/image/system.lua"
        ))
        .eval()
        .unwrap();
    let data_dirs = module.get::<LuaFunction>("data_dirs").unwrap();
    for value in [None, Some(String::new())] {
        let ctx = lua.create_table().unwrap();
        ctx.set(
            "env",
            lua.create_function(move |_, _: String| Ok(value.clone()))
                .unwrap(),
        )
        .unwrap();
        assert_eq!(
            data_dirs.call::<Vec<String>>(ctx).unwrap(),
            ["/usr/local/share", "/usr/share"]
        );
    }
    let ctx = lua.create_table().unwrap();
    ctx.set(
        "env",
        lua.create_function(|_, _: String| Ok("relative:/first/:/second:/first::"))
            .unwrap(),
    )
    .unwrap();
    assert_eq!(
        data_dirs.call::<Vec<String>>(ctx).unwrap(),
        ["/first", "/second"]
    );
}

#[tokio::test]
async fn image_system_preserves_user_depth_and_refreshes_removal_permissions() {
    assert_ne!(
        unsafe { libc::geteuid() },
        0,
        "permission test must run unprivileged"
    );
    let root = tempfile::tempdir().unwrap();
    let library = root.path().join("wallpapers");
    let path = library.join("album/one.png");
    for relative in [
        "a.png",
        "album/one.png",
        "album/nested/two.JPG",
        "album/nested/deeper/hidden.png",
    ] {
        file(&library.join(relative), b"image");
    }
    let (_plugin, manager) = manager(serde_json::json!({}));
    let entries = scan(&manager, &[library.clone()]).await;
    assert_eq!(entries.len(), 3);
    let mut entry = entries
        .iter()
        .find(|entry| entry.resource == path.to_str().unwrap())
        .unwrap()
        .clone();
    assert!(manager.supports_entry_remove(&entry));
    let parent = path.parent().unwrap();
    std::fs::set_permissions(parent, std::fs::Permissions::from_mode(0o555)).unwrap();
    let result = manager.remove_item("image", &entry, &[]).await;
    std::fs::set_permissions(parent, std::fs::Permissions::from_mode(0o755)).unwrap();
    assert!(result.is_err());
    assert!(path.exists());
    assert_eq!(manager.list().len(), 3);
    std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o444)).unwrap();
    entry.can_remove = Some(false);
    assert!(!manager.supports_entry_remove(&entry));
    let trash = root.path().join("trashed.png");
    manager
        .test_runtime("image")
        .lock()
        .await
        .remove_item_with_trash("image", &entry, &[], |selected| async {
            std::fs::rename(selected, &trash)?;
            Ok(())
        })
        .await
        .unwrap();
    assert_eq!(std::fs::read(&trash).unwrap(), b"image");
    assert!(!path.exists());

    let remaining = library.join("a.png");
    std::fs::set_permissions(&library, std::fs::Permissions::from_mode(0o555)).unwrap();
    let entries = scan(&manager, &[library.clone()]).await;
    std::fs::set_permissions(&library, std::fs::Permissions::from_mode(0o755)).unwrap();
    let entry = entries
        .iter()
        .find(|e| e.resource == remaining.to_str().unwrap())
        .unwrap();
    assert_eq!(entry.can_remove, Some(false));
    assert!(!manager.supports_entry_remove(entry));
    let entries = scan(&manager, &[library]).await;
    let entry = entries
        .iter()
        .find(|e| e.resource == remaining.to_str().unwrap())
        .unwrap();
    assert_eq!(entry.can_remove, Some(true));
    assert!(manager.supports_entry_remove(entry));
}

#[tokio::test]
async fn image_system_trashes_symlink_not_canonical_target() {
    let root = tempfile::tempdir().unwrap();
    let target = root.path().join("system/image.png");
    file(&target, b"image");
    let library = root.path().join("personal");
    std::fs::create_dir(&library).unwrap();
    let link = library.join("link.png");
    symlink(&target, &link).unwrap();
    let (_plugin, manager) = manager(serde_json::json!({}));
    let entries = scan(&manager, &[library]).await;
    let trashed = root.path().join("trashed-link");
    manager
        .test_runtime("image")
        .lock()
        .await
        .remove_item_with_trash("image", &entries[0], &[], |selected| async {
            std::fs::rename(selected, &trashed)?;
            Ok(())
        })
        .await
        .unwrap();
    assert!(trashed.is_symlink());
    assert!(!link.exists());
    assert!(target.exists());
}

#[tokio::test]
async fn image_system_trash_failure_preserves_the_original() {
    let root = tempfile::tempdir().unwrap();
    let path = root.path().join("one.png");
    file(&path, b"original");
    let (_plugin, manager) = manager(serde_json::json!({}));
    let entries = scan(&manager, &[root.path().to_owned()]).await;
    assert_eq!(manager.entry_removal(&entries[0]), Some(ItemRemoval::Trash));
    let result = manager
        .test_runtime("image")
        .lock()
        .await
        .remove_item_with_trash("image", &entries[0], &[], |selected| async move {
            assert_eq!(std::fs::read(selected)?, b"original");
            anyhow::bail!("trash unavailable")
        })
        .await;
    assert!(
        matches!(result, Err(Error::SourceItemRemoveFailed { message, .. }) if message.contains("trash unavailable"))
    );
    assert_eq!(std::fs::read(path).unwrap(), b"original");
}

#[tokio::test]
async fn image_system_trash_requires_the_selected_file_and_a_successful_callback() {
    let root = tempfile::tempdir().unwrap();
    let path = root.path().join("original.png");
    let other = root.path().join("other.png");
    file(&path, b"original");
    file(&other, b"other");
    let (plugin, manager) = manager(serde_json::json!({}));
    let entries = scan(&manager, &[root.path().to_owned()]).await;
    let entry = entries
        .iter()
        .find(|e| Path::new(&e.resource) == path)
        .unwrap();
    for (action, accepted) in [
        ("ctx.remove_file(item.path)", true),
        ("ctx.fs.remove_file(item.path)", true),
        ("ctx.trash_file(item.path); error('cancelled')", false),
        (
            "ctx.trash_file(item.path); ctx.trash_file(item.path)",
            false,
        ),
        (
            "ctx.remove_file(item.path:gsub('original', 'other'))",
            false,
        ),
        ("return true", false),
    ] {
        let legacy = plugin.path().join("legacy.lua");
        file(
            &legacy,
            format!(
                r#"
local M = import("original")
function M.source.remove(ctx, item) {action} end
return M
"#
            ),
        );
        let legacy_manager = SourceManager::new().unwrap();
        legacy_manager
            .load_plugin(&legacy, "org.waywallen.image", "0.5.0", ENTRY_VERSION)
            .unwrap();
        let result = legacy_manager
            .test_runtime("image")
            .lock()
            .await
            .remove_item_with_trash("image", entry, &[], |selected| async move {
                assert!(accepted);
                assert_eq!(selected, entry.resource);
                Ok(())
            })
            .await;
        assert_eq!(result.is_ok(), accepted, "{action}");
        assert_eq!(std::fs::read(&path).unwrap(), b"original");
        assert_eq!(std::fs::read(&other).unwrap(), b"other");
    }
}
