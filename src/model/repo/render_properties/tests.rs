use super::WallpaperDisplayEdit::{Colors, Layout};
use super::*;
use crate::catalog::properties::WallpaperLayoutOverride;
use crate::model::connect_url;
use crate::wallframe::display::layout::{FillMode, Flip, Location, Rotation};

async fn two_items() -> (DatabaseConnection, i64, i64) {
    let db = connect_url("sqlite::memory:").await.unwrap();
    let plugin = upsert_plugin(&db, "image", "1").await.unwrap();
    let library = add_library(&db, plugin.id, "/wallpapers").await.unwrap();
    let args = |path: &'static str| ItemUpsertArgs {
        plugin_id: plugin.id,
        library_id: library.id,
        path,
        ty: "image",
        sub_type: "",
        display_name: "",
        preview_path: None,
        description: None,
        external_id: None,
        web_url: None,
        update_available: false,
        size: None,
        width: None,
        height: None,
        content_rating: None,
        can_remove: None,
    };
    let a = upsert_item(&db, args("a.png")).await.unwrap();
    let b = upsert_item(&db, args("b.png")).await.unwrap();
    assert_ne!(a.id, b.id);
    (db, a.id, b.id)
}

async fn round_trip(
    db: &DatabaseConnection,
    id: i64,
    edit: WallpaperDisplayEdit,
) -> WallpaperDisplayOverrides {
    let updated = edit_wallpaper_display(db, id, edit).await.unwrap();
    let (_, stored) = get_wallpaper_presentation(db, id).await.unwrap();
    assert_eq!(stored, updated);
    stored
}

#[tokio::test]
async fn colors_only_preserve_renderer_properties_and_inherit_layout() {
    let (db, a, b) = two_items().await;
    let renderer = HashMap::from([
        ("speed".to_owned(), "0".to_owned()),
        ("waywallen.enable_audio".to_owned(), "false".to_owned()),
    ]);
    for (key, value) in &renderer {
        set_user_property_override(&db, a, key, Some(value))
            .await
            .unwrap();
    }
    set_user_property_override(&db, b, "speed", Some("8"))
        .await
        .unwrap();
    for enabled in [true, false, true] {
        let colors = ColorAdjustments {
            enabled,
            tint_rgb: 0,
            hue: 217,
            saturation: 0,
            brightness: 0,
            contrast: 143,
        };
        let stored = round_trip(&db, a, Colors(colors)).await;
        assert_eq!(stored.colors, colors);
        assert!(stored.layout.is_empty());
        assert_eq!(
            get_wallpaper_presentation(&db, a).await.unwrap().0,
            renderer
        );
        assert_eq!(get_user_property_overrides(&db, a).await.unwrap(), renderer);
    }
    assert_eq!(
        get_wallpaper_presentation(&db, b).await.unwrap(),
        (
            HashMap::from([("speed".to_owned(), "8".to_owned())]),
            WallpaperDisplayOverrides::default()
        )
    );
}

#[tokio::test]
async fn position_and_colors_can_be_saved_and_cleared_in_either_order() {
    let (db, a, b) = two_items().await;
    let position = ResolvedLayout {
        fillmode: FillMode::Centered,
        location: Location::new(0, 73),
        rotation: Rotation::Cw90,
        flip: Flip::Horizontal,
    };
    let colors = ColorAdjustments {
        enabled: true,
        tint_rgb: 0x123456,
        ..Default::default()
    };
    let both = WallpaperDisplayOverrides {
        layout: WallpaperLayoutOverride::from_resolved(position),
        colors,
    };

    round_trip(&db, a, Layout(Some(position))).await;
    assert_eq!(round_trip(&db, a, Colors(colors)).await, both);
    round_trip(&db, b, Colors(colors)).await;
    assert_eq!(round_trip(&db, b, Layout(Some(position))).await, both);

    let colors_only = round_trip(&db, a, Layout(None)).await;
    assert_eq!(colors_only.colors, colors);
    assert!(colors_only.layout.is_empty());
    let position_only = round_trip(&db, b, Colors(Default::default())).await;
    assert_eq!(position_only.layout.materialize(), position);
    assert_eq!(position_only.colors, ColorAdjustments::default());
    assert_eq!(
        get_wallpaper_presentation(&db, a).await.unwrap().1,
        colors_only
    );

    for (id, clear) in [(a, Colors(Default::default())), (b, Layout(None))] {
        assert_eq!(
            round_trip(&db, id, clear).await,
            WallpaperDisplayOverrides::default()
        );
        let row = item::Entity::find_by_id(id)
            .one(&db)
            .await
            .unwrap()
            .unwrap();
        assert!(row.wallpaper_layout_override.is_none());
    }
}

