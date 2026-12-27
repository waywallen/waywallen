pub(crate) mod browser_login;
pub(crate) mod browser_protocol;
pub(crate) mod catalog;
pub mod display_registry;
pub mod i18n;
pub mod installer;
pub(crate) mod qr_login;
pub mod renderer_registry;
pub mod source;
pub mod state_store;
pub mod update;
pub(crate) mod web_helper_registry;

/// The package that used to ship the Workshop source before it moved into the
/// daemon. Its saved session is migrated once, and its duplicate source is
/// tolerated so an in-place update keeps its renderers.
pub(crate) const LEGACY_WORKSHOP_PACKAGE: &str = "org.waywallen.open-wallpaper-engine";

/// The plugin id of the Workshop source that now ships with the daemon.
pub(crate) const BUILTIN_WORKSHOP_PLUGIN: &str = "org.waywallen.wallpaper-engine";
