use serde::Deserialize;
use std::cmp::Ordering;
use std::collections::{BTreeSet, HashMap, HashSet};
use std::path::{Component, Path, PathBuf};

use crate::catalog::entry::WallpaperType;
use crate::plugin::i18n::{
    LocalizedText, LocalizedTextDef, ManifestText, PluginTranslationDocument, PluginTranslationMeta,
};
use crate::plugin::web_helper_registry::{WebHelperDeclaration, WebHelperDef};

// ---------------------------------------------------------------------------
// Installable-plugin manifest (`plugins/<dir>/plugin.toml`)

/// One installable plugin: a `[plugin]` header plus optional Lua entry
/// and any number of renderers.
#[derive(Debug, Clone, Deserialize)]
pub struct PluginManifest {
    pub plugin: PluginMeta,
    /// Renderer components keyed by component name (the map key becomes
    /// `RendererDef.name`).
    #[serde(default)]
    pub renderers: HashMap<String, RendererDef>,
    #[serde(default)]
    pub web_helpers: HashMap<String, WebHelperDeclaration>,
}

#[derive(Debug, Clone, Deserialize)]
pub struct PluginMeta {
    /// Domain-style unique id, e.g. `org.waywallen.image`.
    pub id: String,
    /// Human-readable display name, plain or `{ msgid = "..." }`.
    pub name: ManifestText,
    #[serde(default = "default_version")]
    pub version: String,
    /// URL of a remote JSON update manifest for this plugin package.
    #[serde(default)]
    pub update: Option<String>,
    /// Lua entry file path, relative to the plugin directory.
    #[serde(default)]
    pub entry: Option<PathBuf>,
    /// Lua entry ABI version supported by `entry`.
    #[serde(default)]
    pub entry_version: Option<u32>,
    #[serde(default)]
    pub prepare: Option<PluginPrepare>,
    #[serde(default)]
    pub probe: Option<crate::probe::program::Declaration>,
    #[serde(default)]
    pub i18n: Option<PluginTranslationMeta>,
    /// Declarative file manifest with paths relative to the plugin dir.
    /// Loaded during scanning from the required `files.txt`.
    #[serde(skip)]
    pub files: Vec<String>,
    /// True when the plugin was discovered from a system scan root.
    #[serde(skip)]
    pub system: bool,
    #[serde(skip)]
    pub translations: Vec<PluginTranslationDocument>,
    #[serde(skip)]
    pub root: PathBuf,
}

/// Hard-coded name of the per-plugin file manifest every plugin must
/// ship beside its `plugin.toml`. One path per line; blanks ignored.
pub const PLUGIN_FILES_MANIFEST: &str = "files.txt";

pub(crate) fn read_plugin_files(root: &Path) -> std::io::Result<Vec<String>> {
    Ok(std::fs::read_to_string(root.join(PLUGIN_FILES_MANIFEST))?
        .lines()
        .map(str::trim)
        .filter(|line| !line.is_empty())
        .map(str::to_owned)
        .collect())
}

/// Lua entry discovered in a plugin manifest.
/// Carries the owning plugin metadata and entry ABI version.
#[derive(Debug, Clone)]
pub struct EntryRef {
    pub plugin_id: String,
    pub plugin_version: String,
    pub plugin_system: bool,
    pub entry: PathBuf,
    pub entry_version: u32,
    pub prepare: Option<PluginPrepare>,
    pub probe: Option<crate::probe::program::Program>,
}

#[derive(Debug, Clone, Deserialize)]
pub struct PluginPrepare {
    pub bin: PathBuf,
    pub version: u32,
}

fn resolve_prepare(
    root: &Path,
    definition: &PluginPrepare,
    files: &[String],
    entry_version: Option<u32>,
) -> Result<PluginPrepare, String> {
    if entry_version.is_none_or(|version| version < crate::plugin::source::ENTRY_VERSION_V7) {
        return Err("plugin.prepare requires Lua entry_version 7".into());
    }
    if definition.version != 1 {
        return Err("plugin.prepare.version must be 1".into());
    }
    crate::remote_asset::relative_path(&definition.bin).map_err(|error| error.to_string())?;
    let relative = definition
        .bin
        .to_str()
        .ok_or("plugin.prepare.bin is not UTF-8")?;
    if !files.iter().any(|file| file == relative) {
        return Err("plugin.prepare.bin must be listed in files.txt".into());
    }
    let root = root.canonicalize().map_err(|error| error.to_string())?;
    let mut target = root.clone();
    for component in definition.bin.components() {
        target.push(component);
        if std::fs::symlink_metadata(&target)
            .map_err(|error| error.to_string())?
            .file_type()
            .is_symlink()
        {
            return Err("plugin.prepare.bin must not contain symlinks".into());
        }
    }
    if !std::fs::symlink_metadata(&target)
        .map_err(|error| error.to_string())?
        .file_type()
        .is_file()
        || !target
            .canonicalize()
            .map_err(|error| error.to_string())?
            .starts_with(&root)
    {
        return Err("plugin.prepare.bin must be a regular file inside the plugin".into());
    }
    Ok(PluginPrepare {
        bin: target,
        version: definition.version,
    })
}

/// Components collected from scanning one or more `plugins/` directories.
#[derive(Debug, Default)]
pub struct PluginScan {
    pub renderers: Vec<RendererDef>,
    pub web_helpers: Vec<WebHelperDef>,
    pub entries: Vec<EntryRef>,
    /// Parsed plugin metadata (id/name/version + resolved `files`),
    /// retained for introspection.
    pub plugins: Vec<PluginMeta>,
    pub inactive_system: Vec<String>,
    pub inactive_user: Vec<String>,
    /// Plugins that are installed and selected, but declare a contract this
    /// daemon does not implement. Kept so the refusal can be reported once,
    /// with a reason, instead of surfacing as a log line and silence.
    pub incompatible: Vec<PluginIncompat>,
    /// Plugins the user turned off (see [`PluginScan::disable`]). They stay
    /// listed; their components are set aside here instead of being loaded.
    pub disabled: BTreeSet<String>,
    pub disabled_renderers: Vec<RendererDef>,
    pub disabled_entries: Vec<EntryRef>,
}

/// An installed plugin this daemon cannot serve, and why.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PluginIncompat {
    pub plugin_id: String,
    /// Human-readable, daemon-authored; names what was declared and what is
    /// supported, so a client can show it without inventing wording.
    pub reason: String,
}

impl PluginScan {
    pub fn merge(&mut self, other: PluginScan) {
        self.renderers.extend(other.renderers);
        self.web_helpers.extend(other.web_helpers);
        self.entries.extend(other.entries);
        self.plugins.extend(other.plugins);
        self.inactive_system.extend(other.inactive_system);
        self.inactive_user.extend(other.inactive_user);
        self.incompatible.extend(other.incompatible);
        self.disabled.extend(other.disabled);
        self.disabled_renderers.extend(other.disabled_renderers);
        self.disabled_entries.extend(other.disabled_entries);
    }

    /// Set aside every component of the listed plugins so nothing of theirs
    /// is loaded, while the packages themselves stay in the scan (and in
    /// [`PluginScan::packages`], marked disabled). Ids that match no scanned
    /// plugin are ignored.
    pub fn disable(&mut self, plugin_ids: &BTreeSet<String>) {
        let off: BTreeSet<String> = self
            .plugins
            .iter()
            .filter(|meta| plugin_ids.contains(&meta.id))
            .map(|meta| meta.id.clone())
            .collect();
        if off.is_empty() {
            return;
        }
        let (renderers, kept): (Vec<_>, Vec<_>) = std::mem::take(&mut self.renderers)
            .into_iter()
            .partition(|def| off.contains(&def.plugin_id));
        self.renderers = kept;
        self.disabled_renderers.extend(renderers);
        let (entries, kept): (Vec<_>, Vec<_>) = std::mem::take(&mut self.entries)
            .into_iter()
            .partition(|entry| off.contains(&entry.plugin_id));
        self.entries = kept;
        self.disabled_entries.extend(entries);
        self.web_helpers
            .retain(|helper| !off.contains(&helper.plugin_id));
        self.disabled.extend(off);
    }

    /// Installable-plugin view of the scan.
    /// One entry per `[plugin]`, with Lua entry presence included.
    pub fn packages(&self) -> Vec<PluginPackageMeta> {
        self.plugins
            .iter()
            .map(|m| PluginPackageMeta {
                id: m.id.clone(),
                name: m.name.resolve(&m.id),
                version: m.version.clone(),
                update: m.update.clone(),
                has_entry: self
                    .entries
                    .iter()
                    .chain(&self.disabled_entries)
                    .any(|s| s.plugin_id == m.id),
                system: m.system,
                incompat: self
                    .incompatible
                    .iter()
                    .find(|i| i.plugin_id == m.id)
                    .map(|i| i.reason.clone()),
                disabled: self.disabled.contains(&m.id),
            })
            .collect()
    }

    pub fn translation_documents(
        &self,
    ) -> std::result::Result<Vec<PluginTranslationDocument>, String> {
        crate::plugin::i18n::prepare_plugin_translation_documents(
            self.plugins
                .iter()
                .flat_map(|plugin| plugin.translations.iter().cloned()),
        )
    }
}

