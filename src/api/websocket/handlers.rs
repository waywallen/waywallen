use super::*;

pub(super) fn query_error(query: &str, error: impl std::fmt::Display) -> String {
    let error = error.to_string();
    log::error!("{query} failed: {error}");
    error
}

fn canvas_members_from_pb(
    members: Vec<pb::CanvasMemberInput>,
) -> Result<std::collections::HashMap<String, crate::settings::CanvasMemberPrefs>, Error> {
    let mut out = std::collections::HashMap::with_capacity(members.len());
    for member in members {
        let key = member.settings_key.trim().to_string();
        let rect = member
            .rect
            .ok_or_else(|| Error::CanvasInvalid(format!("canvas member '{key}' has no rect")))?;
        let previous = out.insert(
            key.clone(),
            crate::settings::CanvasMemberPrefs {
                rect: crate::wallframe::display::placement::CanvasRect {
                    x: rect.x,
                    y: rect.y,
                    width: rect.width,
                    height: rect.height,
                },
                aspect_locked: member.aspect_locked,
            },
        );
        if previous.is_some() {
            return Err(Error::CanvasInvalid(format!(
                "canvas member '{key}' appears more than once"
            )));
        }
    }
    Ok(out)
}

fn canvas_layout_from_pb(
    layout: Option<&pb::LayoutOverride>,
) -> crate::settings::CanvasLayoutPrefs {
    let Some(layout) = layout else {
        return crate::settings::CanvasLayoutPrefs::default();
    };
    crate::settings::CanvasLayoutPrefs {
        fillmode: layout
            .fillmode_set
            .then(|| fillmode_from_pb(layout.fillmode))
            .flatten(),
        location: layout
            .location_set
            .then(|| location_from_pb(layout.location_x, layout.location_y)),
        rotation: layout
            .rotation_set
            .then(|| rotation_from_pb(layout.rotation))
            .flatten(),
        flip: layout.flip_set.then(|| flip_from_pb(layout.flip)).flatten(),
    }
}

fn presentation_targets_from_pb(
    targets: Vec<pb::PresentationTarget>,
) -> Result<Vec<application::ApplyTarget>, Error> {
    targets
        .into_iter()
        .map(|target| match target.target {
            Some(pb::presentation_target::Target::DisplayId(display_id)) => {
                Ok(application::ApplyTarget::Display(display_id))
            }
            Some(pb::presentation_target::Target::CanvasId(canvas_id))
                if !canvas_id.trim().is_empty() =>
            {
                Ok(application::ApplyTarget::Canvas(canvas_id))
            }
            _ => Err(Error::InvalidArgument(
                "presentation target is empty".to_string(),
            )),
        })
        .collect()
}

async fn presentation_display_ids(
    state: &Arc<DaemonContext>,
    targets: &[application::ApplyTarget],
) -> Result<Vec<u64>, Error> {
    let requested = targets
        .iter()
        .map(|target| match target {
            application::ApplyTarget::Display(display_id) => {
                crate::wallframe::routing::ConfigTargetId::Display(*display_id)
            }
            application::ApplyTarget::Canvas(canvas_id) => {
                crate::wallframe::routing::ConfigTargetId::Canvas(canvas_id.clone())
            }
        })
        .collect::<Vec<_>>();
    Ok(state
        .router
        .resolve_config_targets((!requested.is_empty()).then_some(requested.as_slice()))
        .await?
        .into_iter()
        .flat_map(|target| target.members.into_iter().map(|member| member.display_id))
        .collect())
}

pub(super) async fn dispatch(state: &Arc<DaemonContext>, req: pb::Request) -> pb::Response {
    let rid = req.request_id;
    build_response(rid, dispatch_inner(state, req).await)
}