#[tokio::test]
async fn layout_edits_repair_unusable_records_and_preserve_unrelated_keys() {
    let (db, a, b) = two_items().await;
    let position = ResolvedLayout {
        fillmode: FillMode::Centered,
        location: Location::new(0, 74),
        rotation: Rotation::Cw90,
        flip: Flip::Both,
    };
    for raw in ["null", "{broken", "42", r#"{"future":{"x":42},"flip":0}"#] {
        for (id, layout) in [(a, Some(position)), (b, None)] {
            item::Entity::update(item::ActiveModel {
                id: Set(id),
                wallpaper_layout_override: Set(Some(raw.to_owned())),
                ..Default::default()
            })
            .exec(&db)
            .await
            .unwrap();
            let stored = round_trip(&db, id, Layout(layout)).await;
            assert_eq!(
                stored.layout,
                layout
                    .map(WallpaperLayoutOverride::from_resolved)
                    .unwrap_or_default()
            );
            let row = item::Entity::find_by_id(id)
                .one(&db)
                .await
                .unwrap()
                .unwrap();
            if raw.contains("future") {
                let json: serde_json::Value =
                    serde_json::from_str(row.wallpaper_layout_override.as_deref().unwrap())
                        .unwrap();
                assert_eq!(json["future"]["x"], 42);
            } else if layout.is_none() {
                assert!(row.wallpaper_layout_override.is_none());
            }
        }
    }
}

#[tokio::test]
async fn color_edits_keep_legacy_layouts_until_explicitly_cleared() {
    let (db, a, b) = two_items().await;
    // Older items stored layout keys alongside renderer properties.
    for (key, value) in [
        ("waywallen.fill_mode", "centered"),
        ("waywallen.location_x", "0"),
        ("waywallen.location_y", "71"),
        ("waywallen.rotation", "cw_90"),
        ("speed", "2"),
    ] {
        set_user_property_override(&db, a, key, Some(value))
            .await
            .unwrap();
    }
    // The original layout JSON predates the flip field.
    let old = r#"{"fillmode":"centered","location":{"x":0,"y":71},"rotation":"cw90"}"#;
    item::Entity::update(item::ActiveModel {
        id: Set(b),
        wallpaper_layout_override: Set(Some(old.to_owned())),
        ..Default::default()
    })
    .exec(&db)
    .await
    .unwrap();

    let colors = ColorAdjustments {
        enabled: true,
        saturation: 0,
        ..Default::default()
    };
    for (id, flip) in [(a, None), (b, Some(Flip::None))] {
        let stored = round_trip(&db, id, Colors(colors)).await;
        assert_eq!(
            stored.layout,
            WallpaperLayoutOverride {
                fillmode: Some(FillMode::Centered),
                location: Some(Location::new(0, 71)),
                rotation: Some(Rotation::Cw90),
                flip,
            }
        );
        assert_eq!(stored.colors, colors);
        let cleared = round_trip(&db, id, Layout(None)).await;
        assert!(cleared.layout.is_empty());
        assert_eq!(cleared.colors, colors);
    }
    assert_eq!(
        get_user_property_overrides(&db, a).await.unwrap(),
        HashMap::from([("speed".to_owned(), "2".to_owned())])
    );
}

#[tokio::test]
async fn invalid_color_data_does_not_lose_layout_or_overwrite_unreadable_records() {
    let (db, a, b) = two_items().await;
    let invalid_color = r#"{"fillmode":"centered","color_adjustments":{"hue":"bad"}}"#;
    let broken = r#"{"fillmode":"centered""#;
    for (id, raw) in [(a, invalid_color), (b, broken)] {
        item::Entity::update(item::ActiveModel {
            id: Set(id),
            wallpaper_layout_override: Set(Some(raw.to_owned())),
            ..Default::default()
        })
        .exec(&db)
        .await
        .unwrap();
    }

    let (_, display) = get_wallpaper_presentation(&db, a).await.unwrap();
    assert_eq!(display.layout.fillmode, Some(FillMode::Centered));
    assert_eq!(display.colors, ColorAdjustments::default());
    let edit = Colors(ColorAdjustments {
        enabled: true,
        hue: 90,
        ..Default::default()
    });
    let repaired = round_trip(&db, a, edit).await;
    assert_eq!(repaired.layout, display.layout);
    assert_eq!(repaired.colors.hue, 90);

    assert!(edit_wallpaper_display(&db, b, edit).await.is_err());
    let row = item::Entity::find_by_id(b).one(&db).await.unwrap().unwrap();
    assert_eq!(row.wallpaper_layout_override.as_deref(), Some(broken));
}
