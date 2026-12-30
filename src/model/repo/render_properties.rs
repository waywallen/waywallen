use super::*;
use crate::catalog::properties::{self, WallpaperDisplayOverrides, WallpaperLayoutOverride};
use crate::settings::{ColorAdjustments, ResolvedLayout};

#[cfg(test)]
mod tests;

#[derive(Debug)]
pub struct PropertyOverridesChange {
    pub before: HashMap<String, String>,
    pub after: HashMap<String, String>,
}

fn parse_user_property_overrides(item_id: i64, raw: Option<&str>) -> HashMap<String, String> {
    let Some(raw) = raw else {
        return HashMap::new();
    };
    match serde_json::from_str::<HashMap<String, String>>(raw) {
        Ok(overrides) => properties::normalize_user_property_overrides(overrides),
        Err(error) => {
            log::warn!(
                "item {item_id}: user_property_overrides JSON unparseable ({error}); treating as empty"
            );
            HashMap::new()
        }
    }
}

pub async fn get_user_property_overrides(
    db: &DatabaseConnection,
    item_id: i64,
) -> Result<HashMap<String, String>> {
    read_user_property_overrides(db, item_id).await
}

async fn read_user_property_overrides(
    db: &impl ConnectionTrait,
    item_id: i64,
) -> Result<HashMap<String, String>> {
    let row = item::Entity::find_by_id(item_id)
        .one(db)
        .await
        .with_context(|| format!("select item by id={item_id} for overrides"))?;
    let Some(item) = row else {
        return Ok(HashMap::new());
    };
    Ok(parse_user_property_overrides(
        item_id,
        item.user_property_overrides.as_deref(),
    ))
}

pub async fn get_user_property_overrides_raw(
    db: &DatabaseConnection,
    item_id: i64,
) -> Result<Option<String>> {
    let row = item::Entity::find_by_id(item_id)
        .one(db)
        .await
        .with_context(|| format!("select item by id={item_id} for raw overrides"))?;
    Ok(row
        .and_then(|item| item.user_property_overrides)
        .map(|raw| properties::normalize_user_property_overrides_json(&raw)))
}

fn render_properties(item: &item::Model) -> (HashMap<String, String>, WallpaperDisplayOverrides) {
    let user_properties =
        parse_user_property_overrides(item.id, item.user_property_overrides.as_deref());
    let (renderer_properties, legacy_layout) =
        properties::split_renderer_properties(user_properties);
    let mut display = WallpaperDisplayOverrides {
        layout: legacy_layout,
        ..Default::default()
    };
    if let Some(raw) = item.wallpaper_layout_override.as_deref() {
        if let Some(layout) = properties::wallpaper_layout_override_from_json(raw) {
            display.layout = layout;
        }
        // Read independently so an invalid color never discards positioning.
        #[derive(serde::Deserialize)]
        struct Colors {
            #[serde(default)]
            color_adjustments: ColorAdjustments,
        }
        match serde_json::from_str::<Colors>(raw) {
            Ok(value) => display.colors = value.color_adjustments.normalized(),
            Err(error) => log::warn!("item {}: invalid wallpaper colors ({error})", item.id),
        }
    }
    (renderer_properties, display)
}

pub async fn get_wallpaper_render_properties(
    db: &DatabaseConnection,
    item_id: i64,
) -> Result<(HashMap<String, String>, WallpaperLayoutOverride)> {
    let (properties, display) = get_wallpaper_presentation(db, item_id).await?;
    Ok((properties, display.layout))
}

pub async fn get_wallpaper_layout_override_with_legacy(
    db: &DatabaseConnection,
    item_id: i64,
) -> Result<Option<WallpaperLayoutOverride>> {
    let (_, layout) = get_wallpaper_render_properties(db, item_id).await?;
    Ok((!layout.is_empty()).then_some(layout))
}

pub async fn set_wallpaper_layout_override(
    db: &DatabaseConnection,
    item_id: i64,
    layout: Option<ResolvedLayout>,
) -> Result<()> {
    edit_wallpaper_display(db, item_id, WallpaperDisplayEdit::Layout(layout)).await?;
    Ok(())
}

pub async fn get_wallpaper_presentation(
    db: &DatabaseConnection,
    item_id: i64,
) -> Result<(HashMap<String, String>, WallpaperDisplayOverrides)> {
    let row = item::Entity::find_by_id(item_id)
        .one(db)
        .await
        .with_context(|| format!("select item by id={item_id} for render properties"))?;
    Ok(row.as_ref().map(render_properties).unwrap_or_default())
}

#[derive(Clone, Copy)]
pub enum WallpaperDisplayEdit {
    Layout(Option<ResolvedLayout>),
    Colors(ColorAdjustments),
}