pub(super) async fn dispatch_inner(
    state: &Arc<DaemonContext>,
    req: pb::Request,
) -> Result<pb::response::Payload, Error> {
    let payload = req
        .payload
        .ok_or(Error::UnexpectedPayload("empty request payload"))?;

    use pb::request::Payload as Req;
    use pb::response::Payload as Res;

    let _playlist_edit = if matches!(
        &payload,
        Req::PlaylistCreate(_)
            | Req::PlaylistUpdate(_)
            | Req::PlaylistDelete(_)
            | Req::PlaylistRename(_)
            | Req::PlaylistSetItems(_)
            | Req::PlaylistSetMode(_)
            | Req::PlaylistSetInterval(_)
    ) {
        Some(state.playlist_mutation.lock().await)
    } else {
        None
    };
    let _invalidate = if matches!(&payload, Req::WallpaperHide(_) | Req::LibraryRemove(_)) {
        Some(application::wallpaper_query::InvalidateOnDrop(
            state.wallpaper_changes.clone(),
        ))
    } else {
        None
    };

    Ok(match payload {
        Req::Health(_) => Res::Health(pb::HealthResponse {
            service: "waywallen".into(),
            state: "healthy".into(),
            os_name: state.system_info.os_name().to_owned(),
        }),

        Req::RendererSpawn(r) => {
            // Low-level RPC: caller hands in a single `metadata` map.
            // Treat it as both CLI extras and Init.settings for manual use.
            let wp_type = if r.wp_type.is_empty() {
                "scene".into()
            } else {
                r.wp_type
            };
            let mut settings = r.metadata.clone();
            if r.fps != 0 {
                settings.insert("fps".to_string(), r.fps.to_string());
            }
            let registry = state.renderer_manager.registry_snapshot();
            let renderer = registry
                .resolve(&wp_type)
                .ok_or_else(|| Error::NoRendererForType(wp_type.clone()))?;
            state
                .settings
                .apply_global_renderer_settings(renderer, &mut settings);
            let renderer_name = renderer.name.clone();
            let spawn_req = renderer_manager::SpawnRequest {
                wp_type,
                extras: r.metadata,
                settings,
                test_pattern: false,
                renderer_name: Some(renderer_name),
                user_property_overrides: Default::default(),
                default_user_properties: Default::default(),
            };
            // Wallframe returns typed spawn errors directly.
            let id = state.router.spawn_renderer(spawn_req).await?;
            Res::RendererSpawn(pb::RendererSpawnResponse { renderer_id: id })
        }

        Req::RendererList(_) => {
            let snapshots = state.router.snapshot_renderers().await;
            let ids = snapshots
                .iter()
                .map(|snapshot| snapshot.id.clone())
                .collect();
            let instances = snapshots
                .into_iter()
                .map(|snapshot| renderer_snapshot_to_pb(snapshot, &state.settings))
                .collect();
            Res::RendererList(pb::RendererListResponse {
                renderers: ids,
                instances,
            })
        }

        Req::RendererPlay(r) => {
            if !state
                .router
                .set_renderer_paused(&r.renderer_id, false)
                .await
            {
                return Err(Error::RendererNotFound(r.renderer_id));
            }
            Res::RendererPlay(pb::Empty {})
        }

        Req::RendererPause(r) => {
            if !state.router.set_renderer_paused(&r.renderer_id, true).await {
                return Err(Error::RendererNotFound(r.renderer_id));
            }
            Res::RendererPause(pb::Empty {})
        }

        Req::GlobalPauseToggle(_) => {
            let paused = application::toggle_pause_all(state).await?;
            Res::GlobalPauseToggle(pb::GlobalPauseToggleResponse { paused })
        }

        Req::GlobalPauseSet(r) => {
            let paused = application::set_pause_all(state, r.paused).await?;
            Res::GlobalPauseSet(pb::GlobalPauseSetResponse { paused })
        }

        Req::GlobalMuteSet(r) => {
            let muted = application::set_mute_all(state, r.muted).await?;
            Res::GlobalMuteSet(pb::GlobalMuteSetResponse { muted })
        }

        Req::GlobalStopSet(r) => {
            let stopped = application::set_stop_all(state, r.stopped).await?;
            Res::GlobalStopSet(pb::GlobalStopSetResponse { stopped })
        }

        Req::RendererMouse(r) => {
            // Subscription-gated: skipped silently when the renderer's
            // renderer has not registered the pointer event.
            state
                .renderer_manager
                .send_pointer_motion(
                    &r.renderer_id,
                    crate::wallframe::ipc::proto::PointerMotion {
                        x: r.x as f32,
                        y: r.y as f32,
                        timestamp_us: 0,
                        modifiers: 0,
                    },
                )
                .await?;
            Res::RendererMouse(pb::Empty {})
        }

        Req::RendererFps(r) => {
            if !state
                .router
                .update_renderer_assignment_fps(&r.renderer_id, r.fps)
                .await
            {
                return Err(Error::RendererNotFound(r.renderer_id));
            }
            if state.renderer_manager.get(&r.renderer_id).await.is_none() {
                return Ok(Res::RendererFps(pb::Empty {}));
            }
            state
                .renderer_manager
                .send_setting_changed(&r.renderer_id, Vec::new(), Some(r.fps))
                .await?;
            Res::RendererFps(pb::Empty {})
        }

        Req::RendererKill(r) => {
            state.router.kill_renderer_drop(&r.renderer_id).await?;
            Res::RendererKill(pb::Empty {})
        }

        Req::RendererPluginList(_) => {
            let registry = state.renderer_manager.registry_snapshot();
            // Renderer version = owning plugin's version, by plugin_id.
            let plugins = state.plugins.read().await;
            let plugin_versions: std::collections::HashMap<&str, &str> = plugins
                .iter()
                .map(|p| (p.id.as_str(), p.version.as_str()))
                .collect();
            let renderers = registry
                .all_renderers()
                .iter()
                .map(|def| {
                    renderer_def_to_pb(
                        def,
                        plugin_versions
                            .get(def.plugin_id.as_str())
                            .copied()
                            .unwrap_or(""),
                    )
                })
                .collect();
            // `supported_types` comes from a HashMap; sort so the UI's
            // type chips/menus keep a stable alphabetical order.
            let mut supported_types: Vec<_> =
                registry.supported_types().into_iter().cloned().collect();
            supported_types.sort();
            // Presentation only: every type keeps its key in
            // `supported_types`, and a type whose renderer names no label
            // simply has no entry here.
            let type_labels = supported_types
                .iter()
                .filter_map(|wp_type| {
                    let label = registry.type_label(wp_type)?;
                    Some(pb::WallpaperTypeInfo {
                        r#type: wp_type.clone(),
                        label: label.text().to_string(),
                        label_text: crate::control_proto::plugin_message_to_proto(&label),
                    })
                })
                .collect();
            Res::RendererPluginList(pb::RendererPluginListResponse {
                renderers,
                supported_types,
                type_labels,
            })
        }

        Req::PluginList(_) => {
            let registry = state.renderer_manager.registry_snapshot();
            let renderer_defs: Vec<_> = registry.all_renderers().into_iter().cloned().collect();
            let packages = state.plugins.read().await.clone();
            let inactive_system = state.inactive_system.read().await.clone();
            let inactive_user = state.inactive_user.read().await.clone();
            let mut plugins = Vec::new();
            for pkg in packages {
                let renderers = renderer_defs
                    .iter()
                    .filter(|def| def.plugin_id == pkg.id)
                    .map(|def| renderer_def_to_pb(def, &pkg.version))
                    .collect();
                let update_info =
                    crate::plugin::update::snapshot_for_package(&state.plugin_updates, &pkg).await;
                plugins.push(pb::PluginInfo {
                    id: pkg.id.clone(),
                    name: pkg.name.text().to_string(),
                    name_text: crate::control_proto::plugin_message_to_proto(&pkg.name),
                    version: pkg.version.clone(),
                    has_source: pkg.has_entry,
                    renderers,
                    system: pkg.system,
                    update: pkg.update.clone().unwrap_or_default(),
                    update_info: Some(plugin_update_info_to_pb(update_info)),
                    compat: Some(pb::PluginCompat {
                        compatible: pkg.incompat.is_none(),
                        reason: pkg.incompat.clone().unwrap_or_default(),
                    }),
                });
            }
            Res::PluginList(pb::PluginListResponse {
                plugins,
                inactive_system,
                inactive_user,
                supported_entry_versions: crate::plugin::source::SUPPORTED_ENTRY_VERSIONS.to_vec(),
                spawn_version: crate::wallframe::renderer_manager::SPAWN_VERSION,
            })
        }

        Req::PluginDelete(r) => {
            let plugin_id = crate::application::delete_plugin(state, r.plugin_id.clone()).await?;
            Res::PluginDelete(pb::PluginDeleteResponse {
                plugin_id,
                needs_restart: true,
            })
        }

        Req::PluginInspect(r) => {
            let zip_path = r.zip_path.clone();
            let (info, existing_user) = tokio::task::spawn_blocking(move || {
                let info = crate::plugin::installer::inspect_zip(&zip_path)?;
                let existing = crate::plugin::installer::inspect_user_plugin(&info.id)?;
                Ok::<_, Error>((info, existing))
            })
            .await
            .map_err(|e| Error::Internal(anyhow::anyhow!("plugin inspect join: {e}")))??;

            let active_existing = {
                let plugins = state.plugins.read().await;
                plugins.iter().find(|p| p.id == info.id).cloned()
            };
            let overwrite = existing_user.is_some();
            let existing_version = existing_user
                .as_ref()
                .map(|p| p.version.clone())
                .or_else(|| active_existing.as_ref().map(|p| p.version.clone()))
                .unwrap_or_default();
            let existing_name = existing_user
                .as_ref()
                .map(|p| p.name.clone())
                .or_else(|| active_existing.as_ref().map(|p| p.name.text().to_string()))
                .unwrap_or_default();
            let existing_system = if existing_user.is_some() {
                false
            } else {
                active_existing.as_ref().is_some_and(|p| p.system)
            };

            Res::PluginInspect(pb::PluginInspectResponse {
                plugin_id: info.id,
                name: info.name,
                version: info.version,
                has_source: info.has_source,
                renderers: info.renderers,
                overwrite,
                existing_version,
                existing_name,
                existing_system,
                update: info.update.unwrap_or_default(),
            })
        }

        Req::TagList(_) => {
            let tags = repo::list_tags(&state.db)
                .await?
                .into_iter()
                .map(|t| t.name)
                .collect();
            Res::TagList(pb::TagListResponse { tags })
        }

        Req::ContentRatingList(_) => {
            let ratings = repo::list_content_ratings(&state.db).await?;
            Res::ContentRatingList(pb::ContentRatingListResponse { ratings })
        }

        Req::WallpaperList(r) => {
            log::info!(
                "WallpaperList: page={} page_size={} wp_type={:?} filters={} search={:?}",
                r.page,
                r.page_size,
                r.wp_type,
                r.filters.len(),
                r.search_text
            );
            let selection = selection_from_request(&r)?;
            let result = application::wallpaper_query::query_wallpapers(
                &state.db,
                &selection,
                r.page,
                r.page_size,
            )
            .await?;
            let total = result.total;
            let entries = result
                .entries
                .iter()
                .map(|entry| {
                    entry_to_pb(
                        entry,
                        entry.tags.clone(),
                        String::new(),
                        String::new(),
                        None,
                        state.source_manager.entry_removal(entry),
                        state.source_manager.supports_item_unsubscribe(entry),
                    )
                })
                .collect();

            Res::WallpaperList(pb::WallpaperListResponse {
                wallpapers: entries,
                count: total,
            })
        }

        Req::WallpaperLookup(r) => {
            let mut seen = std::collections::HashSet::new();
            let item_ids = r
                .wallpaper_ids
                .into_iter()
                .filter_map(|id| id.parse::<i64>().ok())
                .filter(|id| seen.insert(*id))
                .collect::<Vec<_>>();
            let wallpapers = repo::get_entries_ordered(&state.db, &item_ids)
                .await?
                .into_iter()
                .map(|entry| {
                    let tags = entry.tags.clone();
                    entry_to_pb(
                        &entry,
                        tags,
                        String::new(),
                        String::new(),
                        None,
                        None,
                        false,
                    )
                })
                .collect();
            Res::WallpaperLookup(pb::WallpaperLookupResponse { wallpapers })
        }

        Req::RemoteWallpaperLookup(r) => {
            if r.source_id.trim().is_empty() || r.external_id.trim().is_empty() {
                return Err(Error::InvalidArgument(
                    "source_id and external_id are required".into(),
                ));
            }
            use application::InstalledRemoteWallpaper;
            let match_result = application::lookup_installed_remote_wallpaper(
                &state.db,
                &r.source_id,
                &r.external_id,
            )
            .await?;
            let (wallpaper, ambiguous) = match match_result {
                InstalledRemoteWallpaper::Found(entry) => (
                    Some(entry_to_pb(
                        &entry,
                        entry.tags.clone(),
                        String::new(),
                        String::new(),
                        None,
                        None,
                        false,
                    )),
                    false,
                ),
                InstalledRemoteWallpaper::Missing => (None, false),
                InstalledRemoteWallpaper::Ambiguous => (None, true),
            };
            Res::RemoteWallpaperLookup(pb::RemoteWallpaperLookupResponse {
                wallpaper,
                ambiguous,
            })
        }

        Req::WallpaperGet(r) => {
            let entry = match r.wallpaper_id.parse::<i64>() {
                Ok(iid) => repo::get_entry(&state.db, iid).await?,
                Err(_) => None,
            };
            let entry = entry.ok_or_else(|| Error::WallpaperNotFound(r.wallpaper_id.clone()))?;
            let tags = entry.tags.clone();
            // Source plugin owns the property schema; empty string means
            // the plugin exposes no properties for this item.
            let schema = state
                .source_manager
                .call_properties(&entry.plugin_name, &entry)
                .await
                .ok()
                .flatten()
                .map(|schema| dedupe_predefined_schema(&schema))
                .unwrap_or_default();
            let removal = state.source_manager.entry_removal(&entry);
            let supports_item_unsubscribe = state.source_manager.supports_item_unsubscribe(&entry);
            let overrides = repo::get_user_property_overrides_raw(&state.db, entry.item_id)
                .await?
                .unwrap_or_default();
            let layout_override =
                repo::get_wallpaper_layout_override_with_legacy(&state.db, entry.item_id).await?;

            Res::WallpaperGet(pb::WallpaperGetResponse {
                entry: Some(entry_to_pb(
                    &entry,
                    tags,
                    schema,
                    overrides,
                    layout_override,
                    removal,
                    supports_item_unsubscribe,
                )),
            })
        }

        Req::WallpaperRemove(r) => {
            let mut wallpaper_ids = Vec::new();
            if !r.wallpaper_id.trim().is_empty() {
                wallpaper_ids.push(r.wallpaper_id);
            }
            wallpaper_ids.extend(
                r.wallpaper_ids
                    .into_iter()
                    .filter(|id| !id.trim().is_empty()),
            );
            wallpaper_ids.sort();
            wallpaper_ids.dedup();
            if wallpaper_ids.is_empty() {
                return Err(Error::InvalidArgument("wallpaper_id is required".into()));
            }

            let mut response = pb::WallpaperRemoveResponse::default();
            let mut first_error = None;
            for wallpaper_id in wallpaper_ids {
                let result = async {
                    let entry = match wallpaper_id.parse::<i64>() {
                        Ok(iid) => repo::get_entry(&state.db, iid).await?,
                        Err(_) => None,
                    }
                    .ok_or_else(|| Error::WallpaperNotFound(wallpaper_id))?;
                    if state.source_manager.entry_removal(&entry).is_none() {
                        return Err(Error::SourceItemRemoveUnsupported(entry.plugin_name));
                    }
                    application::remove_wallpaper_entry_files_and_db(state, &entry).await?;
                    Ok(())
                }
                .await;
                match result {
                    Ok(()) => response.removed_count += 1,
                    Err(error) => {
                        response.failed_count += 1;
                        first_error.get_or_insert(error);
                    }
                }
            }
            if response.removed_count > 0 {
                application::notify_wallpaper_db_changed(state, 0).await;
            }
            if let Some(error) = first_error {
                if response.removed_count == 0 {
                    return Err(error);
                }
                response.error = error.to_string();
            }
            Res::WallpaperRemove(response)
        }

        Req::WallpaperUnsubscribe(r) => {
            let entry = match r.wallpaper_id.parse::<i64>() {
                Ok(iid) => repo::get_entry(&state.db, iid).await?,
                Err(_) => None,
            };
            let entry = entry.ok_or_else(|| Error::WallpaperNotFound(r.wallpaper_id.clone()))?;
            if !state.source_manager.supports_item_unsubscribe(&entry) {
                return Err(Error::SourceItemUnsubscribeUnsupported(entry.plugin_name));
            }
            let external_id = entry
                .external_id
                .as_deref()
                .filter(|id| !id.is_empty())
                .ok_or_else(|| {
                    Error::SourceItemUnsubscribeUnsupported(entry.plugin_name.clone())
                })?;
            state
                .source_manager
                .set_subscription(&entry.plugin_name, external_id, false)
                .await?;
            Res::WallpaperUnsubscribe(pb::WallpaperUnsubscribeResponse {})
        }

        Req::WallpaperHide(r) => {
            let mut wallpaper_ids = Vec::new();
            if !r.wallpaper_id.trim().is_empty() {
                wallpaper_ids.push(r.wallpaper_id);
            }
            wallpaper_ids.extend(
                r.wallpaper_ids
                    .into_iter()
                    .filter(|id| !id.trim().is_empty()),
            );
            if wallpaper_ids.is_empty() {
                return Err(Error::InvalidArgument("wallpaper_id is required".into()));
            }

            let mut item_ids = Vec::with_capacity(wallpaper_ids.len());
            for wallpaper_id in &wallpaper_ids {
                let item_id = wallpaper_id
                    .parse::<i64>()
                    .map_err(|_| Error::WallpaperNotFound(wallpaper_id.clone()))?;
                item_ids.push(item_id);
            }
            let changed = repo::set_items_hidden(&state.db, &item_ids, r.hidden).await?;
            let updated_count = changed.len() as u32;
            if !changed.is_empty() {
                state.events.publish(GlobalEvent::WallpaperHiddenChanged {
                    wallpaper_ids: changed.into_iter().map(|id| id.to_string()).collect(),
                    hidden: r.hidden,
                });
            }
            Res::WallpaperHide(pb::WallpaperHideResponse { updated_count })
        }

        Req::WallpaperPropertySet(r) => {
            let _mutation = state.wallpaper_property_mutation.lock().await;
            let entry = match r.wallpaper_id.parse::<i64>() {
                Ok(iid) => repo::get_entry(&state.db, iid).await?,
                Err(_) => None,
            };
            let entry = entry.ok_or_else(|| Error::WallpaperNotFound(r.wallpaper_id.clone()))?;
            use pb::wallpaper_property_set_request::Operation;
            let value = match r.operation {
                Some(Operation::Value(value)) => Some(value),
                // Older clients encoded an empty reset value as no field.
                Some(Operation::Reset(_)) | None => None,
            };
            repo::set_user_property_override(&state.db, entry.item_id, &r.key, value.as_deref())
                .await?;
            let wallpaper_id = entry.item_id.to_string();
            let persist_tag = format!("item={}", entry.item_id);
            let push_tag = if is_daemon_display_property_key(&r.key) {
                let retained_renderer_ids =
                    state.router.renderer_ids_by_wallpaper(&wallpaper_id).await;
                if retained_renderer_ids.is_empty() {
                    String::from("offline")
                } else {
                    let (_, wallpaper_layout_override) =
                        repo::get_wallpaper_render_properties(&state.db, entry.item_id).await?;
                    for renderer_id in &retained_renderer_ids {
                        state
                            .router
                            .update_renderer_assignment_layout(
                                renderer_id,
                                wallpaper_layout_override,
                            )
                            .await;
                    }
                    format!("display-layout={}", retained_renderer_ids.join(","))
                }
            } else {
                let key = canonical_user_property_key(&r.key).to_string();
                application::wallpaper_properties::push_changes(
                    state,
                    &entry,
                    &[(key, value.clone())],
                )
                .await?;
                String::from("renderer properties")
            };
            let operation = value.as_deref().unwrap_or("<reset>");
            log::debug!(
                "WallpaperPropertySet: {}={} on {} persist={} push={}",
                r.key,
                operation,
                r.wallpaper_id,
                persist_tag,
                push_tag
            );
            Res::WallpaperPropertySet(pb::WallpaperPropertySetResponse {})
        }

        Req::WallpaperPreset(r) => {
            use pb::wallpaper_preset_request::Operation;
            let operation = r.operation.ok_or_else(|| {
                Error::InvalidArgument("missing wallpaper preset operation".into())
            })?;
            let item_id = r
                .wallpaper_id
                .parse::<i64>()
                .map_err(|_| Error::WallpaperNotFound(r.wallpaper_id.clone()))?;
            let _mutation = if matches!(operation, Operation::List(_)) {
                None
            } else {
                Some(state.wallpaper_property_mutation.lock().await)
            };
            let mut renderer_update_failed = false;
            let mut confirmation_required = false;
            match operation {
                Operation::List(_) => {}
                Operation::SaveName(name) => {
                    repo::create_wallpaper_preset(&state.db, item_id, &name).await?;
                }
                Operation::UpdateId(id) => {
                    repo::update_wallpaper_preset(&state.db, item_id, id).await?;
                }
                Operation::Rename(rename) => {
                    repo::rename_wallpaper_preset(
                        &state.db,
                        item_id,
                        rename.preset_id,
                        &rename.name,
                    )
                    .await?;
                }
                Operation::DeleteId(id) => {
                    repo::delete_wallpaper_preset(&state.db, item_id, id).await?;
                }
                Operation::ApplyId(id) => {
                    let entry = repo::get_entry(&state.db, item_id)
                        .await?
                        .ok_or_else(|| Error::WallpaperNotFound(r.wallpaper_id.clone()))?;
                    let change = repo::apply_wallpaper_preset(
                        &state.db,
                        item_id,
                        id,
                        r.protect_unsaved_values,
                    )
                    .await?;
                    if let Some(change) = change {
                        let changes = application::wallpaper_properties::override_changes(
                            &change.before,
                            &change.after,
                        );
                        renderer_update_failed = application::wallpaper_properties::push_changes(
                            state, &entry, &changes,
                        )
                        .await
                        .is_err();
                    } else {
                        confirmation_required = true;
                    }
                }
            }
            let presets = repo::list_wallpaper_presets(&state.db, item_id)
                .await?
                .into_iter()
                .map(|preset| pb::WallpaperPreset {
                    id: preset.id,
                    name: preset.name,
                })
                .collect();
            Res::WallpaperPreset(pb::WallpaperPresetResponse {
                presets,
                renderer_update_failed,
                confirmation_required,
            })
        }

        Req::WallpaperLayoutSet(r) => {
            let _mutation = state.wallpaper_property_mutation.lock().await;
            let entry = match r.wallpaper_id.parse::<i64>() {
                Ok(iid) => repo::get_entry(&state.db, iid).await?,
                Err(_) => None,
            };
            let entry = entry.ok_or_else(|| Error::WallpaperNotFound(r.wallpaper_id.clone()))?;
            let layout = if r.clear {
                None
            } else {
                let Some(layout) = r.layout.as_ref() else {
                    return Err(Error::InvalidArgument(
                        "wallpaper_layout_set requires layout unless clear=true".to_string(),
                    ));
                };
                let mut resolved = resolved_layout_from_pb(layout);
                if flip_from_pb(layout.flip).is_none() {
                    resolved.flip =
                        repo::get_wallpaper_layout_override_with_legacy(&state.db, entry.item_id)
                            .await?
                            .and_then(|existing| existing.flip)
                            .unwrap_or_default();
                }
                Some(resolved)
            };
            repo::set_wallpaper_layout_override(&state.db, entry.item_id, layout).await?;

            let override_layout = layout
                .map(WallpaperLayoutOverride::from_resolved)
                .unwrap_or_default();
            let wallpaper_id = entry.item_id.to_string();
            for renderer_id in state.router.renderer_ids_by_wallpaper(&wallpaper_id).await {
                state
                    .router
                    .update_renderer_assignment_layout(&renderer_id, override_layout)
                    .await;
            }

            let layout_override = layout.map(WallpaperLayoutOverride::from_resolved);
            let removal = state.source_manager.entry_removal(&entry);
            let supports_item_unsubscribe = state.source_manager.supports_item_unsubscribe(&entry);
            Res::WallpaperLayoutSet(pb::WallpaperLayoutSetResponse {
                entry: Some(entry_to_pb(
                    &entry,
                    entry.tags.clone(),
                    String::new(),
                    String::new(),
                    layout_override,
                    removal,
                    supports_item_unsubscribe,
                )),
            })
        }

        Req::WallpaperScan(_) => {
            // Fire-and-forget: kick the rescan onto the TaskManager and
            // return immediately; completion arrives via server events.
            let scan_state = state.clone();
            state
                .tasks
                .spawn_async(tasks::TaskKind::Generic, "scan/refresh", async move {
                    application::refresh_sources(&scan_state)
                        .await
                        .map(|_| ())
                        .map_err(anyhow::Error::from)
                });
            Res::WallpaperScan(pb::WallpaperScanResponse { count: 0 })
        }

        Req::SourceList(_) => {
            let plugins = state.source_plugins.read().await;
            let sources = plugins
                .iter()
                .cloned()
                .map(|p| pb::SourcePluginInfo {
                    name: p.name,
                    types: p.types,
                    version: p.version,
                    library_label: p.library_label.text().to_string(),
                    library_hint: p.library_hint.text().to_string(),
                    plugin_id: p.plugin_id,
                    settings: p
                        .settings
                        .iter()
                        .map(crate::control_proto::source_setting_to_proto)
                        .collect(),
                    library_settings: p
                        .library_settings
                        .iter()
                        .map(crate::control_proto::source_setting_to_proto)
                        .collect(),
                    library_label_text: crate::control_proto::plugin_message_to_proto(
                        &p.library_label,
                    ),
                    library_hint_text: crate::control_proto::plugin_message_to_proto(
                        &p.library_hint,
                    ),
                })
                .collect();
            Res::SourceList(pb::SourceListResponse { sources })
        }

        Req::PluginTranslationList(_) => {
            let translations = state.plugin_translations.read().await;
            Res::PluginTranslationList(pb::PluginTranslationListResponse {
                generation: translations.generation,
                documents: translations
                    .documents
                    .iter()
                    .map(|document| pb::PluginTranslationDocument {
                        plugin_id: document.plugin_id.clone(),
                        locale: document.locale.clone(),
                        po: document.po.clone(),
                    })
                    .collect(),
            })
        }

        Req::DisplayList(_) => {
            let snap = state.router.snapshot_displays().await;
            let displays = snap
                .into_iter()
                .map(|d| display_snapshot_to_pb(d, &state.settings))
                .collect();
            Res::DisplayList(pb::DisplayListResponse { displays })
        }

        Req::GpuList(_) => {
            let gpus = state
                .system_info
                .gpus()
                .iter()
                .map(gpu_info_to_pb)
                .collect();
            Res::GpuList(pb::GpuListResponse { gpus })
        }

        Req::AudioOutputList(_) => {
            let listed = tokio::task::spawn_blocking(crate::system::audio::list_sinks)
                .await
                .map_err(|e| Error::Internal(anyhow::anyhow!("audio output list join: {e}")))?;
            // No reachable sound server is not a request failure: the UI
            // still offers the default device, so report it in the payload.
            Res::AudioOutputList(match listed {
                Ok(sinks) => pb::AudioOutputListResponse {
                    outputs: sinks
                        .into_iter()
                        .map(|sink| pb::AudioOutput {
                            name: sink.name,
                            description: sink.description,
                            is_default: sink.is_default,
                        })
                        .collect(),
                    available: true,
                    error: String::new(),
                },
                Err(error) => pb::AudioOutputListResponse {
                    outputs: Vec::new(),
                    available: false,
                    error: error.to_string(),
                },
            })
        }

        Req::PlaybackStreamList(_) => {
            let ownership = state
                .renderer_manager
                .subscribe_process_ownership()
                .borrow()
                .clone();
            let listed = tokio::task::spawn_blocking(move || {
                crate::system::audio::list_external_playback_streams(&ownership)
            })
            .await
            .map_err(|e| Error::Internal(anyhow::anyhow!("playback stream list join: {e}")))?;
            Res::PlaybackStreamList(match listed {
                Ok(streams) => pb::PlaybackStreamListResponse {
                    streams: streams
                        .into_iter()
                        .map(|stream| pb::PlaybackStream {
                            application_id: stream.application_id,
                            application_name: stream.application_name,
                            process_binary: stream.process_binary,
                            node_name: stream.node_name,
                            media_name: stream.media_name,
                        })
                        .collect(),
                    available: true,
                    error: String::new(),
                },
                Err(error) => pb::PlaybackStreamListResponse {
                    error: error.to_string(),
                    ..Default::default()
                },
            })
        }

        Req::PluginInstall(r) => {
            let result =
                crate::application::install_plugin_archive(state, r.zip_path.clone()).await?;
            Res::PluginInstall(pb::PluginInstallResponse {
                plugin_id: result.plugin_id,
                needs_restart: result.needs_restart,
            })
        }

        Req::PluginUpdateCheck(r) => {
            let plugin_id = (!r.plugin_id.is_empty()).then_some(r.plugin_id);
            let submission =
                crate::application::spawn_plugin_update_check(state, plugin_id.clone());
            let updates = crate::application::plugin_update_snapshots(state, plugin_id.as_deref())
                .await
                .into_iter()
                .map(plugin_update_info_to_pb)
                .collect();
            Res::PluginUpdateCheck(pb::PluginUpdateCheckResponse {
                updates,
                query_id: submission.query_id,
            })
        }

        Req::PluginCatalog(_) => {
            let (plugins, error) = match crate::plugin::catalog::fetch().await {
                Ok((entries, error)) => {
                    let installed = state.plugins.read().await;
                    let plugins = entries
                        .into_iter()
                        .map(|entry| pb::PluginCatalogEntry {
                            id: entry.id.clone(),
                            name: entry.name,
                            types: entry.types,
                            installed: installed.iter().any(|pkg| pkg.id == entry.id),
                        })
                        .collect();
                    (plugins, error)
                }
                Err(error) => (Vec::new(), error),
            };
            Res::PluginCatalog(pb::PluginCatalogResponse { plugins, error })
        }

        Req::PluginCatalogInstall(r) => {
            let submission = crate::application::spawn_plugin_catalog_install(state, r.plugin_id)?;
            Res::PluginCatalogInstall(pb::PluginCatalogInstallResponse {
                query_id: submission.query_id,
            })
        }

        Req::PluginUpdateInstall(r) => {
            let submission = crate::application::spawn_plugin_update_install(state, r.plugin_id)?;
            Res::PluginUpdateInstall(pb::PluginUpdateInstallResponse {
                query_id: submission.query_id,
            })
        }

        Req::DisplayLayoutSet(r) => {
            let new_fillmode = if r.clear_fillmode {
                None
            } else {
                r.r#override
                    .as_ref()
                    .filter(|o| o.fillmode_set)
                    .and_then(|o| fillmode_from_pb(o.fillmode))
            };
            let new_align = if r.clear_align {
                None
            } else {
                r.r#override
                    .as_ref()
                    .filter(|o| o.align_set)
                    .and_then(|o| align_from_pb(o.align))
            };
            let new_location = if r.clear_location || r.clear_align {
                None
            } else {
                r.r#override
                    .as_ref()
                    .filter(|o| o.location_set)
                    .map(|o| location_from_pb(o.location_x, o.location_y))
                    .or_else(|| {
                        new_align.map(crate::wallframe::display::layout::Location::from_align)
                    })
            };
            let new_rotation = if r.clear_rotation {
                None
            } else {
                r.r#override
                    .as_ref()
                    .filter(|o| o.rotation_set)
                    .and_then(|o| rotation_from_pb(o.rotation))
            };
            let target_id = state
                .router
                .set_display_layout(
                    (r.display_id != 0).then_some(r.display_id),
                    r.name.clone(),
                    new_fillmode,
                    new_location,
                    new_align,
                    new_rotation,
                    r.clear_fillmode,
                    r.clear_align || r.clear_location,
                    r.clear_rotation,
                    r.r#override
                        .as_ref()
                        .filter(|o| o.flip_set)
                        .and_then(|o| flip_from_pb(o.flip)),
                    r.clear_flip,
                )
                .await;
            let display = match target_id {
                Some(id) => state
                    .router
                    .snapshot_display(id)
                    .await
                    .map(|d| display_snapshot_to_pb(d, &state.settings)),
                None => None,
            };
            Res::DisplayLayoutSet(pb::DisplayLayoutSetResponse { display })
        }

        Req::CanvasList(_) => {
            let snapshot = state.router.snapshot_canvases().await;
            Res::CanvasList(pb::CanvasListResponse {
                canvases: snapshot
                    .canvases
                    .into_iter()
                    .map(canvas_snapshot_to_pb)
                    .collect(),
                revision: snapshot.revision,
            })
        }

        Req::CanvasCreate(r) => {
            let layout = canvas_layout_from_pb(r.layout_override.as_ref());
            let receipt = state
                .router
                .create_canvas_config(crate::settings::CanvasDraft {
                    name: r.name,
                    members: canvas_members_from_pb(r.members)?,
                    layout: (!layout.is_empty()).then_some(layout),
                })
                .await?;
            if let Err(error) = application::reconcile_presentation_configs(
                state,
                &receipt.affected_display_keys,
                &[receipt.canvas_id.clone()],
            )
            .await
            {
                log::warn!(
                    "canvas {} runtime reconciliation failed: {error}",
                    receipt.canvas_id
                );
            }
            state
                .router
                .canvas_configs_changed([receipt.canvas_id.clone()])
                .await;
            let canvas = state
                .router
                .snapshot_canvases()
                .await
                .canvases
                .into_iter()
                .find(|canvas| canvas.id == receipt.canvas_id)
                .map(canvas_snapshot_to_pb);
            Res::CanvasCreate(pb::CanvasCreateResponse {
                canvas,
                revision: receipt.revision,
            })
        }

        Req::CanvasUpdate(r) => {
            let receipt = state
                .router
                .update_canvas_config(
                    &r.canvas_id,
                    r.expected_revision,
                    crate::settings::CanvasDraft {
                        name: r.name,
                        members: canvas_members_from_pb(r.members)?,
                        layout: None,
                    },
                )
                .await?;
            let membership_changed = receipt.previous.as_ref().is_some_and(|previous| {
                previous
                    .members
                    .keys()
                    .collect::<std::collections::HashSet<_>>()
                    != receipt
                        .canvas
                        .members
                        .keys()
                        .collect::<std::collections::HashSet<_>>()
            });
            if membership_changed {
                if let Err(error) = application::reconcile_presentation_configs(
                    state,
                    &receipt.affected_display_keys,
                    &[receipt.canvas_id.clone()],
                )
                .await
                {
                    log::warn!(
                        "canvas {} runtime reconciliation failed: {error}",
                        receipt.canvas_id
                    );
                }
            }
            state
                .router
                .canvas_configs_changed([receipt.canvas_id.clone()])
                .await;
            let canvas = state
                .router
                .snapshot_canvases()
                .await
                .canvases
                .into_iter()
                .find(|canvas| canvas.id == receipt.canvas_id)
                .map(canvas_snapshot_to_pb);
            Res::CanvasUpdate(pb::CanvasUpdateResponse {
                canvas,
                revision: receipt.revision,
            })
        }

        Req::CanvasMemberConfigure(r) => {
            let size = match r.size_change {
                Some(pb::canvas_member_configure_request::SizeChange::Width(width)) => {
                    Some(crate::settings::CanvasMemberSizeChange::Width(width))
                }
                Some(pb::canvas_member_configure_request::SizeChange::Height(height)) => {
                    Some(crate::settings::CanvasMemberSizeChange::Height(height))
                }
                Some(pb::canvas_member_configure_request::SizeChange::ResetSize(_)) => {
                    Some(crate::settings::CanvasMemberSizeChange::Reset)
                }
                None => None,
            };
            let receipt = state
                .router
                .configure_canvas_member_config(
                    &r.canvas_id,
                    r.expected_revision,
                    &r.settings_key,
                    crate::settings::CanvasMemberConfig {
                        size,
                        aspect_locked: r.aspect_locked_set.then_some(r.aspect_locked),
                    },
                )
                .await?;
            state
                .router
                .canvas_configs_changed([receipt.canvas_id.clone()])
                .await;
            let canvas = state
                .router
                .snapshot_canvases()
                .await
                .canvases
                .into_iter()
                .find(|canvas| canvas.id == receipt.canvas_id)
                .map(canvas_snapshot_to_pb);
            Res::CanvasMemberConfigure(pb::CanvasMemberConfigureResponse {
                canvas,
                revision: receipt.revision,
            })
        }

        Req::CanvasLayoutSet(r) => {
            let new_fillmode = if r.clear_fillmode {
                None
            } else {
                r.r#override
                    .as_ref()
                    .filter(|layout| layout.fillmode_set)
                    .and_then(|layout| fillmode_from_pb(layout.fillmode))
            };
            let new_location = if r.clear_location {
                None
            } else {
                r.r#override
                    .as_ref()
                    .filter(|layout| layout.location_set)
                    .map(|layout| location_from_pb(layout.location_x, layout.location_y))
            };
            let new_rotation = if r.clear_rotation {
                None
            } else {
                r.r#override
                    .as_ref()
                    .filter(|layout| layout.rotation_set)
                    .and_then(|layout| rotation_from_pb(layout.rotation))
            };
            state
                .router
                .set_canvas_layout(
                    &r.canvas_id,
                    new_fillmode,
                    new_location,
                    new_rotation,
                    r.clear_fillmode,
                    r.clear_location,
                    r.clear_rotation,
                    r.r#override
                        .as_ref()
                        .filter(|o| o.flip_set)
                        .and_then(|o| flip_from_pb(o.flip)),
                    r.clear_flip,
                )
                .await?;
            let canvas = state
                .router
                .snapshot_canvases()
                .await
                .canvases
                .into_iter()
                .find(|canvas| canvas.id == r.canvas_id)
                .map(canvas_snapshot_to_pb);
            Res::CanvasLayoutSet(pb::CanvasLayoutSetResponse { canvas })
        }

        Req::CanvasDelete(r) => {
            let receipt = state
                .settings
                .delete_canvas(&r.canvas_id, r.expected_revision)?;
            let canvas_id = receipt.canvas_id;
            if let Err(error) = application::reconcile_presentation_configs(
                state,
                &receipt.affected_display_keys,
                &[canvas_id.clone()],
            )
            .await
            {
                log::warn!("canvas {canvas_id} deletion reconciliation failed: {error}");
            }
            state.router.canvas_configs_changed([canvas_id]).await;
            Res::CanvasDelete(pb::Empty {})
        }

        Req::DisplayPauseSet(r) => {
            let display = state
                .router
                .set_display_paused(r.display_id, r.paused)
                .await?;
            Res::DisplayPauseSet(pb::DisplayPauseSetResponse {
                display: Some(display_snapshot_to_pb(display, &state.settings)),
            })
        }

        Req::DisplayRename(r) => {
            let new_alias = if r.clear || r.alias.trim().is_empty() {
                None
            } else {
                Some(r.alias.clone())
            };
            let target_id = state
                .router
                .set_display_alias(
                    (r.display_id != 0).then_some(r.display_id),
                    r.name.clone(),
                    new_alias,
                    r.clear,
                )
                .await;
            let display = match target_id {
                Some(id) => state
                    .router
                    .snapshot_display(id)
                    .await
                    .map(|d| display_snapshot_to_pb(d, &state.settings)),
                None => None,
            };
            Res::DisplayRename(pb::DisplayRenameResponse { display })
        }

        Req::RemoteAvailability(r) => {
            let sources = state.source_manager.discover_sources_with_status().await?;
            let browser_helpers = state
                .browser_login
                .helpers
                .availability(r.refresh_browser_helpers)
                .await
                .into_iter()
                .map(|(definition, availability)| pb::BrowserHelperInfo {
                    id: definition.id,
                    label: definition.label.text().to_owned(),
                    label_text: crate::control_proto::plugin_message_to_proto(&definition.label),
                    plugin_id: definition.plugin_id,
                    available: availability.available,
                    error: availability.error,
                })
                .collect();
            let default_source_id = sources
                .first()
                .map(|s| s.plugin_id.clone())
                .unwrap_or_default();
            Res::RemoteAvailability(pb::RemoteAvailabilityResponse {
                sources: sources
                    .into_iter()
                    .map(|s| {
                        let tags = s
                            .filters
                            .iter()
                            .flat_map(|filter| {
                                filter.options.iter().map(|option| option.value.clone())
                            })
                            .collect();
                        let settings = s
                            .settings
                            .iter()
                            .map(crate::control_proto::source_setting_to_proto)
                            .collect();
                        let actions = s
                            .actions
                            .iter()
                            .map(crate::control_proto::source_action_to_proto)
                            .collect();
                        let status = s
                            .status
                            .iter()
                            .map(crate::control_proto::source_status_to_proto)
                            .collect();
                        let remote_capability = match s.remote_capability {
                            Some(crate::plugin::source::RemoteCapability::Download) => {
                                pb::RemoteCapability::Download
                            }
                            Some(crate::plugin::source::RemoteCapability::Subscription) => {
                                pb::RemoteCapability::Subscription
                            }
                            None => pb::RemoteCapability::Unspecified,
                        };
                        let content_dir = if remote_capability == pb::RemoteCapability::Download {
                            remote_content_dir(&s.plugin_id)
                                .to_string_lossy()
                                .to_string()
                        } else {
                            String::new()
                        };
                        pb::RemoteSourceInfo {
                            id: s.plugin_id,
                            name: s.name,
                            supports_search: s.supports_search,
                            artist_options: s.artists.map(|options| pb::RemoteArtistOptions {
                                search_text: options.search_text,
                                sorts: options
                                    .sorts
                                    .into_iter()
                                    .map(crate::control_proto::discover_sort_to_proto)
                                    .collect(),
                            }),
                            pagination: match s.pagination {
                                crate::plugin::source::DiscoverPagination::Page => {
                                    pb::RemotePagination::Page as i32
                                }
                                crate::plugin::source::DiscoverPagination::Cursor => {
                                    pb::RemotePagination::Cursor as i32
                                }
                            },
                            sorts: s
                                .sorts
                                .into_iter()
                                .map(crate::control_proto::discover_sort_to_proto)
                                .collect(),
                            tags,
                            content_dir,
                            owner_plugin_id: s.owner_plugin_id,
                            settings,
                            display_name: s.display_name.text().to_string(),
                            actions,
                            status,
                            remote_capability: remote_capability as i32,
                            remote_hint: s.remote_hint.text().to_string(),
                            avatar_url: s.avatar_url,
                            badges: s
                                .badges
                                .into_iter()
                                .map(|badge| pb::RemoteBadgeDef {
                                    id: badge.id,
                                    label: badge.label.text().to_string(),
                                    label_text: crate::control_proto::plugin_message_to_proto(
                                        &badge.label,
                                    ),
                                })
                                .collect(),
                            filters: s
                                .filters
                                .into_iter()
                                .map(|filter| pb::RemoteFilterDef {
                                    id: filter.id,
                                    title: filter.title.text().to_string(),
                                    r#type: match filter.ty {
                                        crate::plugin::source::DiscoverFilterType::Select => {
                                            pb::RemoteFilterType::Select as i32
                                        }
                                        crate::plugin::source::DiscoverFilterType::MultiSelect => {
                                            pb::RemoteFilterType::MultiSelect as i32
                                        }
                                        crate::plugin::source::DiscoverFilterType::Toggle => {
                                            pb::RemoteFilterType::Toggle as i32
                                        }
                                    },
                                    options: filter
                                        .options
                                        .into_iter()
                                        .map(|option| pb::RemoteFilterOption {
                                            value: option.value,
                                            label: option.label.text().to_string(),
                                            label_text:
                                                crate::control_proto::plugin_message_to_proto(
                                                    &option.label,
                                                ),
                                        })
                                        .collect(),
                                    description: filter.description.text().to_string(),
                                    confirmation: filter.confirmation.text().to_string(),
                                    match_modes: filter.match_modes,
                                    default_match_mode: filter.default_match_mode,
                                    supports_exclusion: filter.supports_exclusion,
                                    title_text: crate::control_proto::plugin_message_to_proto(
                                        &filter.title,
                                    ),
                                    description_text: crate::control_proto::plugin_message_to_proto(
                                        &filter.description,
                                    ),
                                    confirmation_text:
                                        crate::control_proto::plugin_message_to_proto(
                                            &filter.confirmation,
                                        ),
                                })
                                .collect(),
                            display_name_text: crate::control_proto::plugin_message_to_proto(
                                &s.display_name,
                            ),
                            remote_hint_text: crate::control_proto::plugin_message_to_proto(
                                &s.remote_hint,
                            ),
                            download_action: Some(pb::DownloadAction {
                                enabled: s.download_action.enabled,
                                label: s.download_action.label.text().to_string(),
                                tooltip: s.download_action.tooltip.text().to_string(),
                                label_text: crate::control_proto::plugin_message_to_proto(
                                    &s.download_action.label,
                                ),
                                tooltip_text: crate::control_proto::plugin_message_to_proto(
                                    &s.download_action.tooltip,
                                ),
                            }),
                        }
                    })
                    .collect(),
                default_source_id,
                browser_helpers,
                default_browser_helper_id: crate::plugin::web_helper_registry::DEFAULT_HELPER_ID
                    .into(),
            })
        }

        Req::RemoteSearch(r) => {
            let source_id = match application::resolve_remote_source_id(state, &r.source_id).await {
                Ok(v) => v,
                Err(e) => {
                    return Ok(Res::RemoteSearch(pb::RemoteSearchResponse {
                        items: Vec::new(),
                        has_more: false,
                        next_cursor: String::new(),
                        error: query_error("remote search", e),
                    }));
                }
            };
            let sort_key = if r.sort_key.trim().is_empty() {
                state
                    .source_manager
                    .discover_sources()?
                    .into_iter()
                    .find(|s| s.plugin_id == source_id)
                    .and_then(|s| {
                        if r.artist_id.is_empty() {
                            s.sorts.into_iter().next()
                        } else {
                            s.artists
                                .and_then(|options| options.sorts.into_iter().next())
                        }
                    })
                    .map(|s| s.key)
                    .unwrap_or_default()
            } else {
                r.sort_key.clone()
            };
            let result = state
                .source_manager
                .call_discover_for_artist(
                    &source_id,
                    &r.query,
                    &sort_key,
                    r.page,
                    &r.required_tags,
                    &r.cursor,
                    &r.filter_match_modes,
                    &r.excluded_tags,
                    &r.artist_id,
                )
                .await;
            match result {
                Ok(result) => {
                    let downloaded_capability = state
                        .source_manager
                        .discover_sources()?
                        .into_iter()
                        .find(|source| source.plugin_id == source_id)
                        .and_then(|source| source.remote_capability)
                        == Some(crate::plugin::source::RemoteCapability::Download);
                    let mut items = Vec::with_capacity(result.items.len());
                    for item in result.items {
                        let downloaded = if downloaded_capability {
                            repo::has_item_by_plugin_external_id(&state.db, &source_id, &item.id)
                                .await?
                        } else {
                            false
                        };
                        items.push(pb::RemoteItem {
                            id: item.id,
                            title: item.title,
                            preview_url: item.preview_url,
                            preview_headers: item.preview_headers,
                            author: item.author,
                            author_avatar_url: item.author_avatar_url,
                            author_avatar_headers: item.author_avatar_headers,
                            downloaded,
                            source_id: source_id.clone(),
                            wp_type: item.wp_type,
                            width: item.width,
                            height: item.height,
                            badges: item
                                .badges
                                .into_iter()
                                .map(|badge| pb::RemoteBadge {
                                    id: badge.id,
                                    text: badge.text,
                                })
                                .collect(),
                        });
                    }
                    Res::RemoteSearch(pb::RemoteSearchResponse {
                        items,
                        has_more: result.has_more,
                        next_cursor: result.next_cursor,
                        error: String::new(),
                    })
                }
                Err(e) => Res::RemoteSearch(pb::RemoteSearchResponse {
                    items: Vec::new(),
                    has_more: false,
                    next_cursor: String::new(),
                    error: query_error("remote search", e),
                }),
            }
        }

        Req::RemoteDownload(r) => {
            let source_id = match application::resolve_remote_source_id(state, &r.source_id).await {
                Ok(v) => v,
                Err(e) => {
                    return Ok(Res::RemoteDownload(pb::RemoteDownloadResponse {
                        accepted: false,
                        error: query_error("remote download", e),
                    }));
                }
            };
            if r.id.trim().is_empty() {
                return Ok(Res::RemoteDownload(pb::RemoteDownloadResponse {
                    accepted: false,
                    error: query_error("remote download", "remote id is empty"),
                }));
            }
            if application::remote_capability(state, &source_id)?
                != Some(crate::plugin::source::RemoteCapability::Download)
            {
                return Ok(Res::RemoteDownload(pb::RemoteDownloadResponse {
                    accepted: false,
                    error: query_error(
                        "remote download",
                        "remote source does not support downloads",
                    ),
                }));
            }
            let task_state = state.clone();
            let task_source_id = source_id.clone();
            let task_id = r.id.clone();
            state.tasks.spawn_async_once(
                tasks::TaskKind::Generic,
                format!("remote/download/{task_source_id}/{task_id}"),
                format!("remote/download {task_source_id}:{task_id}"),
                async move {
                    let result = application::download_remote(
                        task_state.clone(),
                        task_source_id.clone(),
                        task_id.clone(),
                    )
                    .await;
                    if let Err(e) = &result {
                        application::publish_remote_download_progress(
                            &task_state,
                            &task_source_id,
                            &task_id,
                            crate::events::RemoteDownloadState::Error,
                            e.to_string(),
                        );
                    }
                    result
                },
            );
            Res::RemoteDownload(pb::RemoteDownloadResponse {
                accepted: true,
                error: String::new(),
            })
        }

        Req::RemoteUninstall(r) => {
            let source_id = match application::resolve_remote_source_id(state, &r.source_id).await {
                Ok(v) => v,
                Err(e) => {
                    return Ok(Res::RemoteUninstall(pb::RemoteUninstallResponse {
                        removed: false,
                        error: query_error("remote remove", e),
                    }));
                }
            };
            if application::remote_capability(state, &source_id)?
                != Some(crate::plugin::source::RemoteCapability::Download)
            {
                return Ok(Res::RemoteUninstall(pb::RemoteUninstallResponse {
                    removed: false,
                    error: query_error(
                        "remote remove",
                        "remote source does not own downloaded content",
                    ),
                }));
            }
            let rows = repo::list_items_by_plugin_external_id(&state.db, &source_id, &r.id).await?;
            if rows.is_empty() {
                Res::RemoteUninstall(pb::RemoteUninstallResponse {
                    removed: false,
                    error: query_error("remote remove", "remote item is not downloaded"),
                })
            } else {
                for (item, lib) in rows {
                    let Some(mut entry) = repo::get_entry(&state.db, item.id).await? else {
                        continue;
                    };
                    if entry.library_root.is_empty() {
                        entry.library_root = lib.path;
                    }
                    application::remove_wallpaper_entry_files_and_db(state, &entry).await?;
                }
                application::notify_wallpaper_db_changed(state, 0).await;
                Res::RemoteUninstall(pb::RemoteUninstallResponse {
                    removed: true,
                    error: String::new(),
                })
            }
        }

        Req::RemoteDetails(r) => {
            let source_id = match application::resolve_remote_source_id(state, &r.source_id).await {
                Ok(v) => v,
                Err(e) => {
                    return Ok(Res::RemoteDetails(pb::RemoteDetailsResponse {
                        description: String::new(),
                        size: String::new(),
                        tags: Vec::new(),
                        error: query_error("remote details", e),
                        width: 0,
                        height: 0,
                        web_url: String::new(),
                        author: String::new(),
                        author_avatar_url: String::new(),
                        author_avatar_headers: Default::default(),
                        fields: Vec::new(),
                        author_url: String::new(),
                        author_id: String::new(),
                    }));
                }
            };
            let result = state.source_manager.call_details(&source_id, &r.id).await;
            match result {
                Ok(details) => Res::RemoteDetails(pb::RemoteDetailsResponse {
                    description: details.description,
                    size: details.size,
                    tags: details.tags,
                    error: String::new(),
                    width: details.width.unwrap_or(0),
                    height: details.height.unwrap_or(0),
                    web_url: details.web_url,
                    author: details.author,
                    author_avatar_url: details.author_avatar_url,
                    author_avatar_headers: details.author_avatar_headers,
                    author_url: details.author_url,
                    author_id: details.author_id,
                    fields: details
                        .fields
                        .into_iter()
                        .map(|field| pb::RemoteDetailField {
                            key: field.key,
                            label: field.label.text().to_string(),
                            label_text: crate::control_proto::plugin_message_to_proto(&field.label),
                            value: field.value,
                            url: field.url,
                        })
                        .collect(),
                }),
                Err(e) => Res::RemoteDetails(pb::RemoteDetailsResponse {
                    description: String::new(),
                    size: String::new(),
                    tags: Vec::new(),
                    error: query_error("remote details", e),
                    width: 0,
                    height: 0,
                    web_url: String::new(),
                    author: String::new(),
                    author_avatar_url: String::new(),
                    author_avatar_headers: Default::default(),
                    fields: Vec::new(),
                    author_url: String::new(),
                    author_id: String::new(),
                }),
            }
        }

        Req::WallpaperApply(r) => {
            use pb::wallpaper_apply_request::Wallpaper;
            let selector = match r.wallpaper.as_ref() {
                Some(Wallpaper::WallpaperId(id)) => repo::WallpaperSelector::Id(id.as_str()),
                Some(Wallpaper::ExternalId(id)) => repo::WallpaperSelector::ExternalId(id.as_str()),
                Some(Wallpaper::FilePath(path)) => repo::WallpaperSelector::FilePath(path.as_str()),
                None => {
                    return Err(Error::InvalidArgument(
                        "wallpaper selector is required".into(),
                    ))
                }
            };
            let targets = presentation_targets_from_pb(r.targets)?;
            let res = application::apply_wallpaper_selected(
                state,
                selector,
                application::ApplyRequest {
                    source: application::ApplySource::UserWallpaper,
                    targets: (!targets.is_empty()).then_some(targets),
                    renderer_name: (!r.renderer_name.is_empty()).then_some(r.renderer_name),
                    first_frame_timeout: Some(application::apply_first_frame_timeout()),
                    require_display: true,
                    sharing: application::RendererSharingPolicy::UseSettings,
                },
            )
            .await?;
            // Reset the rotator deadline so a manual apply gets the
            // full quiet window before the next auto tick.
            state.rotation.kick();

            Res::WallpaperApply(pb::WallpaperApplyResponse {
                renderer_id: res.renderer_id,
                wallpaper_id: res.entry.item_id.to_string(),
                wp_type: res.entry.wp_type,
                name: res.entry.name,
                deferred: res.activation == application::ApplyActivation::Deferred,
                stopped_playlists: res
                    .stopped_playlists
                    .into_iter()
                    .map(|playlist| pb::WallpaperApplyStoppedPlaylist {
                        playlist_id: playlist.id,
                        playlist_name: playlist.name,
                        display_ids: playlist.display_ids,
                        all_displays: playlist.all_displays,
                    })
                    .collect(),
                targets: res
                    .targets
                    .into_iter()
                    .map(|target| pb::PresentationTarget {
                        target: Some(match target {
                            application::ApplyTarget::Display(display_id) => {
                                pb::presentation_target::Target::DisplayId(display_id)
                            }
                            application::ApplyTarget::Canvas(canvas_id) => {
                                pb::presentation_target::Target::CanvasId(canvas_id)
                            }
                        }),
                    })
                    .collect(),
                display_ids: res.display_ids,
            })
        }

        Req::WallpaperApplyViaPortal(r) => {
            let res = crate::application::apply_wallpaper_via_portal(
                state,
                &r.wallpaper_id,
                application::ApplySource::UserWallpaper,
            )
            .await?;
            Res::WallpaperApplyViaPortal(pb::WallpaperApplyViaPortalResponse {
                wallpaper_id: res.wallpaper_id,
                uri: res.uri,
            })
        }

        Req::AutostartGet(_) => {
            let status = state.autostart.status(&state.settings);
            Res::AutostartGet(pb::AutostartGetResponse {
                enabled: status.enabled,
                supported: Some(status.supported),
                unavailable_reason: status.unavailable_reason,
            })
        }

        Req::AutostartSet(r) => Res::AutostartSet(pb::AutostartSetResponse {
            enabled: state
                .autostart
                .set_enabled(&state.settings, r.enabled)
                .await?,
        }),

        Req::PluginAction(r) => {
            use crate::plugin::source::SourceActionKind;
            match state.source_manager.action_kind(&r.plugin_id, &r.action_id) {
                Some(SourceActionKind::Invoke | SourceActionKind::Form) => {
                    match state
                        .source_manager
                        .invoke_action(&r.plugin_id, &r.action_id, &r.values)
                        .await
                    {
                        Ok(()) => {
                            state.events.publish(GlobalEvent::PluginStateChanged);
                            Res::PluginAction(pb::PluginActionResponse {
                                accepted: true,
                                error: String::new(),
                                session_id: String::new(),
                            })
                        }
                        Err(error) => Res::PluginAction(pb::PluginActionResponse {
                            accepted: false,
                            error: query_error("plugin action", error),
                            session_id: String::new(),
                        }),
                    }
                }
                Some(SourceActionKind::QrLogin) => {
                    match state.qr_login.start(&r.plugin_id, &r.action_id).await {
                        Ok(session_id) => Res::PluginAction(pb::PluginActionResponse {
                            accepted: true,
                            error: String::new(),
                            session_id,
                        }),
                        Err(error) => Res::PluginAction(pb::PluginActionResponse {
                            accepted: false,
                            error: query_error("plugin action", error),
                            session_id: String::new(),
                        }),
                    }
                }
                Some(SourceActionKind::BrowserLogin) => {
                    match state
                        .browser_login
                        .start(&r.plugin_id, &r.action_id, &r.browser_helper_id)
                        .await
                    {
                        Ok(session_id) => Res::PluginAction(pb::PluginActionResponse {
                            accepted: true,
                            error: String::new(),
                            session_id,
                        }),
                        Err(error) => Res::PluginAction(pb::PluginActionResponse {
                            accepted: false,
                            error: query_error("browser login", error),
                            session_id: String::new(),
                        }),
                    }
                }
                None => Res::PluginAction(pb::PluginActionResponse {
                    accepted: false,
                    error: query_error(
                        "plugin action",
                        format!("unknown action {}.{}", r.plugin_id, r.action_id),
                    ),
                    session_id: String::new(),
                }),
            }
        }

        Req::QrLoginCancel(r) => {
            let cancelled = state.qr_login.cancel(&r.session_id).await;
            Res::QrLoginCancel(pb::QrLoginCancelResponse { cancelled })
        }
        Req::BrowserLoginCancel(r) => {
            let cancelled = state.browser_login.cancel(&r.session_id).await;
            Res::BrowserLoginCancel(pb::BrowserLoginCancelResponse { cancelled })
        }

        Req::RemoteSettingsPatch(r) => {
            let source_id = application::resolve_remote_source_id(state, &r.source_id).await?;
            let values = state
                .source_manager
                .validate_remote_settings_patch(&source_id, r.values)?;
            if !values.is_empty() {
                state.settings.update(|settings| {
                    settings
                        .plugins
                        .entry(source_id)
                        .or_default()
                        .extend(values);
                });
                state.events.publish(GlobalEvent::SettingsChanged);
            }
            Res::RemoteSettingsPatch(pb::Empty {})
        }

        Req::SubscriptionStatus(r) => {
            let source_id = match application::resolve_remote_source_id(state, &r.source_id).await {
                Ok(source_id) => source_id,
                Err(error) => {
                    return Ok(Res::SubscriptionStatus(pb::SubscriptionStatusResponse {
                        items: Vec::new(),
                        error: query_error("subscription status", error),
                        error_text: None,
                    }));
                }
            };
            if r.item_ids.len() > 200 {
                return Ok(Res::SubscriptionStatus(pb::SubscriptionStatusResponse {
                    items: Vec::new(),
                    error: query_error(
                        "subscription status",
                        "subscription status accepts at most 200 item ids",
                    ),
                    error_text: None,
                }));
            }
            match state
                .source_manager
                .subscription_status(&source_id, &r.item_ids)
                .await
            {
                Ok(result) => Res::SubscriptionStatus(pb::SubscriptionStatusResponse {
                    items: result
                        .items
                        .into_iter()
                        .map(|item| pb::SubscriptionItemState {
                            id: item.id,
                            state: match item.state {
                                crate::plugin::source::SubscriptionState::Unknown => {
                                    pb::SubscriptionState::Unknown
                                }
                                crate::plugin::source::SubscriptionState::Unsubscribed => {
                                    pb::SubscriptionState::Unsubscribed
                                }
                                crate::plugin::source::SubscriptionState::Subscribed => {
                                    pb::SubscriptionState::Subscribed
                                }
                            } as i32,
                        })
                        .collect(),
                    error: result.error.text().to_string(),
                    error_text: crate::control_proto::plugin_message_to_proto(&result.error),
                }),
                Err(error) => Res::SubscriptionStatus(pb::SubscriptionStatusResponse {
                    items: Vec::new(),
                    error: query_error("subscription status", error),
                    error_text: None,
                }),
            }
        }

        Req::SubscriptionSet(r) => {
            let source_id = match application::resolve_remote_source_id(state, &r.source_id).await {
                Ok(source_id) => source_id,
                Err(error) => {
                    return Ok(Res::SubscriptionSet(pb::SubscriptionSetResponse {
                        accepted: false,
                        error: query_error("subscription update", error),
                        error_text: None,
                    }));
                }
            };
            if r.item_id.trim().is_empty() {
                return Ok(Res::SubscriptionSet(pb::SubscriptionSetResponse {
                    accepted: false,
                    error: query_error("subscription update", "subscription item id is empty"),
                    error_text: None,
                }));
            }
            match state
                .source_manager
                .set_subscription(&source_id, &r.item_id, r.subscribed)
                .await
            {
                Ok(result) => Res::SubscriptionSet(pb::SubscriptionSetResponse {
                    accepted: result.accepted,
                    error: result.error.text().to_string(),
                    error_text: crate::control_proto::plugin_message_to_proto(&result.error),
                }),
                Err(error) => Res::SubscriptionSet(pb::SubscriptionSetResponse {
                    accepted: false,
                    error: query_error("subscription update", error),
                    error_text: None,
                }),
            }
        }

        Req::SettingsGet(_) => {
            let snap = state.settings.snapshot();
            Res::SettingsGet(pb::SettingsGetResponse {
                global: Some(global_to_pb(&snap.global)),
                plugins: snap
                    .plugins
                    .into_iter()
                    .map(|(k, v)| (k, pb::PluginSettings { values: v }))
                    .collect(),
                log_dir: crate::logging::log_dir()
                    .map(|path| path.display().to_string())
                    .unwrap_or_default(),
                ww_log_active: crate::logging::ww_log_active(),
            })
        }

        Req::LogRead(_) => {
            let current = crate::logging::read_current_log().await?;
            Res::LogRead(pb::LogReadResponse {
                path: current.path.display().to_string(),
                content: current.content,
                truncated: current.truncated,
            })
        }

        Req::SettingsSet(r) => {
            // Full replace. Missing `global` falls back to current
            // values so callers can update only plugin settings.
            let mut new_plugins: std::collections::HashMap<
                String,
                std::collections::HashMap<String, String>,
            > = r.plugins.into_iter().map(|(k, v)| (k, v.values)).collect();

            // Schema validation up-front. Reject the entire RPC if any
            // declared key fails type, bounds, or choices.
            {
                let registry = state.renderer_manager.registry_snapshot();
                for (plugin_name, kv) in new_plugins.iter_mut() {
                    let Some(def) = registry
                        .all_renderers()
                        .into_iter()
                        .find(|d| &d.name == plugin_name)
                    else {
                        continue;
                    };
                    if def.settings.is_empty() {
                        continue;
                    }
                    for (k, v) in kv.iter_mut() {
                        let Some(schema) = def.settings.get(k) else {
                            continue;
                        };
                        let coerced =
                            crate::plugin::renderer_registry::coerce_and_validate(k, v, schema)
                                .map_err(|e| {
                                    Error::SettingsValidationFailed(format!("{plugin_name}.{e}"))
                                })?;
                        *v = coerced;
                    }
                }
            }

            let new_filters = filter_rules_from_pb(
                r.global
                    .as_ref()
                    .map(|global| global.wallpaper_filters.as_slice())
                    .unwrap_or_default(),
            )?;
            let new_auto_replay = r
                .global
                .as_ref()
                .and_then(|g| g.auto_replay.as_ref())
                .map(auto_replay_from_pb)
                .transpose()?;
            let new_playback_exclusions = r
                .global
                .as_ref()
                .and_then(|g| g.playback_exclusions.as_ref())
                .map(playback_exclusions_from_pb)
                .transpose()?;
            let new_library_ids = library_visibility_from_pb(
                r.global
                    .as_ref()
                    .and_then(|g| g.wallpaper_library_visibility.as_ref()),
            )?;
            let orientation_exclusions = r
                .global
                .as_ref()
                .and_then(|g| g.wallpaper_orientation_exclusions.as_ref())
                .map(orientation_exclusions_from_pb)
                .transpose()?;
            if let Some(output) = r
                .global
                .as_ref()
                .and_then(|g| g.renderer.as_ref())
                .and_then(|renderer| renderer.audio_output.as_deref())
            {
                crate::settings::validate_audio_output(output)
                    .map_err(Error::SettingsValidationFailed)?;
            }
            let previous_settings = state.settings.snapshot();
            let previous_filter = previous_settings.global.wallpaper_filter.clone();
            let prev_layout = previous_settings.global.layout.clone();
            let prev_auto_replay = previous_settings.global.auto_replay.clone();
            let prev_pause_effect = previous_settings.global.pause_effect;
            let prev_transition = previous_settings.global.transition;
            let prev_queue_mode = previous_settings.global.queue_mode.clone();
            let prev_rotation_secs = previous_settings.global.rotation_secs;
            let prev_hide_tray = previous_settings.global.hide_tray_icon;
            let prev_debug_logging = previous_settings.global.debug_logging_enabled;
            state.settings.update(|s| {
                if let Some(g) = r.global.as_ref() {
                    let filter_logics: Vec<_> = g
                        .wallpaper_filter_logics
                        .iter()
                        .map(filter_logic_from_pb)
                        .collect();
                    let sorts: Vec<_> = g
                        .wallpaper_sorts
                        .iter()
                        .filter_map(sort_rule_from_pb)
                        .collect();
                    s.global.wallpaper_filter =
                        WallpaperFilterState::from_catalog(&new_filters, &filter_logics);
                    s.global.wallpaper_sorts = WallpaperSortRuleState::vec_from_catalog(&sorts);
                    s.global.wallpaper_skip_types = g.wallpaper_skip_types.clone();
                    if let Some(excluded) = orientation_exclusions {
                        s.global.wallpaper_skip_orientations = excluded;
                    }
                    s.global.wallpaper_filter_tags = g.wallpaper_filter_tags.clone();
                    s.global.wallpaper_skip_content_ratings =
                        g.wallpaper_skip_content_ratings.clone();
                    s.global.wallpaper_hidden_filter =
                        wallpaper_hidden_filter_from_pb(g.wallpaper_hidden_filter);
                    if let Some(ids) = new_library_ids.as_ref() {
                        s.global.wallpaper_hidden_library_ids = ids.clone();
                    }
                    if let Some(ld) = g.layout_defaults.as_ref() {
                        if let Some(fm) = fillmode_from_pb(ld.fillmode) {
                            s.global.layout.fillmode = fm;
                        }
                        if let Some(al) = align_from_pb(ld.align) {
                            s.global.layout.align = al;
                        }
                        if ld.location_set {
                            s.global.layout.location =
                                Some(location_from_pb(ld.location_x, ld.location_y));
                        }
                        if let Some(rt) = rotation_from_pb(ld.rotation) {
                            s.global.layout.rotation = rt;
                        }
                    }
                    if let Some(policy) = new_auto_replay {
                        s.global.auto_replay = Some(policy);
                    }
                    if let Some(config) = g.pause_effect.as_ref() {
                        s.global.pause_effect = pause_effect_from_pb(config);
                    }
                    if let Some(config) = g.transition.as_ref() {
                        s.global.transition = transition_from_pb(config);
                    }
                    if !g.queue_mode.is_empty() {
                        s.global.queue_mode = g.queue_mode.clone();
                    }
                    s.global.rotation_secs = g.rotation_secs;
                    s.global.audio_fade_ms =
                        g.audio_fade_ms.min(crate::settings::MAX_AUDIO_FADE_MS);
                    if let Some(mute_when_other_audio) = g.mute_when_other_audio {
                        s.global.mute_when_other_audio = mute_when_other_audio;
                    }
                    if let Some(rules) = new_playback_exclusions {
                        s.global.playback_exclusions = rules;
                    }
                    s.global.audio_capture_enabled = g.audio_capture_enabled;
                    s.global.pointer_forwarding_enabled = g.pointer_forwarding_enabled;
                    s.global.plugin_update_notifications = !g.disable_plugin_update_notifications;
                    s.global.duplicate_renderers_for_same_wallpaper =
                        g.duplicate_renderers_for_same_wallpaper;
                    if let Some(renderer) = g.renderer.as_ref() {
                        if let Some(enable_audio) = renderer.enable_audio {
                            s.global.renderer.enable_audio = enable_audio;
                        }
                        if let Some(volume) = renderer.volume {
                            s.global.renderer.volume =
                                volume.min(crate::settings::MAX_RENDERER_VOLUME);
                        }
                        if let Some(output) = renderer.audio_output.as_deref() {
                            s.global.renderer.audio_output = output.trim().to_string();
                        }
                    }
                    s.global.hide_tray_icon = g.hide_tray_icon;
                    s.global.debug_logging_enabled = g.debug_logging_enabled;
                }
                s.plugins = new_plugins.clone();
            });
            let current_settings = state.settings.snapshot();
            let new_debug_logging = current_settings.global.debug_logging_enabled;
            if new_debug_logging != prev_debug_logging {
                crate::logging::apply_debug_setting(new_debug_logging);
                state
                    .renderer_manager
                    .set_renderer_debug_logging(new_debug_logging)
                    .await;
            }
            let new_filter = current_settings.global.wallpaper_filter.clone();
            if new_filter != previous_filter
                || current_settings.global.wallpaper_skip_orientations
                    != previous_settings.global.wallpaper_skip_orientations
            {
                log::debug!(
                    "wallpaper filter updated: old={:?}, new={:?}",
                    previous_filter,
                    new_filter
                );
                // Filter change invalidates the queue's shuffle round;
                // the next pick materializes the new candidate set.
                state.queue.lock().await.reset_shuffle_round();
            }
            let new_layout = current_settings.global.layout.clone();
            if new_layout != prev_layout {
                state.router.resync_all_compositions().await;
                // Push fresh DisplaySnapshot so subscribers see new
                // effective_layout values.
                let snap = state.router.snapshot_displays().await;
                state.router.emit_displays_replace_for_settings_change(snap);
                state.router.publish_canvas_snapshot().await;
            }
            if current_settings.global.auto_replay != prev_auto_replay {
                state.router.resync_auto_replay().await;
            }
            if current_settings.global.pause_effect != prev_pause_effect
                || current_settings.global.transition != prev_transition
            {
                state.router.resync_presentation_configs().await;
            }
            // Hot-apply queue mode and rotation interval; auto replay re-reads
            // settings on every display state event.
            let new_queue_mode = current_settings.global.queue_mode.clone();
            if new_queue_mode != prev_queue_mode {
                if let Some(m) = playback::Mode::from_str(&new_queue_mode) {
                    state.queue.lock().await.set_mode(m);
                }
            }
            let new_rotation_secs = current_settings.global.rotation_secs;
            if new_rotation_secs != prev_rotation_secs {
                state.rotation.set_interval(new_rotation_secs);
            }
            let new_hide_tray = current_settings.global.hide_tray_icon;
            if new_hide_tray != prev_hide_tray {
                if state.no_tray {
                    log::info!(
                        "--no-tray active; hide_tray_icon={new_hide_tray} takes effect next run"
                    );
                } else if new_hide_tray {
                    crate::system::tray::ensure_stopped(state).await;
                } else {
                    crate::system::tray::ensure_started(state.clone()).await;
                }
            }
            let mut apply_failures: Vec<String> = Vec::new();
            let registry = state.renderer_manager.registry_snapshot();
            let live_ids = state.renderer_manager.list().await;
            for def in registry.all_renderers() {
                let old_kv = previous_settings.resolved_renderer_settings(def);
                let new_kv = current_settings.resolved_renderer_settings(def);
                let kv: Vec<(String, String)> = def
                    .settings
                    .keys()
                    .filter_map(|key| {
                        let value = new_kv.get(key)?;
                        (old_kv.get(key) != Some(value)).then(|| (key.clone(), value.clone()))
                    })
                    .collect();
                if kv.is_empty() {
                    continue;
                }
                state
                    .router
                    .update_renderer_assignment_settings(&def.name, &kv)
                    .await;
                for id in &live_ids {
                    let Some(handle) = state.renderer_manager.get(id).await else {
                        continue;
                    };
                    if handle.name != def.name {
                        continue;
                    }
                    if let Err(e) = state
                        .renderer_manager
                        .send_setting_changed(id, kv.clone(), None)
                        .await
                    {
                        apply_failures.push(format!("{id} ({}): {e}", def.name));
                    }
                }
            }
            // Push the merged post-write state to all WS subscribers so
            // a second UI bound to the same daemon stays in sync.
            state.events.publish(GlobalEvent::SettingsChanged);
            if !apply_failures.is_empty() {
                return Err(Error::SettingsApplyFailed(format!(
                    "{} renderer(s): {}",
                    apply_failures.len(),
                    apply_failures.join("; ")
                )));
            }
            Res::SettingsSet(pb::Empty {})
        }

        Req::LibraryList(_) => {
            let snap = application::list_library_snapshots(&state.db).await;
            Res::LibraryList(pb::LibraryListResponse {
                libraries: snap.into_iter().map(library_instance_to_pb).collect(),
            })
        }

        Req::LibraryAdd(r) => {
            application::add_library(
                &state,
                &r.plugin_name,
                &r.path,
                r.name.as_deref(),
                r.settings,
            )
            .await?;
            Res::LibraryAdd(pb::Empty {})
        }

        Req::LibraryEdit(r) => {
            application::edit_library(&state, r.id, &r.name, r.settings).await?;
            Res::LibraryEdit(pb::Empty {})
        }

        Req::LibraryRename(r) => {
            application::rename_library(&state, r.id, &r.name).await?;
            Res::LibraryRename(pb::Empty {})
        }

        Req::LibraryRelocate(r) => {
            application::relocate_library(&state, r.id, &r.path).await?;
            Res::LibraryRelocate(pb::Empty {})
        }

        Req::LibraryAutoDetect(_) => {
            let added = application::auto_detect_libraries(&state).await?;
            Res::LibraryAutoDetect(pb::LibraryAutoDetectResponse {
                added: added.into_iter().map(library_instance_to_pb).collect(),
            })
        }

        Req::LibraryRemove(r) => {
            repo::remove_library(&state.db, r.id).await?;
            state.router.remove_library(r.id);
            let rescan_state = state.clone();
            state.tasks.spawn_async(
                tasks::TaskKind::Generic,
                "scan/refresh-after-library-remove",
                async move {
                    application::refresh_sources(&rescan_state)
                        .await
                        .map(|_| ())
                        .map_err(anyhow::Error::from)
                },
            );
            Res::LibraryRemove(pb::Empty {})
        }

        // ---- queue status (user-saved playlists removed) -----------------
        Req::PlaylistList(_) => {
            let items = crate::model::repo::playlists::list(&state.db).await?;
            let mut playlists = Vec::with_capacity(items.len());
            for s in items {
                let entry_ids = match &s.source {
                    crate::model::playlist_source::PlaylistSource::Curated(ids) => {
                        ids.iter().map(ToString::to_string).collect()
                    }
                    _ => Vec::new(),
                };
                playlists.push(playlist_summary_to_pb(s, entry_ids));
            }
            Res::PlaylistList(pb::PlaylistListResponse { playlists })
        }

        Req::PlaylistGet(r) => {
            let detail = crate::model::repo::playlists::detail(&state.db, r.id).await?;
            let entry_ids = if detail.summary.source.is_smart() {
                Vec::new()
            } else {
                detail
                    .entries
                    .iter()
                    .map(|entry| entry.item_id.to_string())
                    .collect()
            };
            let playlist = playlist_summary_to_pb(detail.summary, entry_ids);
            let wallpapers = detail
                .entries
                .iter()
                .skip(if r.page_size == 0 {
                    0
                } else {
                    (r.page as usize).saturating_mul(r.page_size as usize)
                })
                .take(if r.page_size == 0 {
                    usize::MAX
                } else {
                    r.page_size as usize
                })
                .map(|entry| {
                    entry_to_pb(
                        entry,
                        entry.tags.clone(),
                        String::new(),
                        String::new(),
                        None,
                        state.source_manager.entry_removal(&entry),
                        state.source_manager.supports_item_unsubscribe(entry),
                    )
                })
                .collect();
            Res::PlaylistGet(pb::PlaylistGetResponse {
                playlist: Some(playlist),
                wallpapers,
            })
        }

        Req::PlaylistUpdate(r) => {
            let mode = pb_playlist_mode_to_queue(r.mode);
            let source = playlist_source_from_pb(r.source.as_ref(), &r.entry_ids)?;
            let changes = repo::playlists::update_with_source(
                &state.db,
                r.id,
                repo::playlists::Edit {
                    name: &r.name,
                    mode,
                    interval_secs: r.interval_secs,
                    synchronized_selection: r.synchronized_selection,
                    advance_on_video_end: r.advance_on_video_end,
                    source: &source,
                },
                (r.expected_revision > 0).then_some(r.expected_revision),
                tasks::now_ms(),
            )
            .await?;
            if changes.mode_changed
                || changes.items_changed
                || changes.synchronized_selection_changed
                || changes.advance_on_video_end_changed
            {
                application::rebuild_for_playlist(&state, r.id).await;
            } else if changes.interval_changed {
                application::set_interval_for_playlist(&state, r.id, r.interval_secs).await;
            }
            if changes != crate::model::repo::playlists::UpdateChanges::default() {
                state.events.publish(GlobalEvent::PlaylistChanged);
            }
            Res::PlaylistUpdate(pb::Empty {})
        }

        Req::PlaylistCreate(r) => {
            let mode = pb_playlist_mode_to_queue(r.mode);
            let source = playlist_source_from_pb(r.source.as_ref(), &r.entry_ids)?;
            let id = repo::playlists::create_with_source(
                &state.db,
                repo::playlists::Edit {
                    name: &r.name,
                    mode,
                    interval_secs: r.interval_secs,
                    synchronized_selection: r.synchronized_selection,
                    advance_on_video_end: Some(r.advance_on_video_end),
                    source: &source,
                },
                tasks::now_ms(),
            )
            .await?;
            state.events.publish(GlobalEvent::PlaylistChanged);
            Res::PlaylistCreate(pb::PlaylistCreateResponse { id })
        }

        Req::PlaylistDelete(r) => {
            application::deactivate_for_playlist(&state, r.id).await;
            crate::model::repo::playlists::delete(&state.db, r.id).await?;
            state.events.publish(GlobalEvent::PlaylistChanged);
            Res::PlaylistDelete(pb::Empty {})
        }

        Req::PlaylistRename(r) => {
            crate::model::repo::playlists::rename(&state.db, r.id, &r.name, tasks::now_ms())
                .await?;
            state.events.publish(GlobalEvent::PlaylistChanged);
            Res::PlaylistRename(pb::Empty {})
        }

        Req::PlaylistSetItems(r) => {
            crate::model::repo::playlists::set_items(
                &state.db,
                r.id,
                &parse_entry_ids(&r.entry_ids),
                (r.expected_revision > 0).then_some(r.expected_revision),
                tasks::now_ms(),
            )
            .await?;
            application::rebuild_for_playlist(&state, r.id).await;
            state.events.publish(GlobalEvent::PlaylistChanged);
            Res::PlaylistSetItems(pb::Empty {})
        }

        Req::PlaylistSetMode(r) => {
            let mode = pb_playlist_mode_to_queue(r.mode);
            crate::model::repo::playlists::set_mode(&state.db, r.id, mode, tasks::now_ms()).await?;
            application::rebuild_for_playlist(&state, r.id).await;
            state.events.publish(GlobalEvent::PlaylistChanged);
            Res::PlaylistSetMode(pb::Empty {})
        }

        Req::PlaylistSetInterval(r) => {
            crate::model::repo::playlists::set_interval(
                &state.db,
                r.id,
                r.interval_secs,
                tasks::now_ms(),
            )
            .await?;
            application::set_interval_for_playlist(&state, r.id, r.interval_secs).await;
            state.events.publish(GlobalEvent::PlaylistChanged);
            Res::PlaylistSetInterval(pb::Empty {})
        }

        Req::PlaylistActivate(r) => {
            let targets = presentation_targets_from_pb(r.targets)?;
            let display_ids = presentation_display_ids(state, &targets).await?;
            application::activate_playlist(&state, &display_ids, r.id).await?;
            if r.auto_attach {
                let id = r.id;
                state.settings.update(|s| {
                    s.global.auto_attach_playlist_id = Some(id);
                });
                state.settings.flush_now().await;
            }
            Res::PlaylistActivate(pb::Empty {})
        }

        Req::PlaylistDeactivate(r) => {
            let targets = presentation_targets_from_pb(r.targets)?;
            let display_ids = presentation_display_ids(state, &targets).await?;
            application::deactivate_playlist(&state, &display_ids).await?;
            if r.clear_auto_attach > 0 {
                let id = r.clear_auto_attach;
                state.settings.update(|s| {
                    if s.global.auto_attach_playlist_id == Some(id) {
                        s.global.auto_attach_playlist_id = None;
                    }
                });
                state.settings.flush_now().await;
            }
            Res::PlaylistDeactivate(pb::Empty {})
        }

        Req::PlaylistStatus(_) => {
            let st = state.playlists.status().await;
            let auto_attach_id = state.settings.global().auto_attach_playlist_id.unwrap_or(0);
            Res::PlaylistStatus(pb::PlaylistStatusResponse {
                auto_attach_id,
                displays: st.into_iter().map(playlist_display_status_to_pb).collect(),
            })
        }

        Req::PlaylistJumpTo(r) => {
            application::jump_to_playlist(&state, r.id, &r.entry_id).await?;
            Res::PlaylistJumpTo(pb::Empty {})
        }
    })
}