/// Installable-plugin (package) summary, retained in `DaemonContext` so the UI
/// can present a plugin-centric view independent of the component registry.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PluginPackageMeta {
    pub id: String,
    pub name: LocalizedText,
    pub version: String,
    pub update: Option<String>,
    pub has_entry: bool,
    /// Discovered from a system scan root.
    pub system: bool,
    /// `Some(reason)` when the plugin is installed but declares a contract
    /// this daemon does not implement; `None` when it can be served.
    pub incompat: Option<String>,
    /// Turned off by the user: listed, but none of its components loaded.
    pub disabled: bool,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PluginRoot {
    pub dir: PathBuf,
    pub system: bool,
}

impl PluginRoot {
    pub fn system(dir: impl Into<PathBuf>) -> Self {
        Self {
            dir: normalize_path(&dir.into()),
            system: true,
        }
    }

    pub fn user(dir: impl Into<PathBuf>) -> Self {
        Self {
            dir: normalize_path(&dir.into()),
            system: false,
        }
    }
}

#[derive(Debug, Clone, Copy, Default, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "snake_case")]
pub enum RendererActivityMode {
    Continuous,
    #[default]
    OnDemand,
}

#[derive(Debug, Clone, Deserialize)]
pub struct RendererDef {
    /// Component name. Empty in a manifest map value — filled from the
    /// `[renderers.<name>]` map key during scanning.
    #[serde(default)]
    pub name: String,
    /// Domain id of the owning installable plugin. Filled during
    /// scanning; reported to UIs so they can show a renderer's source.
    #[serde(default)]
    pub plugin_id: String,
    #[serde(skip)]
    pub plugin_version: String,
    #[serde(skip)]
    pub plugin_system: bool,
    pub bin: PathBuf,
    /// Fixed arguments placed before the daemon's IPC and resource arguments.
    #[serde(default)]
    pub args: Vec<String>,
    pub types: Vec<WallpaperType>,
    /// Display labels for the entries of `types`, keyed by the type.
    /// Presentation only — the key stays what the UI filters and the
    /// daemon spawns on. Absent for manifests written before this
    /// existed, and a type may be left out here without harm.
    #[serde(default)]
    pub type_labels: HashMap<WallpaperType, LocalizedTextDef>,
    #[serde(default = "default_priority")]
    pub priority: u32,
    /// Declares whether lack of frame progress is meaningful. Third-party
    /// manifests default to on-demand for backward compatibility.
    #[serde(default)]
    pub activity: RendererActivityMode,
    /// Renderer spawn contract version declared by the plugin.
    /// `None` means the plugin accepts the daemon compile-time version.
    #[serde(default)]
    pub spawn_version: Option<u32>,
    /// Allow-listed metadata keys forwarded as `Init.resource_extras`.
    /// The canonical `path` is always handled separately.
    #[serde(default)]
    pub extras: Vec<String>,
    /// Optional schema for plugin-level settings.
    /// Each entry declares a type and validation envelope.
    #[serde(default, deserialize_with = "deserialize_settings")]
    pub settings: HashMap<String, SettingDef>,
    /// Retained only so manifests using the removed static subscription
    /// field can be rejected instead of silently changing behaviour.
    #[serde(default, rename = "events")]
    pub legacy_events: Option<Vec<String>>,
}

fn deserialize_settings<'de, D>(deserializer: D) -> Result<HashMap<String, SettingDef>, D::Error>
where
    D: serde::Deserializer<'de>,
{
    let settings = HashMap::<String, SettingDef>::deserialize(deserializer)?;
    for (key, setting) in &settings {
        setting
            .validate_constraints(key)
            .map_err(serde::de::Error::custom)?;
    }
    Ok(settings)
}

#[derive(Debug, Clone, Deserialize)]
pub struct SettingDef {
    #[serde(rename = "type")]
    pub ty: SettingType,
    pub default: toml::Value,
    /// When `true` (the default), the setting participates in the
    /// renderer's identity hash, so changes respawn the renderer.
    #[serde(default = "default_true")]
    pub identity: bool,
    /// i18n key the UI binds to for the field label.
    /// Optional for older manifests.
    #[serde(default)]
    pub label_key: Option<String>,
    /// Optional i18n key for a short helper / tooltip line.
    #[serde(default)]
    pub description_key: Option<String>,
    #[serde(default)]
    pub label: Option<LocalizedTextDef>,
    #[serde(default)]
    pub description: Option<LocalizedTextDef>,
    #[serde(default)]
    pub group_label: Option<LocalizedTextDef>,
    /// Numeric lower bound (inclusive) for `U32`/`I32`/`F32` settings.
    /// Ignored on string/bool; `SettingsSet` rejects out-of-range values.
    #[serde(default)]
    pub min: Option<toml::Value>,
    /// Numeric upper bound (inclusive). Same semantics as `min`.
    #[serde(default)]
    pub max: Option<toml::Value>,
    /// Optional UI hint for slider/spinner increments.
    /// The daemon validates range, not step alignment.
    #[serde(default)]
    pub step: Option<toml::Value>,
    /// Allowed canonical setting values, represented as strings.
    /// Mutually exclusive with min, max and step.
    #[serde(default)]
    pub choices: Option<Vec<String>>,
    /// Logical group key. UI groups settings sharing this name into
    /// the same panel section. `None` = ungrouped.
    #[serde(default)]
    pub group: Option<String>,
    /// Sort order within a group. Lower goes first. `0` for unspecified.
    #[serde(default)]
    pub order: Option<i32>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ResolutionPolicy {
    #[default]
    Renderer,
    Auto,
}

impl RendererDef {
    pub fn resolution_policy(
        &self,
        values: &HashMap<String, String>,
    ) -> Result<ResolutionPolicy, ValidationError> {
        let Some(schema) = self.settings.get("resolution") else {
            return Ok(ResolutionPolicy::Renderer);
        };
        if !matches!(schema.ty, SettingType::I32 | SettingType::U32) {
            return Ok(ResolutionPolicy::Renderer);
        }
        let raw = values
            .get("resolution")
            .cloned()
            .unwrap_or_else(|| setting_default_value(schema));
        let value = coerce_and_validate("resolution", &raw, schema)?;
        Ok(if value == "-2" {
            ResolutionPolicy::Auto
        } else {
            ResolutionPolicy::Renderer
        })
    }
}

impl SettingDef {
    pub fn validate_constraints(&self, key: &str) -> Result<(), ValidationError> {
        if self.choices.is_some()
            && (self.min.is_some() || self.max.is_some() || self.step.is_some())
        {
            return Err(ValidationError::MixedConstraints {
                key: key.to_owned(),
            });
        }
        Ok(())
    }

    /// Bare-minimum constructor for tests and generated defaults.
    /// Optional schema metadata is filled with `None`.
    pub fn new(ty: SettingType, default: toml::Value, identity: bool) -> Self {
        Self {
            ty,
            default,
            identity,
            label_key: None,
            description_key: None,
            label: None,
            description: None,
            group_label: None,
            min: None,
            max: None,
            step: None,
            choices: None,
            group: None,
            order: None,
        }
    }
}

#[derive(Debug, Clone, Copy, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum SettingType {
    U32,
    I32,
    F32,
    String,
    Bool,
}

fn default_priority() -> u32 {
    100
}

fn default_version() -> String {
    "v0.0.0".into()
}

fn default_true() -> bool {
    true
}

// ---------------------------------------------------------------------------
// Setting validation

#[derive(Debug, Clone, PartialEq)]
pub enum ValidationError {
    MixedConstraints {
        key: String,
    },
    /// Setting value couldn't be coerced into the schema's declared
    /// type.
    BadSettingType {
        key: String,
        expected: SettingType,
        got: String,
    },
    /// Numeric setting value fell outside the manifest's `[min, max]`
    /// envelope.
    OutOfRange {
        key: String,
        got: String,
        min: Option<String>,
        max: Option<String>,
    },
    /// Setting value didn't match any entry in the manifest's
    /// `choices` allowlist.
    BadChoice {
        key: String,
        got: String,
        choices: Vec<String>,
    },
}

impl std::fmt::Display for ValidationError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ValidationError::MixedConstraints { key } => write!(
                f,
                "plugin setting '{key}' cannot combine choices with min, max or step"
            ),
            ValidationError::BadSettingType { key, expected, got } => write!(
                f,
                "plugin setting '{key}' expected type {expected:?}, got {got:?}"
            ),
            ValidationError::OutOfRange { key, got, min, max } => write!(
                f,
                "plugin setting '{key}' value {got:?} out of range (min={min:?}, max={max:?})"
            ),
            ValidationError::BadChoice { key, got, choices } => write!(
                f,
                "plugin setting '{key}' value {got:?} not in allowed choices {choices:?}"
            ),
        }
    }
}

impl std::error::Error for ValidationError {}

