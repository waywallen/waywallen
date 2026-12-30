use super::*;

#[tokio::test]
async fn replacement_inherits_current_wallpaper_colors_and_position_together() {
    let mgr = Arc::new(RendererManager::new_default());
    let router = Router::new(mgr.clone());
    for id in ["original", "replacement"] {
        let renderer = RendererHandle::test_stub(id, "image");
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
    }
    let mut inner = router.inner.lock().await;
    let colors = ColorAdjustments {
        enabled: true,
        brightness: 0,
        ..Default::default()
    };
    let layout = WallpaperLayoutOverride {
        flip: Some(crate::wallframe::display::layout::Flip::Horizontal),
        ..Default::default()
    };
    let old = inner.renderer_slots.get_mut("original").unwrap();
    old.wallpaper_id = Some("wallpaper".into());
    old.wallpaper_colors = colors;
    inner
        .wallpaper_layout_overrides
        .insert("original".into(), layout);
    inner.inherit_wallpaper_settings("original", "replacement");
    let new = &inner.renderer_slots["replacement"];
    assert_eq!(new.wallpaper_id.as_deref(), Some("wallpaper"));
    assert_eq!(new.wallpaper_colors, colors);
    assert_eq!(inner.wallpaper_layout_overrides["replacement"], layout);
    inner.wallpaper_layout_overrides.remove("original");
    inner.inherit_wallpaper_settings("original", "replacement");
    assert!(!inner.wallpaper_layout_overrides.contains_key("replacement"));
    assert_eq!(inner.renderer_slots["replacement"].wallpaper_colors, colors);
    drop(inner);

    // A save after handover also reaches the replacement, even if the
    // original is retained while its last consumers finish releasing it.
    assert_eq!(
        router.update_wallpaper_layout("wallpaper", layout).await,
        ["original", "replacement"]
    );
    assert!(router
        .update_wallpaper_layout("unrelated", Default::default())
        .await
        .is_empty());
    {
        let inner = router.inner.lock().await;
        for id in ["original", "replacement"] {
            assert_eq!(inner.wallpaper_layout_overrides[id], layout);
            assert_eq!(inner.renderer_slots[id].wallpaper_colors, colors);
        }
    }
    router
        .update_wallpaper_layout("wallpaper", Default::default())
        .await;
    assert!(router
        .inner
        .lock()
        .await
        .wallpaper_layout_overrides
        .is_empty());
}

#[tokio::test]
async fn paused_colors_admit_one_tracked_static_refresh_without_resuming() {
    for ty in ["image", "video"] {
        let mgr = Arc::new(RendererManager::new_default());
        let router = Router::new(mgr.clone());
        let (renderer, peer, mut records) =
            RendererHandle::test_stub_with_peer_and_frame_records("r1", ty);
        renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
        mgr.register_test_handle(renderer.clone()).await;
        router.register_renderer(renderer).await;
        router
            .inner
            .lock()
            .await
            .renderer_slots
            .get_mut("r1")
            .unwrap()
            .wallpaper_id = Some("a".into());
        let mut registration = reg("A", 1920, 1080);
        registration.supports_color_transform = true;
        let mut capable = router.register_display(registration).await;
        let mut legacy = router.register_display(reg("B", 1920, 1080)).await;
        router.on_renderer_frame("r1", 1, 0, 1, 1).await;
        router.set_manual_pause(true).await;
        drain_display_events(&mut capable.rx);
        drain_display_events(&mut legacy.rx);
        drain_renderer_controls(&peer);

        let colors = ColorAdjustments {
            enabled: true,
            brightness: 0,
            ..Default::default()
        };
        router.update_wallpaper_colors("a", colors).await;
        assert!(matches!(
            drain_display_events(&mut capable.rx).as_slice(),
            [DisplayOutEvent::SetColorTransform(matrix)] if *matrix == color_transform(colors)
        ));
        let (message, _) = crate::wallframe::ipc::uds::recv_control(&peer).unwrap();
        assert_eq!(message, ControlMsg::RequestFrame);
        assert!(router.is_paused("r1").await);

        // Neither a duplicate nor a stale pool consumes the refresh.
        router.on_renderer_frame("r1", 1, 0, 1, 1).await;
        router.on_renderer_frame("r1", 2, 0, 2, 2).await;
        assert!(drain_display_events(&mut capable.rx).is_empty());
        while records.try_recv().is_ok() {}
        router.on_renderer_frame("r1", 1, 0, 2, 2).await;
        let events = drain_display_events(&mut capable.rx);
        if ty == "image" {
            assert!(matches!(events.as_slice(), [DisplayOutEvent::Frame {
                seq: 2, member: Some(_), consumption, ..
            }] if consumption.is_current()));
            assert!(matches!(records.try_recv().unwrap(),
                crate::wallframe::sync::FrameRecord::Register { consumers, .. }
                    if consumers.len() == 1 && consumers[0].display_id == capable.id
            ));
        } else {
            assert!(events.is_empty(), "an edit must not advance a paused video");
        }

        router.update_wallpaper_colors("a", colors).await;
        router.on_renderer_frame("r1", 1, 0, 3, 3).await;
        assert!(drain_display_events(&mut capable.rx).is_empty());
        assert!(drain_display_events(&mut legacy.rx).is_empty());
        assert!(router.is_paused("r1").await);
    }
}