/// Store the two independent groups in the existing per-item display JSON.
/// In particular, a colors-only record is not an explicit layout, and clearing
/// a layout must not clear colors (or vice versa).
pub async fn edit_wallpaper_display(
    db: &DatabaseConnection,
    item_id: i64,
    edit: WallpaperDisplayEdit,
) -> Result<WallpaperDisplayOverrides> {
    let txn = db.begin().await.context("begin wallpaper display update")?;
    let row = item::Entity::find_by_id(item_id)
        .one(&txn)
        .await
        .context("read wallpaper display settings")?
        .ok_or_else(|| Error::WallpaperNotFound(item_id.to_string()))?;
    type DisplayFields = serde_json::Map<String, serde_json::Value>;
    let raw = row
        .wallpaper_layout_override
        .as_deref()
        .filter(|raw| !raw.trim().is_empty())
        .unwrap_or("null");
    // An explicit layout replacement or reset can repair a malformed record.
    // A color edit must leave an unreadable layout intact.
    let mut values = match serde_json::from_str::<Option<DisplayFields>>(raw) {
        Ok(fields) => fields.unwrap_or_default(),
        Err(error) if matches!(edit, WallpaperDisplayEdit::Layout(_)) => {
            log::warn!("item {item_id}: replacing invalid wallpaper layout ({error})");
            serde_json::Map::new()
        }
        Err(error) => return Err(error).context("read wallpaper display JSON"),
    };
    let mut user_property_overrides = NotSet;
    match edit {
        WallpaperDisplayEdit::Colors(colors) => {
            let colors = colors.normalized();
            if colors == ColorAdjustments::default() {
                values.remove("color_adjustments");
            } else {
                values.insert(
                    "color_adjustments".into(),
                    serde_json::to_value(colors).context("serialize wallpaper colors")?,
                );
            }
        }
        WallpaperDisplayEdit::Layout(layout) => {
            properties::update_wallpaper_layout_fields(&mut values, layout)
                .context("serialize wallpaper layout")?;
            if layout.is_none() {
                let mut current =
                    parse_user_property_overrides(item_id, row.user_property_overrides.as_deref());
                current.retain(|key, _| !properties::is_daemon_display_property_key(key));
                user_property_overrides = Set(serialize_user_property_overrides(&current)?);
            }
        }
    }
    let serialized = (!values.is_empty())
        .then(|| serde_json::to_string(&values))
        .transpose()
        .context("serialize wallpaper display settings")?;
    let active = item::ActiveModel {
        id: Set(item_id),
        wallpaper_layout_override: Set(serialized),
        user_property_overrides,
        ..Default::default()
    };
    let updated = item::Entity::update(active)
        .exec(&txn)
        .await
        .with_context(|| format!("update item {item_id} wallpaper display settings"))?;
    txn.commit()
        .await
        .context("commit wallpaper display update")?;
    Ok(render_properties(&updated).1)
}

pub async fn set_user_property_override(
    db: &DatabaseConnection,
    item_id: i64,
    key: &str,
    value: Option<&str>,
) -> Result<()> {
    let txn = db.begin().await.context("begin user property update")?;
    let mut current = read_user_property_overrides(&txn, item_id).await?;
    let key = properties::canonical_user_property_key(key);
    if let Some(value) = value {
        current.insert(key.to_string(), value.to_string());
    } else {
        current.remove(key);
    }
    write_user_property_overrides(&txn, item_id, &current).await?;
    txn.commit().await.context("commit user property update")
}

pub(super) fn is_preset_property(key: &str) -> bool {
    !properties::is_daemon_display_property_key(key) && !properties::is_media_shortcut(key)
}

pub(super) fn partition_user_property_overrides(
    item: &item::Model,
) -> (HashMap<String, String>, HashMap<String, String>) {
    parse_user_property_overrides(item.id, item.user_property_overrides.as_deref())
        .into_iter()
        .partition(|(key, _)| is_preset_property(key))
}

fn serialize_user_property_overrides(
    overrides: &HashMap<String, String>,
) -> Result<Option<String>> {
    if overrides.is_empty() {
        Ok(None)
    } else {
        serde_json::to_string(overrides)
            .map(Some)
            .context("serialize user_property_overrides")
    }
}

pub(super) async fn write_user_property_overrides(
    txn: &DatabaseTransaction,
    item_id: i64,
    overrides: &HashMap<String, String>,
) -> Result<()> {
    let active = item::ActiveModel {
        id: Set(item_id),
        user_property_overrides: Set(serialize_user_property_overrides(overrides)?),
        ..Default::default()
    };
    item::Entity::update(active)
        .exec(txn)
        .await
        .with_context(|| format!("update item {item_id} user_property_overrides"))?;
    Ok(())
}