/// Validate an already-typecast setting against the manifest envelope.
/// Returns `Ok(())` when the value is accepted.
pub fn check_setting_bounds(
    key: &str,
    coerced: &str,
    schema: &SettingDef,
) -> std::result::Result<(), ValidationError> {
    schema.validate_constraints(key)?;
    if let Some(choices) = schema.choices.as_ref() {
        if !choices.iter().any(|choice| choice == coerced) {
            return Err(ValidationError::BadChoice {
                key: key.to_string(),
                got: coerced.to_string(),
                choices: choices.clone(),
            });
        }
    }
    match schema.ty {
        SettingType::U32 => {
            let v: u32 = coerced
                .parse()
                .map_err(|_| ValidationError::BadSettingType {
                    key: key.to_string(),
                    expected: SettingType::U32,
                    got: coerced.to_string(),
                })?;
            if let Some(min_v) = schema.min.as_ref().and_then(toml_to_u32) {
                if v < min_v {
                    return Err(out_of_range(key, coerced, schema));
                }
            }
            if let Some(max_v) = schema.max.as_ref().and_then(toml_to_u32) {
                if v > max_v {
                    return Err(out_of_range(key, coerced, schema));
                }
            }
            Ok(())
        }
        SettingType::I32 => {
            let v: i32 = coerced
                .parse()
                .map_err(|_| ValidationError::BadSettingType {
                    key: key.to_string(),
                    expected: SettingType::I32,
                    got: coerced.to_string(),
                })?;
            if let Some(min_v) = schema.min.as_ref().and_then(toml_to_i32) {
                if v < min_v {
                    return Err(out_of_range(key, coerced, schema));
                }
            }
            if let Some(max_v) = schema.max.as_ref().and_then(toml_to_i32) {
                if v > max_v {
                    return Err(out_of_range(key, coerced, schema));
                }
            }
            Ok(())
        }
        SettingType::F32 => {
            let v: f32 = coerced
                .parse()
                .map_err(|_| ValidationError::BadSettingType {
                    key: key.to_string(),
                    expected: SettingType::F32,
                    got: coerced.to_string(),
                })?;
            if let Some(min_v) = schema.min.as_ref().and_then(toml_to_f32) {
                if v < min_v {
                    return Err(out_of_range(key, coerced, schema));
                }
            }
            if let Some(max_v) = schema.max.as_ref().and_then(toml_to_f32) {
                if v > max_v {
                    return Err(out_of_range(key, coerced, schema));
                }
            }
            Ok(())
        }
        SettingType::String | SettingType::Bool => Ok(()),
    }
}

/// Top-level entry for `SettingsSet`.
/// Typechecks a raw user value and returns canonical string form.
pub fn coerce_and_validate(
    key: &str,
    raw: &str,
    schema: &SettingDef,
) -> std::result::Result<String, ValidationError> {
    let coerced =
        coerce_setting(raw, schema.ty).ok_or_else(|| ValidationError::BadSettingType {
            key: key.to_string(),
            expected: schema.ty,
            got: raw.to_string(),
        })?;
    check_setting_bounds(key, &coerced, schema)?;
    Ok(coerced)
}

fn out_of_range(key: &str, coerced: &str, schema: &SettingDef) -> ValidationError {
    ValidationError::OutOfRange {
        key: key.to_string(),
        got: coerced.to_string(),
        min: schema.min.as_ref().map(toml_value_to_display),
        max: schema.max.as_ref().map(toml_value_to_display),
    }
}

fn toml_value_to_display(v: &toml::Value) -> String {
    match v {
        toml::Value::Integer(i) => i.to_string(),
        toml::Value::Float(f) => f.to_string(),
        toml::Value::String(s) => s.clone(),
        other => other.to_string(),
    }
}

fn toml_to_u32(v: &toml::Value) -> Option<u32> {
    match v {
        toml::Value::Integer(i) if *i >= 0 => u32::try_from(*i).ok(),
        toml::Value::String(s) => s.parse().ok(),
        _ => None,
    }
}

fn toml_to_i32(v: &toml::Value) -> Option<i32> {
    match v {
        toml::Value::Integer(i) => i32::try_from(*i).ok(),
        toml::Value::String(s) => s.parse().ok(),
        _ => None,
    }
}

fn toml_to_f32(v: &toml::Value) -> Option<f32> {
    match v {
        toml::Value::Integer(i) => Some(*i as f32),
        toml::Value::Float(f) => Some(*f as f32),
        toml::Value::String(s) => s.parse().ok(),
        _ => None,
    }
}

/// Try to interpret a raw `String` as a value of `ty`.
/// Returns the canonical string form on success.
fn coerce_setting(raw: &str, ty: SettingType) -> Option<String> {
    match ty {
        SettingType::U32 => raw.parse::<u32>().ok().map(|v| v.to_string()),
        SettingType::I32 => raw.parse::<i32>().ok().map(|v| v.to_string()),
        SettingType::F32 => raw.parse::<f32>().ok().map(|v| v.to_string()),
        SettingType::Bool => match raw {
            "true" | "false" => Some(raw.to_string()),
            _ => None,
        },
        SettingType::String => Some(raw.to_string()),
    }
}

/// Return a setting's manifest default in its canonical wire form.
pub fn setting_default_value(setting: &SettingDef) -> String {
    match setting.ty {
        SettingType::U32 => match &setting.default {
            toml::Value::Integer(i) if *i >= 0 => i.to_string(),
            toml::Value::String(s) => s.clone(),
            other => other.to_string(),
        },
        SettingType::I32 => match &setting.default {
            toml::Value::Integer(i) => i.to_string(),
            toml::Value::String(s) => s.clone(),
            other => other.to_string(),
        },
        SettingType::F32 => match &setting.default {
            toml::Value::Float(f) => f.to_string(),
            toml::Value::Integer(i) => (*i as f32).to_string(),
            toml::Value::String(s) => s.clone(),
            other => other.to_string(),
        },
        SettingType::Bool => match &setting.default {
            toml::Value::Boolean(b) => b.to_string(),
            toml::Value::String(s) => s.clone(),
            other => other.to_string(),
        },
        SettingType::String => match &setting.default {
            toml::Value::String(s) => s.clone(),
            other => other.to_string(),
        },
    }
}

// ---------------------------------------------------------------------------
// Registry

#[derive(Clone, Default)]
pub struct RendererRegistry {
    /// type → list of RendererDef sorted by descending priority.
    by_type: HashMap<WallpaperType, Vec<RendererDef>>,
    /// Renderers of disabled plugins: never resolved, only named when a
    /// type has no other renderer, so the failure can say why.
    disabled: Vec<RendererDef>,
}

impl RendererRegistry {
    /// Create an empty registry.
    pub fn new() -> Self {
        Self {
            by_type: HashMap::new(),
            disabled: Vec::new(),
        }
    }

    /// Keep a disabled plugin's renderer for [`Self::disabled_for_type`].
    pub fn register_disabled(&mut self, def: RendererDef) {
        self.disabled.push(def);
    }

    pub fn disabled_renderers(&self) -> &[RendererDef] {
        &self.disabled
    }

    /// The disabled renderer that would serve `wp_type` when no enabled one
    /// does.
    pub fn disabled_for_type(&self, wp_type: &str) -> Option<&RendererDef> {
        if self.by_type.contains_key(wp_type) {
            return None;
        }
        self.disabled
            .iter()
            .filter(|def| def.types.iter().any(|ty| ty == wp_type))
            .max_by_key(|def| def.priority)
    }

    /// The error for a type [`Self::resolve`] has no renderer for: it names
    /// the disabled plugin when one would have served it.
    pub fn unresolved(&self, wp_type: &str) -> crate::error::Error {
        match self.disabled_for_type(wp_type) {
            Some(def) => crate::error::Error::RendererPluginDisabled {
                ty: wp_type.to_string(),
                plugin_id: def.plugin_id.clone(),
            },
            None => crate::error::Error::NoRendererForType(wp_type.to_string()),
        }
    }

    /// Register a renderer definition programmatically.
    pub fn register(&mut self, def: RendererDef) {
        for wp_type in &def.types {
            let list = self.by_type.entry(wp_type.clone()).or_default();
            list.push(def.clone());
            list.sort_by(|a, b| b.priority.cmp(&a.priority));
        }
    }

    /// Find the highest-priority renderer for a wallpaper type.
    pub fn resolve(&self, wp_type: &str) -> Option<&RendererDef> {
        self.by_type.get(wp_type)?.first()
    }

    /// Find a renderer by its manifest `name`, regardless of type.
    /// Returns the first occurrence — `register` keeps duplicates
    pub fn resolve_by_name(&self, name: &str) -> Option<&RendererDef> {
        self.by_type
            .values()
            .flat_map(|v| v.iter())
            .find(|d| d.name == name)
    }

    /// List all wallpaper types that have at least one renderer.
    pub fn supported_types(&self) -> Vec<&WallpaperType> {
        self.by_type.keys().collect()
    }

    /// Display label for a wallpaper type, when a renderer names it.
    ///
    /// Several renderers may serve one type and disagree about the
    /// label; `register` keeps each type's list sorted by descending
    /// priority, so the renderer that would actually be spawned for the
    /// type is the one that gets to name it.
    /// The message is resolved against the catalog of the plugin that
    /// owns that renderer.
    pub fn type_label(&self, wp_type: &str) -> Option<crate::plugin::i18n::LocalizedText> {
        self.by_type.get(wp_type)?.iter().find_map(|def| {
            def.type_labels
                .get(wp_type)
                .map(|label| label.resolve(&def.plugin_id))
        })
    }

    /// List all registered renderer definitions (deduplicated by name).
    pub fn all_renderers(&self) -> Vec<&RendererDef> {
        let mut seen = std::collections::HashSet::new();
        let mut out = Vec::new();
        for defs in self.by_type.values() {
            for def in defs {
                if seen.insert(&def.name) {
                    out.push(def);
                }
            }
        }
        out
    }
}