#[tokio::test]
async fn wallpaper_colors_follow_bindings_and_live_edits_only_reach_matching_displays() {
    let mgr = Arc::new(RendererManager::new_default());
    let router = Router::new(mgr.clone());
    let add = |id: &'static str, wallpaper: &'static str| {
        let mgr = mgr.clone();
        let router = router.clone();
        async move {
            let renderer = RendererHandle::test_stub(id, "image");
            renderer.test_publish_pool(fake_published_pool(1, 1920, 1080));
            mgr.register_test_handle(renderer.clone()).await;
            router.register_renderer(renderer).await;
            router
                .inner
                .lock()
                .await
                .renderer_slots
                .get_mut(id)
                .unwrap()
                .wallpaper_id = Some(wallpaper.into());
        }
    };
    add("r1", "a").await;
    let capable = |name| {
        let mut registration = reg(name, 1920, 1080);
        registration.supports_color_transform = true;
        registration
    };
    let mut legacy = router.register_display(reg("legacy", 1920, 1080)).await;
    let mut first = router.register_display(capable("first")).await;
    let mut shared = router.register_display(capable("shared")).await;
    let mut other = router.register_display(capable("other")).await;
    let mut duplicate = router.register_display(capable("duplicate")).await;
    // Add each extra renderer just before linking it so orphan cleanup
    // from the preceding operation cannot discard the next test handle.
    add("r2", "b").await;
    router.relink_displays_to(&[other.id], "r2").await;
    add("r3", "a").await;
    router.relink_displays_to(&[duplicate.id], "r3").await;
    {
        let inner = router.inner.lock().await;
        for (display, id) in [
            (&first, "r1"),
            (&shared, "r1"),
            (&other, "r2"),
            (&duplicate, "r3"),
        ] {
            let binding = inner.displays[&display.id].binding.as_ref().unwrap();
            assert_eq!(binding.renderer.id, id);
        }
    }
    assert_eq!(
        router
            .snapshot_displays()
            .await
            .iter()
            .filter(|d| d.supports_color_transform)
            .count(),
        4
    );
    for display in [&mut first, &mut shared, &mut other, &mut duplicate] {
        assert!(drain_display_events(&mut display.rx)
            .iter()
            .any(|event| matches!(
                event, DisplayOutEvent::SetColorTransform(m) if *m == IDENTITY
            )));
    }
    assert!(!drain_display_events(&mut legacy.rx)
        .iter()
        .any(|event| matches!(event, DisplayOutEvent::SetColorTransform(_))));
    let only_color = |rx: &mut mpsc::UnboundedReceiver<DisplayOutEvent>, colors| {
        let events = drain_display_events(rx);
        assert!(
            matches!(
                events.as_slice(),
                [DisplayOutEvent::SetColorTransform(matrix)] if *matrix == color_transform(colors)
            ),
            "expected a single update for {colors:?}, got {} events",
            events.len()
        );
    };
    let a = ColorAdjustments {
        enabled: true,
        hue: 30,
        ..Default::default()
    };
    let b = ColorAdjustments {
        enabled: true,
        brightness: 0,
        ..Default::default()
    };
    router.update_wallpaper_colors("a", a).await;
    for display in [&mut first, &mut shared, &mut duplicate] {
        only_color(&mut display.rx, a);
    }
    assert!(drain_display_events(&mut legacy.rx).is_empty());
    assert!(drain_display_events(&mut other.rx).is_empty());
    router.update_wallpaper_colors("a", a).await;
    router.update_wallpaper_colors("idle", b).await;
    router.update_wallpaper_colors("b", b).await;
    only_color(&mut other.rx, b);
    assert!(drain_display_events(&mut first.rx).is_empty());
    assert!(drain_display_events(&mut shared.rx).is_empty());
    assert!(drain_display_events(&mut duplicate.rx).is_empty());

    // Change wallpapers twice without touching either slider. The existing
    // binding retires before the new colors and any static frame replay.
    for (id, colors) in [("r2", b), ("r1", a)] {
        router.relink_displays_to(&[first.id], id).await;
        let events = drain_display_events(&mut first.rx);
        let unbind = events
            .iter()
            .position(|e| matches!(e, DisplayOutEvent::Unbind { .. }))
            .unwrap();
        let transform = events
            .iter()
            .position(|e| {
                matches!(
                    e, DisplayOutEvent::SetColorTransform(matrix) if *matrix == color_transform(colors)
                )
            })
            .unwrap();
        let bind = events
            .iter()
            .position(|e| matches!(e, DisplayOutEvent::Bind { .. }))
            .unwrap();
        assert!(unbind < transform && transform < bind);
    }
    router
        .update_wallpaper_colors(
            "a",
            ColorAdjustments {
                enabled: false,
                ..a
            },
        )
        .await;
    for display in [&mut first, &mut shared, &mut duplicate] {
        only_color(&mut display.rx, ColorAdjustments::default());
    }
    assert!(drain_display_events(&mut legacy.rx).is_empty());
    assert!(drain_display_events(&mut other.rx).is_empty());
}