fn playlist_summary_to_pb(
    summary: crate::model::repo::playlists::Summary,
    entry_ids: Vec<String>,
) -> pb::PlaylistSummary {
    let source = Some(playlist_source_to_pb(&summary.source));
    pb::PlaylistSummary {
        id: summary.id,
        name: summary.name,
        source_kind: if summary.source.is_smart() {
            "smart"
        } else {
            "curated"
        }
        .into(),
        source,
        mode: queue_mode_to_pb_playlist(summary.mode),
        interval_secs: summary.interval_secs,
        synchronized_selection: summary.synchronized_selection,
        advance_on_video_end: summary.advance_on_video_end,
        item_count: summary.item_count,
        entry_ids,
        revision: summary.revision,
    }
}

pub(super) fn parse_entry_ids(v: &[String]) -> Vec<i64> {
    v.iter().filter_map(|s| s.parse::<i64>().ok()).collect()
}

pub(super) fn pb_playlist_mode_to_queue(m: i32) -> crate::playback::Mode {
    match m {
        2 => crate::playback::Mode::Shuffle,
        3 => crate::playback::Mode::Random,
        _ => crate::playback::Mode::Sequential,
    }
}

pub(super) fn queue_mode_to_pb_playlist(m: crate::playback::Mode) -> i32 {
    match m {
        crate::playback::Mode::Sequential => 1,
        crate::playback::Mode::Shuffle => 2,
        crate::playback::Mode::Random => 3,
    }
}