/// Scan a `plugins/` directory.
/// Each immediate subdirectory with `plugin.toml` is one plugin.
pub fn scan_plugins(dir: &Path, system: bool) -> PluginScan {
    let mut out = PluginScan::default();
    let dir = normalize_path(dir);
    let entries = match std::fs::read_dir(&dir) {
        Ok(e) => e,
        Err(e) => {
            log::warn!("read plugins dir {}: {e}", dir.display());
            return out;
        }
    };
    for entry in entries.flatten() {
        if !system && entry.file_name() == crate::plugin::installer::INSTALLER_TMP_DIR {
            continue;
        }
        let plugin_dir = normalize_path(&entry.path());
        if !plugin_dir.is_dir() {
            continue;
        }
        let manifest_path = plugin_dir.join("plugin.toml");
        if !manifest_path.is_file() {
            continue;
        }
        let manifest: PluginManifest = match std::fs::read_to_string(&manifest_path)
            .map_err(|e| e.to_string())
            .and_then(|c| toml::from_str(&c).map_err(|e| e.to_string()))
        {
            Ok(m) => m,
            Err(e) => {
                log::warn!("skip {}: {e}", manifest_path.display());
                continue;
            }
        };

        let mut meta = manifest.plugin;
        meta.system = system;
        meta.root = plugin_dir.clone();

        // Every plugin must ship a newline-separated `files.txt` manifest.
        let files_path = plugin_dir.join(PLUGIN_FILES_MANIFEST);
        match read_plugin_files(&plugin_dir) {
            Ok(files) => meta.files = files,
            Err(e) => log::warn!(
                "plugin {}: required {} missing or unreadable ({e})",
                meta.id,
                files_path.display()
            ),
        }

        let probe = match &meta.probe {
            Some(declaration) => match crate::probe::program::Program::open(
                &meta.id,
                &plugin_dir,
                declaration,
                &meta.files,
            ) {
                Ok(program) => Some(program),
                Err(error) => {
                    let reason = format!("invalid plugin.probe: {error:#}");
                    log::warn!("skip plugin {}: {reason}", meta.id);
                    out.incompatible.push(PluginIncompat {
                        plugin_id: meta.id.clone(),
                        reason,
                    });
                    continue;
                }
            },
            None => None,
        };
        let prepare = match &meta.prepare {
            Some(definition) => {
                match resolve_prepare(&plugin_dir, definition, &meta.files, meta.entry_version) {
                    Ok(definition) => Some(definition),
                    Err(reason) => {
                        log::warn!("skip plugin {}: {reason}", meta.id);
                        out.incompatible.push(PluginIncompat {
                            plugin_id: meta.id.clone(),
                            reason,
                        });
                        continue;
                    }
                }
            }
            None => None,
        };

        if let Some(i18n) = &meta.i18n {
            match crate::plugin::i18n::load_plugin_translation_documents(
                &plugin_dir,
                &meta.id,
                i18n,
                &meta.files,
            ) {
                Ok(documents) => meta.translations = documents,
                Err(error) => {
                    log::warn!("skip plugin {}: {error}", meta.id);
                    continue;
                }
            }
        }

        if let Some(entry) = meta.entry.take() {
            match meta.entry_version {
                // Decide here whether the declared entry ABI is one this
                // daemon implements. Queueing an entry that is certain to be
                // refused at load time is what made the refusal invisible:
                // `packages()` counts queued entries, so the plugin looked
                // exactly like a working one while its Lua never ran.
                Some(entry_version)
                    if crate::plugin::source::supports_entry_version(entry_version) =>
                {
                    out.entries.push(EntryRef {
                        plugin_id: meta.id.clone(),
                        plugin_version: meta.version.clone(),
                        plugin_system: meta.system,
                        entry: resolve_rel(&plugin_dir, entry),
                        entry_version,
                        prepare: prepare.clone(),
                        probe: probe.clone(),
                    });
                }
                Some(entry_version) => {
                    let reason = format!(
                        "plugin entry_version {entry_version} is unsupported; \
                         this daemon supports {:?}",
                        crate::plugin::source::SUPPORTED_ENTRY_VERSIONS
                    );
                    log::warn!("plugin {}: {reason}", meta.id);
                    out.incompatible.push(PluginIncompat {
                        plugin_id: meta.id.clone(),
                        reason,
                    });
                }
                None => {
                    let reason = "plugin.entry requires plugin.entry_version".to_string();
                    log::warn!("plugin {}: {reason}", meta.id);
                    out.incompatible.push(PluginIncompat {
                        plugin_id: meta.id.clone(),
                        reason,
                    });
                }
            }
        } else if meta.entry_version.is_some() {
            log::warn!(
                "plugin {}: plugin.entry_version ignored without plugin.entry",
                meta.id
            );
        }

        for (component, definition) in manifest.web_helpers {
            let error = definition
                .validate(&component)
                .err()
                .map(|error| error.to_string());
            out.web_helpers.push(WebHelperDef {
                id: format!("{}/{component}", meta.id),
                plugin_id: meta.id.clone(),
                package_root: plugin_dir.clone(),
                plugin_version: meta.version.clone(),
                plugin_system: meta.system,
                bin: Some(resolve_rel(&plugin_dir, definition.bin)),
                args: definition.args,
                label: definition.label.resolve(&meta.id),
                error,
            });
        }

        for (name, mut def) in manifest.renderers {
            def.name = name;
            def.plugin_id = meta.id.clone();
            def.plugin_version = meta.version.clone();
            def.plugin_system = meta.system;
            def.bin = resolve_rel(&plugin_dir, def.bin);
            if def.legacy_events.is_some() {
                log::error!(
                    "renderer {}: manifest field `events` was removed; register optional events at runtime",
                    def.name
                );
                continue;
            }
            let invalid_text = def.settings.iter().find_map(|(key, setting)| {
                for (field, value) in [
                    ("label", setting.label.as_ref()),
                    ("description", setting.description.as_ref()),
                    ("group_label", setting.group_label.as_ref()),
                ] {
                    if value.is_some_and(|value| !value.is_valid()) {
                        return Some(format!(
                            "renderer {} setting {key}.{field} requires a non-empty msgid",
                            def.name
                        ));
                    }
                }
                None
            });
            if let Some(error) = invalid_text {
                log::error!("{error}");
                continue;
            }
            let invalid_type_label = def.type_labels.iter().find_map(|(wp_type, label)| {
                if !label.is_valid() {
                    return Some(format!(
                        "renderer {} type_labels.{wp_type} requires a non-empty msgid",
                        def.name
                    ));
                }
                if !def.types.contains(wp_type) {
                    return Some(format!(
                        "renderer {} type_labels.{wp_type} labels a type the renderer does not declare",
                        def.name
                    ));
                }
                None
            });
            if let Some(error) = invalid_type_label {
                log::error!("{error}");
                continue;
            }
            for (key, setting) in &def.settings {
                if setting.label.is_none() && setting.label_key.is_some() {
                    log::warn!(
                        "renderer {} setting {key}: label_key is deprecated; use label = {{ msgid = \"...\" }}",
                        def.name
                    );
                }
                if setting.description.is_none() && setting.description_key.is_some() {
                    log::warn!(
                        "renderer {} setting {key}: description_key is deprecated; use description = {{ msgid = \"...\" }}",
                        def.name
                    );
                }
            }
            log::info!(
                "loaded renderer component: {} (plugin {}, types: {:?})",
                def.name,
                meta.id,
                def.types,
            );
            out.renderers.push(def);
        }

        log::info!(
            "loaded plugin: {} ({}) v{} ({} files)",
            meta.name.text(),
            meta.id,
            meta.version,
            meta.files.len()
        );
        out.plugins.push(meta);
    }
    out
}

/// Join `p` against `base` when relative; pass through when absolute.
fn resolve_rel(base: &Path, p: PathBuf) -> PathBuf {
    normalize_path(&if p.is_relative() { base.join(p) } else { p })
}

pub fn scan_plugin_roots(roots: &[PluginRoot]) -> PluginScan {
    let mut scan = PluginScan::default();
    for system in [true, false] {
        for root in roots.iter().filter(|root| root.system == system) {
            if root.dir.is_dir() {
                scan.merge(scan_plugins(&root.dir, root.system));
            }
        }
    }
    select_active_plugins(scan)
}

fn select_active_plugins(mut scan: PluginScan) -> PluginScan {
    let mut selected_by_id: HashMap<String, usize> = HashMap::new();
    let mut inactive_system = BTreeSet::new();
    let mut inactive_user = BTreeSet::new();

    for (idx, meta) in scan.plugins.iter().enumerate() {
        let Some(&current_idx) = selected_by_id.get(&meta.id) else {
            selected_by_id.insert(meta.id.clone(), idx);
            continue;
        };
        let current = &scan.plugins[current_idx];
        if plugin_priority(meta, current).is_gt() {
            record_inactive(current, &mut inactive_system, &mut inactive_user);
            selected_by_id.insert(meta.id.clone(), idx);
        } else {
            record_inactive(meta, &mut inactive_system, &mut inactive_user);
        }
    }

    let active_keys: HashSet<(String, String, bool)> = selected_by_id
        .values()
        .map(|idx| {
            let meta = &scan.plugins[*idx];
            (meta.id.clone(), meta.version.clone(), meta.system)
        })
        .collect();

    let active_roots: HashSet<PathBuf> = selected_by_id
        .values()
        .map(|idx| scan.plugins[*idx].root.clone())
        .collect();
    let mut plugin_index = 0;
    scan.plugins.retain(|meta| {
        let selected = selected_by_id.get(&meta.id) == Some(&plugin_index);
        plugin_index += 1;
        selected
    });
    let mut helper_ids = HashSet::new();
    scan.web_helpers.retain(|helper| {
        active_roots.contains(&helper.package_root)
            && active_keys.contains(&(
                helper.plugin_id.clone(),
                helper.plugin_version.clone(),
                helper.plugin_system,
            ))
            && helper_ids.insert(helper.id.clone())
    });
    scan.entries.retain(|e| {
        active_keys.contains(&(
            e.plugin_id.clone(),
            e.plugin_version.clone(),
            e.plugin_system,
        ))
    });
    scan.renderers.retain(|r| {
        active_keys.contains(&(
            r.plugin_id.clone(),
            r.plugin_version.clone(),
            r.plugin_system,
        ))
    });
    // Only report a refusal for a plugin that actually won the id: a shadowed
    // copy is already accounted for as inactive.
    let retained: HashSet<String> = scan.plugins.iter().map(|m| m.id.clone()).collect();
    scan.incompatible
        .retain(|i| retained.contains(&i.plugin_id));

    scan.inactive_system = inactive_system.into_iter().collect();
    scan.inactive_user = inactive_user.into_iter().collect();
    scan
}

fn record_inactive(
    meta: &PluginMeta,
    inactive_system: &mut BTreeSet<String>,
    inactive_user: &mut BTreeSet<String>,
) {
    if meta.system {
        inactive_system.insert(meta.id.clone());
    } else {
        inactive_user.insert(meta.id.clone());
    }
}

fn plugin_priority(a: &PluginMeta, b: &PluginMeta) -> Ordering {
    let version = version_cmp(&a.version, &b.version);
    if !version.is_eq() {
        return version;
    }
    match (a.system, b.system) {
        (false, true) => Ordering::Greater,
        (true, false) => Ordering::Less,
        _ => Ordering::Equal,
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

/// Return the standard scan roots (bundled + XDG) for a given subdirectory
/// name (e.g. `"plugins"` or `"displays"`).
pub fn standard_plugin_roots(subdir: &str) -> Vec<PluginRoot> {
    let mut roots = Vec::new();

    // Bundled: <exec>/../share/waywallen/<subdir>/
    if let Ok(exe) = std::env::current_exe() {
        if let Some(parent) = exe.parent() {
            if let Some(prefix) = parent.parent() {
                roots.push(PluginRoot::system(
                    prefix.join("share/waywallen").join(subdir),
                ));
            }
        }
    }

    // User-local: $XDG_DATA_HOME/waywallen/<subdir>/
    let xdg = std::env::var_os("XDG_DATA_HOME")
        .map(PathBuf::from)
        .unwrap_or_else(|| {
            let home = std::env::var_os("HOME").unwrap_or_default();
            PathBuf::from(home).join(".local/share")
        });
    roots.push(PluginRoot::user(xdg.join("waywallen").join(subdir)));

    roots
}

pub fn standard_plugin_dirs(subdir: &str) -> Vec<PathBuf> {
    standard_plugin_roots(subdir)
        .into_iter()
        .map(|root| root.dir)
        .collect()
}

fn normalize_path(path: &Path) -> PathBuf {
    let mut out = PathBuf::new();
    for component in path.components() {
        match component {
            Component::Prefix(prefix) => out.push(prefix.as_os_str()),
            Component::RootDir => out.push(component.as_os_str()),
            Component::CurDir => {}
            Component::Normal(part) => out.push(part),
            Component::ParentDir => {
                let last = out.components().next_back();
                if matches!(last, Some(Component::Normal(_))) {
                    out.pop();
                } else if !matches!(last, Some(Component::RootDir | Component::Prefix(_))) {
                    out.push("..");
                }
            }
        }
    }
    if out.as_os_str().is_empty() {
        PathBuf::from(".")
    } else {
        out
    }
}

// ---------------------------------------------------------------------------
// Tests

#[cfg(test)]
mod schema_tests {
    use super::*;

    #[tokio::test]
    async fn probe_declaration_is_bound_to_the_loaded_source() {
        let root = tempfile::tempdir().unwrap();
        let plugin = root.path().join("org.test.probe");
        std::fs::create_dir(&plugin).unwrap();
        std::fs::write(plugin.join("plugin.toml"), "[plugin]\nid='org.test.probe'\nname='Probe'\nentry='main.lua'\nentry_version=4\n[plugin.probe]\nentry='probe.lua'\nversion=1\ntypes=['scene']\n").unwrap();
        std::fs::write(
            plugin.join("files.txt"),
            "plugin.toml\nfiles.txt\nmain.lua\nprobe.lua\n",
        )
        .unwrap();
        std::fs::write(plugin.join("main.lua"),"return {info=function() return {name='probe-source',capabilities={source={types={'scene'},scan=true}}} end,source={scan=function() return {} end}}").unwrap();
        std::fs::write(
            plugin.join("probe.lua"),
            "return {probe=function() return {width=1,height=1} end}",
        )
        .unwrap();
        let scan = scan_plugins(root.path(), false);
        assert_eq!(scan.entries.len(), 1);
        let manager = crate::plugin::source::SourceManager::with_state_store(
            crate::plugin::state_store::PluginStateStore::new(
                root.path().join("state"),
                root.path().join("legacy"),
            ),
        )
        .unwrap();
        assert_eq!(
            manager.load_entry(&scan.entries[0]).unwrap(),
            "probe-source"
        );
        let service = crate::probe::media::ProbeService::with_tool(None);
        service.replace_programs(manager.probe_programs());
        let programs = service.prepare_programs().await.unwrap();
        assert!(programs
            .input_kind("probe-source", "scene", "")
            .unwrap()
            .starts_with("lua:"));
        assert_eq!(
            programs.input_kind("probe-source", "video", "").as_deref(),
            Some("media")
        );
        std::fs::remove_file(plugin.join("probe.lua")).unwrap();
        let invalid = scan_plugins(root.path(), false);
        assert!(invalid.entries.is_empty());
        assert_eq!(invalid.incompatible.len(), 1);
    }

    fn write_test_plugin(plugins_dir: &Path, id: &str) {
        let plugin_dir = plugins_dir.join(id);
        std::fs::create_dir_all(&plugin_dir).unwrap();
        std::fs::write(
            plugin_dir.join("plugin.toml"),
            format!(
                r#"[plugin]
id = "{id}"
name = "{id}"
version = "1.0.0"

[renderers.test]
bin = "../bin/renderer"
types = ["image"]
"#
            ),
        )
        .unwrap();
        std::fs::write(plugin_dir.join("files.txt"), "plugin.toml\nfiles.txt\n").unwrap();
    }

    fn plugin_meta(id: &str, version: &str, system: bool) -> PluginMeta {
        PluginMeta {
            id: id.to_string(),
            name: ManifestText::Raw(id.to_string()),
            version: version.to_string(),
            update: None,
            entry: None,
            entry_version: None,
            prepare: None,
            probe: None,
            i18n: None,
            files: Vec::new(),
            system,
            translations: Vec::new(),
            root: PathBuf::new(),
        }
    }

    fn renderer(id: &str, version: &str, system: bool, name: &str) -> RendererDef {
        RendererDef {
            name: name.to_string(),
            plugin_id: id.to_string(),
            plugin_version: version.to_string(),
            plugin_system: system,
            bin: PathBuf::from("/dev/null"),
            args: Vec::new(),
            types: vec!["image".to_string()],
            type_labels: Default::default(),
            priority: 100,
            activity: RendererActivityMode::OnDemand,
            spawn_version: None,
            extras: Vec::new(),
            settings: Default::default(),
            legacy_events: None,
        }
    }

    #[test]
    fn auto_resolution_policy_respects_the_schema_and_default() {
        let mut def = renderer("test", "1", false, "image");
        let mut setting = test_setting(SettingType::I32, toml::Value::Integer(-2), true);
        setting.choices = Some(["-2", "0", "1", "2", "3", "4"].map(String::from).to_vec());
        def.settings.insert("resolution".into(), setting);
        assert_eq!(
            def.resolution_policy(&HashMap::new()).unwrap(),
            ResolutionPolicy::Auto
        );
        for fixed in ["0", "1", "2", "3", "4"] {
            assert_eq!(
                def.resolution_policy(&HashMap::from([("resolution".into(), fixed.into())]))
                    .unwrap(),
                ResolutionPolicy::Renderer
            );
        }
        let auto = HashMap::from([("resolution".into(), "-2".into())]);
        assert_eq!(
            def.resolution_policy(&auto).unwrap(),
            ResolutionPolicy::Auto
        );
        for invalid in ["-1", "5", "-3"] {
            assert!(def
                .resolution_policy(&HashMap::from([("resolution".into(), invalid.into())]))
                .is_err());
        }
        def.settings.get_mut("resolution").unwrap().min = Some(toml::Value::Integer(0));
        def.settings.get_mut("resolution").unwrap().max = Some(toml::Value::Integer(4));
        def.settings.get_mut("resolution").unwrap().choices = None;
        def.settings.get_mut("resolution").unwrap().default = toml::Value::Integer(0);
        assert!(def.resolution_policy(&auto).is_err());
        assert_eq!(
            def.resolution_policy(&HashMap::new()).unwrap(),
            ResolutionPolicy::Renderer
        );
        assert_eq!(
            def.resolution_policy(&HashMap::from([("resolution".into(), "4".into())]))
                .unwrap(),
            ResolutionPolicy::Renderer
        );
    }

    #[test]
    fn renderer_settings_reject_mixed_constraints() {
        let renderer = r#"
            bin = "renderer"
            types = ["image"]
            [settings.resolution]
            type = "i32"
            default = 0
        "#;
        for constraint in ["min = 0", "max = 4", "step = 1"] {
            let range = format!("{renderer}\n{constraint}");
            assert!(toml::from_str::<RendererDef>(&range).is_ok());
            for choices in ["choices = [\"0\", \"1\"]", "choices = []"] {
                let error =
                    toml::from_str::<RendererDef>(&format!("{range}\n{choices}")).unwrap_err();
                assert!(error
                    .to_string()
                    .contains("cannot combine choices with min, max or step"));
            }
        }
        assert!(
            toml::from_str::<RendererDef>(&format!("{renderer}\nchoices = [\"0\", \"1\"]")).is_ok()
        );
        assert!(toml::from_str::<RendererDef>(renderer).is_ok());

        let mut setting = test_setting(SettingType::I32, toml::Value::Integer(0), true);
        setting.choices = Some(vec!["0".into()]);
        setting.step = Some(toml::Value::Integer(1));
        assert!(matches!(
            coerce_and_validate("resolution", "0", &setting),
            Err(ValidationError::MixedConstraints { .. })
        ));
    }

    #[test]
    fn local_renderer_resolution_defaults_and_custom_extent() {
        for source in [
            include_str!("../../plugins/org.waywallen.image/plugin.toml"),
            include_str!("../../plugins/org.waywallen.video/plugin.toml"),
            include_str!("../../plugins/org.waywallen.gltf/plugin.toml"),
        ] {
            let manifest: PluginManifest = toml::from_str(source).unwrap();
            for renderer in manifest.renderers.values() {
                let resolution = &renderer.settings["resolution"];
                assert!(
                    resolution.min.is_none()
                        && resolution.max.is_none()
                        && resolution.step.is_none()
                );
                for invalid in ["-3", "5"] {
                    assert!(coerce_and_validate("resolution", invalid, resolution).is_err());
                }
                assert_eq!(
                    renderer.resolution_policy(&HashMap::new()).unwrap(),
                    ResolutionPolicy::Auto
                );
                assert_eq!(
                    renderer
                        .resolution_policy(&HashMap::from([("resolution".into(), "-1".into())]))
                        .unwrap(),
                    ResolutionPolicy::Renderer
                );
                let extent = &renderer.settings["custom_extent"];
                assert!(extent.identity);
                assert_eq!(setting_default_value(extent), "1080");
                for valid in ["1", "540", "1080", "8192"] {
                    assert_eq!(
                        coerce_and_validate("custom_extent", valid, extent).unwrap(),
                        valid
                    );
                }
                for invalid in ["0", "-1", "8193"] {
                    assert!(coerce_and_validate("custom_extent", invalid, extent).is_err());
                }
            }
        }
    }

    #[test]
    fn gltf_renderer_manifest_settings() {
        let manifest: PluginManifest =
            toml::from_str(include_str!("../../plugins/org.waywallen.gltf/plugin.toml")).unwrap();
        assert_eq!(manifest.plugin.id, "org.waywallen.gltf");
        let renderer = &manifest.renderers["waywallen-gltf"];
        assert_eq!(renderer.spawn_version, Some(10));
        assert_eq!(renderer.types, vec![WallpaperType::from("gltf")]);
        for (key, expected) in [
            ("fps", "30"),
            ("exposure", "1"),
            ("fxaa", "auto"),
            ("animation", "0"),
            ("loop", "true"),
        ] {
            let setting = &renderer.settings[key];
            assert_eq!(setting_default_value(setting), expected);
            assert!(coerce_and_validate(key, expected, setting).is_ok());
        }
        for (key, value) in [
            ("fps", "0"),
            ("fps", "241"),
            ("exposure", "0"),
            ("exposure", "17"),
            ("animation", "-2"),
        ] {
            assert!(coerce_and_validate(key, value, &renderer.settings[key]).is_err());
        }
        assert_eq!(
            coerce_and_validate("animation", "-1", &renderer.settings["animation"]).unwrap(),
            "-1"
        );
        let fxaa = &renderer.settings["fxaa"];
        for value in ["on", "off"] {
            assert_eq!(coerce_and_validate("fxaa", value, fxaa).unwrap(), value);
        }
        assert!(coerce_and_validate("fxaa", "invalid", fxaa).is_err());
        assert!(!fxaa.identity);
        assert!(!renderer.settings["exposure"].identity);
        assert!(!renderer.settings["animation"].identity);
        assert!(!renderer.settings["loop"].identity);
    }

    fn test_setting(ty: SettingType, default: toml::Value, identity: bool) -> SettingDef {
        SettingDef {
            ty,
            default,
            identity,
            label_key: None,
            description_key: None,
            label: None,
            description: None,
            group_label: None,
            min: None,
            max: None,
            step: None,
            choices: None,
            group: None,
            order: None,
        }
    }

    #[test]
    fn manifest_preserves_legacy_events_for_rejection() {
        let src = r#"
            [plugin]
            id = "org.waywallen.wallpaper-engine"
            name = "Wallpaper Engine"
            update = "https://example.org/owe/update.json"

            [renderers.wescene-renderer]
            bin = "bin/waywallen-wescene-renderer"
            types = ["scene"]
            events = ["pointer", "mpris"]
        "#;
        let m: PluginManifest = toml::from_str(src).expect("parses");
        assert_eq!(
            m.plugin.update.as_deref(),
            Some("https://example.org/owe/update.json")
        );
        let r = &m.renderers["wescene-renderer"];
        assert_eq!(
            r.legacy_events,
            Some(vec!["pointer".to_string(), "mpris".to_string()])
        );
    }

    #[test]
    fn scan_rejects_renderer_with_legacy_events() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("plugins");
        write_test_plugin(&plugins, "org.test.legacy");
        std::fs::write(
            plugins.join("org.test.legacy/plugin.toml"),
            r#"[plugin]
id = "org.test.legacy"
name = "Legacy"

[renderers.test]
bin = "bin/renderer"
types = ["image"]
events = ["pointer"]
"#,
        )
        .unwrap();

        let scan = scan_plugin_roots(&[PluginRoot::system(plugins)]);
        assert_eq!(scan.plugins.len(), 1);
        assert!(scan.renderers.is_empty());
    }

    /// Writes a plugin whose manifest declares a Lua entry at `entry_version`.
    fn write_entry_plugin(plugins_dir: &Path, id: &str, entry_version: Option<u32>) {
        write_test_plugin(plugins_dir, id);
        let declared = match entry_version {
            Some(v) => format!("entry_version = {v}\n"),
            None => String::new(),
        };
        std::fs::write(
            plugins_dir.join(id).join("plugin.toml"),
            format!(
                r#"[plugin]
id = "{id}"
name = "{id}"
version = "1.0.0"
entry = "main.lua"
{declared}"#
            ),
        )
        .unwrap();
    }

    #[test]
    fn scan_skips_only_the_user_staging_directory() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("plugins");
        let ids = [
            ".dotplugin",
            ".install-backup-0000",
            ".install-copy-0000",
            ".install-tmp-0000",
            "org.test.real",
        ];
        for id in ids {
            write_test_plugin(&plugins, id);
        }
        write_test_plugin(&plugins, ".install-tmp");

        let user = scan_plugin_roots(&[PluginRoot::user(&plugins)]);
        let mut scanned: Vec<_> = user.plugins.iter().map(|p| p.id.as_str()).collect();
        scanned.sort_unstable();
        assert_eq!(scanned, ids);

        let system = scan_plugin_roots(&[PluginRoot::system(plugins)]);
        assert!(system.plugins.iter().any(|p| p.id == ".install-tmp"));
    }

    #[test]
    fn scan_reports_unsupported_entry_version_instead_of_queueing_it() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("plugins");
        // 2 predates SUPPORTED_ENTRY_VERSIONS; loading it could only ever fail.
        write_entry_plugin(&plugins, "org.test.oldabi", Some(2));

        let scan = scan_plugin_roots(&[PluginRoot::system(plugins)]);

        assert_eq!(scan.plugins.len(), 1);
        assert!(
            scan.entries.is_empty(),
            "an entry that cannot be served must not be queued as if it could"
        );
        assert_eq!(scan.incompatible.len(), 1);
        let reason = &scan.incompatible[0].reason;
        assert!(
            reason.contains('2'),
            "reason should name what was declared: {reason}"
        );
        assert!(
            reason.contains(&format!(
                "{:?}",
                crate::plugin::source::SUPPORTED_ENTRY_VERSIONS
            )),
            "reason should name what the daemon supports: {reason}"
        );

        // The package view is what a client reads; it must not look healthy.
        let pkg = &scan.packages()[0];
        assert!(!pkg.has_entry);
        assert_eq!(pkg.incompat.as_deref(), Some(reason.as_str()));
    }

    #[test]
    fn scan_reports_entry_declared_without_a_version() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("plugins");
        write_entry_plugin(&plugins, "org.test.noabi", None);

        let scan = scan_plugin_roots(&[PluginRoot::system(plugins)]);

        assert!(scan.entries.is_empty());
        assert_eq!(scan.incompatible.len(), 1);
        assert_eq!(
            scan.packages()[0].incompat.as_deref(),
            Some("plugin.entry requires plugin.entry_version")
        );
    }

    #[test]
    fn scan_keeps_a_supported_entry_version_compatible() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("plugins");
        write_entry_plugin(
            &plugins,
            "org.test.currentabi",
            Some(crate::plugin::source::ENTRY_VERSION),
        );

        let scan = scan_plugin_roots(&[PluginRoot::system(plugins)]);

        assert_eq!(scan.entries.len(), 1);
        assert!(scan.incompatible.is_empty());
        let pkg = &scan.packages()[0];
        assert!(pkg.has_entry);
        assert!(pkg.incompat.is_none());
    }

    #[test]
    fn scan_plugin_roots_scans_system_before_user() {
        let tmp = tempfile::tempdir().unwrap();
        let system_plugins = tmp.path().join("system/plugins");
        let user_plugins = tmp.path().join("user/plugins");
        write_test_plugin(&system_plugins, "org.test.system");
        write_test_plugin(&user_plugins, "org.test.user");

        let scan = scan_plugin_roots(&[
            PluginRoot::user(user_plugins),
            PluginRoot::system(system_plugins),
        ]);

        let ids: Vec<_> = scan.plugins.iter().map(|p| p.id.as_str()).collect();
        assert_eq!(ids, vec!["org.test.system", "org.test.user"]);
    }

    #[test]
    fn scan_loads_only_declared_plugin_translations() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("plugins");
        let plugin_dir = plugins.join("org.test.localized");
        std::fs::create_dir_all(plugin_dir.join("i18n")).unwrap();
        std::fs::write(
            plugin_dir.join("plugin.toml"),
            r#"[plugin]
id = "org.test.localized"
name = "Localized"

[plugin.i18n]
directory = "i18n"
"#,
        )
        .unwrap();
        std::fs::write(
            plugin_dir.join("files.txt"),
            "plugin.toml\nfiles.txt\ni18n/zh-CN.po\ni18n/ru.po\n",
        )
        .unwrap();
        std::fs::write(plugin_dir.join("i18n/zh-CN.po"), b"zh").unwrap();
        std::fs::write(plugin_dir.join("i18n/ru.po"), b"ru").unwrap();
        std::fs::write(plugin_dir.join("i18n/de.po"), b"not declared").unwrap();

        let scan = scan_plugin_roots(&[PluginRoot::system(plugins)]);
        let documents = scan.translation_documents().unwrap();
        assert_eq!(scan.plugins.len(), 1);
        assert_eq!(documents.len(), 2);
        assert_eq!(documents[0].plugin_id, "org.test.localized");
        assert_eq!(documents[0].locale, "ru");
        assert_eq!(documents[0].po, b"ru");
        assert_eq!(documents[1].locale, "zh-CN");
        assert_eq!(documents[1].po, b"zh");
    }

    #[test]
    fn scan_rejects_translation_directory_escape() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("plugins");
        let plugin_dir = plugins.join("org.test.localized");
        std::fs::create_dir_all(&plugin_dir).unwrap();
        std::fs::write(
            plugin_dir.join("plugin.toml"),
            r#"[plugin]
id = "org.test.localized"
name = "Localized"

[plugin.i18n]
directory = "../i18n"
"#,
        )
        .unwrap();
        std::fs::write(plugin_dir.join("files.txt"), "plugin.toml\nfiles.txt\n").unwrap();

        let scan = scan_plugin_roots(&[PluginRoot::system(plugins)]);
        assert!(scan.plugins.is_empty());
        assert!(scan.translation_documents().unwrap().is_empty());
    }

    #[test]
    fn plugin_root_owner_and_paths_are_lexical() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("external/plugins");
        write_test_plugin(&plugins, "org.test.plugin");

        let root = PluginRoot::user(tmp.path().join("external/../external/plugins"));
        assert_eq!(root.dir, plugins);

        let scan = scan_plugin_roots(&[root]);
        assert_eq!(scan.plugins.len(), 1);
        assert!(!scan.plugins[0].system);
        assert_eq!(scan.renderers.len(), 1);
        assert!(!scan.renderers[0].plugin_system);
        assert_eq!(
            scan.renderers[0].bin,
            tmp.path().join("external/plugins/bin/renderer")
        );
    }

    #[test]
    fn user_plugin_wins_equal_version() {
        let scan = select_active_plugins(PluginScan {
            plugins: vec![
                plugin_meta("org.test.plugin", "1.0.0", true),
                plugin_meta("org.test.plugin", "1.0.0", false),
            ],
            renderers: vec![
                renderer("org.test.plugin", "1.0.0", true, "system-renderer"),
                renderer("org.test.plugin", "1.0.0", false, "user-renderer"),
            ],
            ..Default::default()
        });

        assert_eq!(scan.plugins.len(), 1);
        assert!(!scan.plugins[0].system);
        assert_eq!(scan.renderers.len(), 1);
        assert_eq!(scan.renderers[0].name, "user-renderer");
        assert_eq!(scan.inactive_system, vec!["org.test.plugin".to_string()]);
        assert!(scan.inactive_user.is_empty());
    }

    #[test]
    fn higher_system_version_wins_over_user() {
        let scan = select_active_plugins(PluginScan {
            plugins: vec![
                plugin_meta("org.test.plugin", "2.0.0", true),
                plugin_meta("org.test.plugin", "1.0.0", false),
            ],
            renderers: vec![
                renderer("org.test.plugin", "2.0.0", true, "system-renderer"),
                renderer("org.test.plugin", "1.0.0", false, "user-renderer"),
            ],
            ..Default::default()
        });

        assert_eq!(scan.plugins.len(), 1);
        assert!(scan.plugins[0].system);
        assert_eq!(scan.renderers.len(), 1);
        assert_eq!(scan.renderers[0].name, "system-renderer");
        assert_eq!(scan.inactive_user, vec!["org.test.plugin".to_string()]);
        assert!(scan.inactive_system.is_empty());
    }

    #[test]
    fn manifest_legacy_events_default_none() {
        let src = r#"
            [plugin]
            id = "org.waywallen.image"
            name = "Image"

            [renderers.waywallen-image]
            bin = "bin/waywallen-image-renderer"
            types = ["image"]
        "#;
        let m: PluginManifest = toml::from_str(src).expect("parses");
        assert!(m.renderers["waywallen-image"].legacy_events.is_none());
    }

    #[test]
    fn manifest_parses_type_labels() {
        let src = r#"
            [plugin]
            id = "org.waywallen.video"
            name = "Video"

            [renderers.waywallen-video]
            bin = "bin/waywallen-video-renderer"
            types = ["video"]
            type_labels = { video = { msgid = "Video" } }
        "#;
        let m: PluginManifest = toml::from_str(src).expect("manifest parses");
        let r = &m.renderers["waywallen-video"];
        assert_eq!(r.type_labels["video"].msgid, "Video");
    }

    #[test]
    fn manifest_name_accepts_a_msgid() {
        let src = r#"
            [plugin]
            id = "org.waywallen.video"
            name = { msgid = "Video" }
        "#;
        let m: PluginManifest = toml::from_str(src).expect("manifest parses");
        let name = m.plugin.name.resolve(&m.plugin.id);
        assert!(name.is_translated());
        assert_eq!(name.text(), "Video");

        let plain: PluginManifest =
            toml::from_str("[plugin]\nid = \"org.test\"\nname = \"Test\"\n").unwrap();
        assert!(!plain.plugin.name.resolve("org.test").is_translated());
        assert_eq!(plain.plugin.name.text(), "Test");
    }

    #[test]
    fn manifest_without_type_labels_stays_empty() {
        let src = r#"
            [plugin]
            id = "org.waywallen.image"
            name = "Image"

            [renderers.waywallen-image]
            bin = "bin/waywallen-image-renderer"
            types = ["image"]
        "#;
        let m: PluginManifest = toml::from_str(src).expect("manifest parses");
        assert!(m.renderers["waywallen-image"].type_labels.is_empty());
    }

    #[test]
    fn type_label_resolves_against_the_owning_plugin() {
        let mut def = renderer("org.test.video", "1.0.0", false, "video");
        def.types = vec!["video".to_string()];
        def.type_labels.insert(
            "video".to_string(),
            LocalizedTextDef {
                msgid: "Video".to_string(),
            },
        );
        let mut registry = RendererRegistry::new();
        registry.register(def);

        let label = registry.type_label("video").expect("label");
        let message = label.message().expect("plugin message");
        assert_eq!(message.plugin_id, "org.test.video");
        assert_eq!(message.msgid, "Video");
    }

    #[test]
    fn type_label_absent_when_no_renderer_names_the_type() {
        // A manifest written before type_labels existed: the caller gets
        // nothing and shows the key, exactly as it did before.
        let mut def = renderer("org.test.image", "1.0.0", false, "image");
        def.types = vec!["image".to_string()];
        let mut registry = RendererRegistry::new();
        registry.register(def);

        assert!(registry.type_label("image").is_none());
        assert!(registry.type_label("nothing-serves-this").is_none());
    }

    #[test]
    fn type_label_prefers_the_higher_priority_renderer() {
        let mut low = renderer("org.test.low", "1.0.0", false, "low");
        low.types = vec!["video".to_string()];
        low.priority = 10;
        low.type_labels.insert(
            "video".to_string(),
            LocalizedTextDef {
                msgid: "Low".to_string(),
            },
        );
        let mut high = renderer("org.test.high", "1.0.0", false, "high");
        high.types = vec!["video".to_string()];
        high.priority = 100;
        high.type_labels.insert(
            "video".to_string(),
            LocalizedTextDef {
                msgid: "High".to_string(),
            },
        );

        let mut registry = RendererRegistry::new();
        registry.register(low);
        registry.register(high);

        let label = registry.type_label("video").expect("label");
        assert_eq!(label.message().expect("message").msgid, "High");
    }

    #[test]
    fn manifest_parses_entry_extras_and_settings() {
        // End-to-end: plugin.toml to Lua entry metadata and RendererDef.
        // Wire-level details are asserted by focused tests elsewhere.
        let src = r#"
            [plugin]
            id = "org.waywallen.mpv"
            name = "mpv"
            entry = "mpv.lua"
            entry_version = 4

            [renderers.waywallen-mpv]
            bin = "bin/waywallen-mpv-renderer"
            args = ["--renderer"]
            types = ["video"]
            priority = 100
            spawn_version = 1
            extras = ["subtitle"]

            [renderers.waywallen-mpv.settings]
            loop_file = { type = "string", default = "inf",  identity = false }
            hwdec     = { type = "string", default = "auto", identity = false }
        "#;
        let m: PluginManifest = toml::from_str(src).expect("manifest parses");
        assert_eq!(m.plugin.entry.as_ref().unwrap(), &PathBuf::from("mpv.lua"));
        assert_eq!(m.plugin.entry_version, Some(4));
        let r = &m.renderers["waywallen-mpv"];
        assert_eq!(r.args, ["--renderer"]);
        assert_eq!(r.spawn_version, Some(1));
        assert_eq!(r.extras, vec!["subtitle".to_string()]);
        assert_eq!(r.settings.len(), 2);
    }

    #[test]
    fn coerce_and_validate_u32_in_range() {
        let s = SettingDef {
            min: Some(toml::Value::Integer(0)),
            max: Some(toml::Value::Integer(100)),
            ..test_setting(SettingType::U32, toml::Value::Integer(50), false)
        };
        assert_eq!(coerce_and_validate("volume", "75", &s).unwrap(), "75");
        // boundaries inclusive
        assert_eq!(coerce_and_validate("volume", "0", &s).unwrap(), "0");
        assert_eq!(coerce_and_validate("volume", "100", &s).unwrap(), "100");
    }

    #[test]
    fn coerce_and_validate_u32_out_of_range_errors() {
        let s = SettingDef {
            min: Some(toml::Value::Integer(0)),
            max: Some(toml::Value::Integer(100)),
            ..test_setting(SettingType::U32, toml::Value::Integer(50), false)
        };
        let err = coerce_and_validate("volume", "500", &s).expect_err("must error");
        assert!(matches!(err, ValidationError::OutOfRange { ref key, .. } if key == "volume"));
    }

    #[test]
    fn coerce_and_validate_i32_in_range() {
        let s = SettingDef {
            min: Some(toml::Value::Integer(-1)),
            max: Some(toml::Value::Integer(4)),
            ..test_setting(SettingType::I32, toml::Value::Integer(2), false)
        };
        assert_eq!(coerce_and_validate("resolution", "-1", &s).unwrap(), "-1");
        assert_eq!(coerce_and_validate("resolution", "4", &s).unwrap(), "4");
        assert!(matches!(
            coerce_and_validate("resolution", "-2", &s),
            Err(ValidationError::OutOfRange { .. })
        ));
    }

    #[test]
    fn coerce_and_validate_f32_bounds() {
        let s = SettingDef {
            min: Some(toml::Value::Float(0.0)),
            max: Some(toml::Value::Float(1.5)),
            ..test_setting(SettingType::F32, toml::Value::Float(1.0), false)
        };
        assert!(coerce_and_validate("ratio", "0.75", &s).is_ok());
        assert!(matches!(
            coerce_and_validate("ratio", "2.0", &s),
            Err(ValidationError::OutOfRange { .. })
        ));
        assert!(matches!(
            coerce_and_validate("ratio", "-0.1", &s),
            Err(ValidationError::OutOfRange { .. })
        ));
    }

    #[test]
    fn coerce_and_validate_choices_hit_and_miss() {
        let s = SettingDef {
            choices: Some(vec!["auto".into(), "vaapi".into(), "nvdec".into()]),
            ..test_setting(
                SettingType::String,
                toml::Value::String("auto".into()),
                false,
            )
        };
        assert_eq!(coerce_and_validate("hwdec", "vaapi", &s).unwrap(), "vaapi");
        let err = coerce_and_validate("hwdec", "ssh", &s).expect_err("must error");
        assert!(matches!(
            err,
            ValidationError::BadChoice { ref key, .. } if key == "hwdec"
        ));
    }

    #[test]
    fn coerce_and_validate_bad_type_errors() {
        let s = test_setting(SettingType::U32, toml::Value::Integer(0), false);
        let err = coerce_and_validate("fps", "lots", &s).expect_err("must error");
        assert!(matches!(err, ValidationError::BadSettingType { .. }));
    }

    fn entry(id: &str) -> EntryRef {
        EntryRef {
            plugin_id: id.to_string(),
            plugin_version: "1.0.0".to_string(),
            plugin_system: true,
            entry: PathBuf::from("/dev/null"),
            entry_version: 7,
            prepare: None,
            probe: None,
        }
    }

    fn scan_of_two() -> PluginScan {
        PluginScan {
            plugins: vec![
                plugin_meta("org.test.source", "1.0.0", true),
                plugin_meta("org.test.renderer", "1.0.0", true),
            ],
            entries: vec![entry("org.test.source")],
            renderers: vec![renderer("org.test.renderer", "1.0.0", true, "test")],
            ..PluginScan::default()
        }
    }

    #[test]
    fn disabled_plugins_stay_listed_but_load_nothing() {
        let mut scan = scan_of_two();
        scan.disable(&BTreeSet::from([
            "org.test.source".to_string(),
            "org.test.renderer".to_string(),
            "org.test.not-installed".to_string(),
        ]));

        assert!(scan.entries.is_empty());
        assert!(scan.renderers.is_empty());
        assert_eq!(scan.disabled_entries.len(), 1);
        assert_eq!(scan.disabled_renderers.len(), 1);
        assert_eq!(
            scan.disabled.iter().map(String::as_str).collect::<Vec<_>>(),
            ["org.test.renderer", "org.test.source"]
        );
        let packages = scan.packages();
        assert_eq!(packages.len(), 2);
        assert!(packages.iter().all(|p| p.disabled));
        let source = packages.iter().find(|p| p.id == "org.test.source").unwrap();
        assert!(
            source.has_entry,
            "a disabled source still reports its entry"
        );
    }

    #[test]
    fn disabling_one_plugin_leaves_the_others_alone() {
        let mut scan = scan_of_two();
        scan.disable(&BTreeSet::from(["org.test.source".to_string()]));
        assert!(scan.entries.is_empty());
        assert_eq!(scan.renderers.len(), 1);
        let packages = scan.packages();
        let renderer = packages
            .iter()
            .find(|p| p.id == "org.test.renderer")
            .unwrap();
        assert!(!renderer.disabled);

        let mut untouched = scan_of_two();
        untouched.disable(&BTreeSet::new());
        assert_eq!(untouched.entries.len(), 1);
        assert!(untouched.packages().iter().all(|p| !p.disabled));
    }

    #[test]
    fn a_disabled_renderer_is_never_resolved_but_explains_the_miss() {
        let mut registry = RendererRegistry::new();
        registry.register_disabled(renderer("org.test.renderer", "1.0.0", true, "test"));
        assert!(registry.resolve("image").is_none());
        assert!(registry.all_renderers().is_empty());
        assert!(matches!(
            registry.unresolved("image"),
            crate::error::Error::RendererPluginDisabled { ref ty, ref plugin_id }
                if ty == "image" && plugin_id == "org.test.renderer"
        ));
        assert!(matches!(
            registry.unresolved("video"),
            crate::error::Error::NoRendererForType(ref ty) if ty == "video"
        ));

        // Another enabled renderer for the type wins; nothing to explain.
        registry.register(renderer("org.test.other", "1.0.0", true, "other"));
        assert_eq!(registry.resolve("image").unwrap().name, "other");
        assert!(registry.disabled_for_type("image").is_none());
    }

    #[test]
    fn scanned_plugin_can_be_disabled_from_disk() {
        let tmp = tempfile::tempdir().unwrap();
        let plugins = tmp.path().join("plugins");
        write_test_plugin(&plugins, "org.test.image");
        let mut scan = scan_plugin_roots(&[PluginRoot::system(plugins)]);
        assert_eq!(scan.renderers.len(), 1);
        scan.disable(&BTreeSet::from(["org.test.image".to_string()]));
        assert!(scan.renderers.is_empty());
        assert!(scan.packages()[0].disabled);
    }
}
