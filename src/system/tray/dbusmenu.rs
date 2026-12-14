use std::collections::HashMap;
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::Arc;

use tokio::sync::Mutex;
use zbus::{interface, zvariant};
use zvariant::{OwnedValue, StructureBuilder, Value};

use super::i18n::tr;
use crate::application::{self, PlaybackAction, PlaybackControls};
use crate::DaemonContext;

/// Monotonically-increasing revision used in `GetLayout` replies and
/// `LayoutUpdated` signals. KDE Plasma dedupes signal-driven re-fetches
static LAYOUT_REVISION: AtomicU32 = AtomicU32::new(1);

fn bump_revision() -> u32 {
    LAYOUT_REVISION.fetch_add(1, Ordering::Relaxed) + 1
}

fn current_revision() -> u32 {
    LAYOUT_REVISION.load(Ordering::Relaxed)
}

const ID_ROOT: i32 = 0;
const ID_OPEN_UI: i32 = 1;
const ID_NEXT: i32 = 2;
const ID_PREV: i32 = 3;
const ID_SEP1: i32 = 4;
const ID_SHUFFLE: i32 = 11;
// Rotate submenu parent + radio leaves. Adding new presets means
// adding an id here and a row in `rotate_options`.
const ID_ROTATE: i32 = 20;
const ID_ROT_OFF: i32 = 21;
const ID_ROT_30S: i32 = 22;
const ID_ROT_1M: i32 = 23;
const ID_ROT_5M: i32 = 24;
const ID_ROT_15M: i32 = 25;
const ID_ROT_1H: i32 = 26;
const ID_ROT_CUSTOM: i32 = 28;
const ID_SEP_PL: i32 = 12;
const ID_PAUSE: i32 = 5;
const ID_MUTE: i32 = 27;
const ID_SEP2: i32 = 7;
const ID_RESCAN: i32 = 8;
const ID_SEP3: i32 = 9;
const ID_QUIT: i32 = 10;
const PLAYLIST_ID_STRIDE: i32 = 32;

/// Rotate submenu presets in display order. The leaf id and the
/// matching interval-in-seconds for `set_rotation_interval`.
fn rotate_options() -> &'static [(i32, &'static str, u32)] {
    &[
        (ID_ROT_OFF, "Off", 0),
        (ID_ROT_30S, "30 seconds", 30),
        (ID_ROT_1M, "1 minute", 60),
        (ID_ROT_5M, "5 minutes", 300),
        (ID_ROT_15M, "15 minutes", 900),
        (ID_ROT_1H, "1 hour", 3600),
    ]
}

#[derive(Clone)]
pub struct DBusMenu {
    app: Arc<DaemonContext>,
    model: Arc<Mutex<MenuModel>>,
}

impl DBusMenu {
    pub fn new(app: Arc<DaemonContext>) -> Self {
        Self {
            app,
            model: Arc::default(),
        }
    }

    async fn tree(&self) -> Item {
        self.model.lock().await.snapshot(&self.app).await
    }

    async fn dispatch_click(&self, id: i32) {
        let app = &self.app;
        match id {
            ID_OPEN_UI => {
                if !crate::open_or_raise_ui(app).await {
                    log::warn!("tray: open_ui failed");
                }
            }
            ID_NEXT => {
                if let Err(e) = application::step_active(app, 1).await {
                    log::warn!("tray next: {e}");
                }
            }
            ID_PREV => {
                if let Err(e) = application::step_active(app, -1).await {
                    log::warn!("tray previous: {e}");
                }
            }
            ID_PAUSE => {
                if let Err(e) = application::toggle_pause_all(app).await {
                    log::warn!("tray toggle pause: {e}");
                }
            }
            ID_MUTE => {
                if let Err(e) = application::toggle_mute_all(app).await {
                    log::warn!("tray toggle mute: {e}");
                }
            }
            ID_RESCAN => {
                if let Err(e) = application::rescan(app).await {
                    log::warn!("tray rescan: {e}");
                }
            }
            ID_QUIT => app.shutdown_now(),
            _ => {
                let tree = self.tree().await;
                if let Some(Kind::Toggle {
                    playlist, action, ..
                }) = tree.find(id).map(|item| &item.kind)
                {
                    if let Err(e) =
                        application::change_active_playback(app, *playlist, *action).await
                    {
                        log::warn!("tray playback: {e}");
                    }
                }
            }
        }
    }
}

type ItemStruct = (i32, HashMap<String, OwnedValue>, Vec<OwnedValue>);

#[interface(name = "com.canonical.dbusmenu")]
impl DBusMenu {
    #[zbus(property)]
    fn version(&self) -> u32 {
        3
    }

    #[zbus(property)]
    fn text_direction(&self) -> &str {
        "ltr"
    }

    #[zbus(property)]
    fn status(&self) -> &str {
        "normal"
    }

    #[zbus(property)]
    fn icon_theme_path(&self) -> Vec<String> {
        Vec::new()
    }

    async fn get_layout(
        &self,
        parent_id: i32,
        recursion_depth: i32,
        _property_names: Vec<String>,
    ) -> zbus::fdo::Result<(u32, ItemStruct)> {
        let tree = self.tree().await;
        let item = tree
            .find(parent_id)
            .ok_or_else(|| zbus::fdo::Error::Failed(format!("unknown id {parent_id}")))?;
        Ok((current_revision(), item.layout(recursion_depth)))
    }

    async fn get_group_properties(
        &self,
        ids: Vec<i32>,
        _property_names: Vec<String>,
    ) -> Vec<(i32, HashMap<String, OwnedValue>)> {
        let tree = self.tree().await;
        if ids.is_empty() {
            return tree.all_properties();
        }
        ids.into_iter()
            .filter_map(|id| tree.find(id).map(|item| (id, item.props())))
            .collect()
    }

    async fn get_property(&self, id: i32, name: String) -> zbus::fdo::Result<OwnedValue> {
        self.tree()
            .await
            .find(id)
            .and_then(|item| item.props().remove(&name))
            .ok_or_else(|| zbus::fdo::Error::Failed(format!("no such property {name}/{id}")))
    }

    async fn event(
        &self,
        id: i32,
        event_id: String,
        _data: OwnedValue,
        _timestamp: u32,
    ) -> zbus::fdo::Result<()> {
        if event_id == "clicked" {
            self.dispatch_click(id).await;
        }
        Ok(())
    }

    fn event_group(
        &self,
        events: Vec<(i32, String, OwnedValue, u32)>,
    ) -> zbus::fdo::Result<Vec<i32>> {
        let menu = self.clone();
        tokio::spawn(async move {
            for (id, kind, _, _) in events {
                if kind == "clicked" {
                    menu.dispatch_click(id).await;
                }
            }
        });
        Ok(Vec::new())
    }

    fn about_to_show(&self, _id: i32) -> bool {
        false
    }

    fn about_to_show_group(&self, _ids: Vec<i32>) -> (Vec<i32>, Vec<i32>) {
        (Vec::new(), Vec::new())
    }

    #[zbus(signal)]
    pub async fn items_properties_updated(
        ctxt: &zbus::SignalContext<'_>,
        updated: Vec<(i32, HashMap<String, OwnedValue>)>,
        removed: Vec<(i32, Vec<String>)>,
    ) -> zbus::Result<()>;

    #[zbus(signal)]
    pub async fn layout_updated(
        ctxt: &zbus::SignalContext<'_>,
        revision: u32,
        parent: i32,
    ) -> zbus::Result<()>;

    #[zbus(signal)]
    pub async fn item_activation_requested(
        ctxt: &zbus::SignalContext<'_>,
        id: i32,
        timestamp: u32,
    ) -> zbus::Result<()>;
}

pub async fn notify_menu_changed(app: &Arc<DaemonContext>) {
    // The menu lives on the tray's own connection; no tray, no menu.
    let conn = match app
        .tray
        .lock()
        .await
        .as_ref()
        .map(|t| t.connection().clone())
    {
        Some(c) => c,
        None => return,
    };
    let iface = match conn
        .object_server()
        .interface::<_, DBusMenu>(super::MENU_PATH)
        .await
    {
        Ok(i) => i,
        Err(_) => return,
    };

    let menu = iface.get().await;
    let mut model = menu.model.lock().await;
    let tree = model.snapshot(app).await;
    if model.last_notified.as_ref() == Some(&tree) {
        return;
    }
    let updates = tree.all_properties();
    model.last_notified = Some(tree);
    let revision = bump_revision();
    let _ = DBusMenu::items_properties_updated(iface.signal_context(), updates, Vec::new()).await;
    let _ = DBusMenu::layout_updated(iface.signal_context(), revision, ID_ROOT).await;
}

#[derive(Default)]
struct MenuModel {
    playlist_bases: HashMap<i64, i32>,
    next_base: i32,
    last_notified: Option<Item>,
}

impl MenuModel {
    async fn snapshot(&mut self, app: &Arc<DaemonContext>) -> Item {
        let controls = application::active_playback(app).await;
        let lifecycle = app.router.manual_lifecycle_state().await;
        self.build(controls, lifecycle.paused, lifecycle.muted)
    }

    fn build(&mut self, controls: Vec<PlaybackControls>, paused: bool, muted: bool) -> Item {
        let mut items = vec![
            Item::leaf(ID_OPEN_UI, tr("Open UI")),
            Item::leaf(ID_NEXT, tr("Next")),
            Item::leaf(ID_PREV, tr("Previous")),
            Item::separator(ID_SEP1),
        ];
        let grouped = controls.len() > 1;
        let mut bases = HashMap::new();
        for control in controls {
            let playlist = control.playlist.as_ref().map(|(id, _)| *id);
            // Never reuse a retired DBusMenu id for another playlist or the global queue.
            let base = playlist.map_or(0, |id| {
                let base = self.playlist_bases.get(&id).copied().unwrap_or_else(|| {
                    self.next_base += PLAYLIST_ID_STRIDE;
                    self.next_base
                });
                bases.insert(id, base);
                base
            });
            let shuffle = Item::toggle(
                base + ID_SHUFFLE,
                tr("Shuffle"),
                playlist,
                PlaybackAction::ToggleShuffle,
                control.shuffle,
            );
            let mut options = Vec::new();
            for &(id, label, secs) in rotate_options() {
                options.push(Item::toggle(
                    base + id,
                    tr(label),
                    playlist,
                    PlaybackAction::SetInterval(secs),
                    control.interval_secs == secs,
                ));
            }
            if !rotate_options()
                .iter()
                .any(|&(_, _, secs)| secs == control.interval_secs)
            {
                let secs = control.interval_secs;
                let label = format!("{:02}:{:02}:{:02}", secs / 3600, secs / 60 % 60, secs % 60);
                options.push(Item::toggle(
                    base + ID_ROT_CUSTOM,
                    label,
                    playlist,
                    PlaybackAction::SetInterval(secs),
                    true,
                ));
            }
            let rotate = Item::submenu(base + ID_ROTATE, tr("Rotate"), options);
            if let Some((_, name)) = control.playlist.filter(|_| grouped) {
                items.push(Item::submenu(base, name, vec![shuffle, rotate]));
            } else {
                items.extend([shuffle, rotate]);
            }
        }
        self.playlist_bases = bases;
        items.extend([
            Item::separator(ID_SEP_PL),
            Item::leaf(ID_PAUSE, pause_action_label(paused)),
            Item::leaf(ID_MUTE, mute_action_label(muted)),
            Item::separator(ID_SEP2),
            Item::leaf(ID_RESCAN, tr("Rescan")),
            Item::separator(ID_SEP3),
            Item::leaf(ID_QUIT, tr("Quit")),
        ]);
        Item::submenu(ID_ROOT, "", items)
    }
}

#[derive(Debug, PartialEq, Eq)]
struct Item {
    id: i32,
    label: String,
    kind: Kind,
}

#[derive(Debug, PartialEq, Eq)]
enum Kind {
    Action,
    Separator,
    Submenu(Vec<Item>),
    Toggle {
        playlist: Option<i64>,
        action: PlaybackAction,
        checked: bool,
    },
}

impl Item {
    fn leaf(id: i32, label: &str) -> Self {
        Self {
            id,
            label: label.into(),
            kind: Kind::Action,
        }
    }

    fn separator(id: i32) -> Self {
        Self {
            id,
            label: String::new(),
            kind: Kind::Separator,
        }
    }

    fn submenu(id: i32, label: impl Into<String>, items: Vec<Item>) -> Self {
        Self {
            id,
            label: label.into(),
            kind: Kind::Submenu(items),
        }
    }

    fn toggle(
        id: i32,
        label: impl Into<String>,
        playlist: Option<i64>,
        action: PlaybackAction,
        checked: bool,
    ) -> Self {
        Self {
            id,
            label: label.into(),
            kind: Kind::Toggle {
                playlist,
                action,
                checked,
            },
        }
    }

    fn children(&self) -> &[Item] {
        match &self.kind {
            Kind::Submenu(items) => items,
            _ => &[],
        }
    }

    fn find(&self, id: i32) -> Option<&Item> {
        if self.id == id {
            return Some(self);
        }
        self.children().iter().find_map(|item| item.find(id))
    }

    fn props(&self) -> HashMap<String, OwnedValue> {
        let mut props = HashMap::new();
        let mut set = |key: &str, value: Value<'_>| {
            props.insert(key.to_owned(), OwnedValue::try_from(value).unwrap());
        };
        if self.id != ID_ROOT {
            set("enabled", true.into());
            set("visible", true.into());
        }
        if !self.label.is_empty() {
            set("label", self.label.as_str().into());
        }
        match self.kind {
            Kind::Separator => set("type", "separator".into()),
            Kind::Submenu(_) => set("children-display", "submenu".into()),
            Kind::Toggle {
                action, checked, ..
            } => {
                let kind = match action {
                    PlaybackAction::ToggleShuffle => "checkmark",
                    PlaybackAction::SetInterval(_) => "radio",
                };
                set("toggle-type", kind.into());
                set("toggle-state", i32::from(checked).into());
            }
            Kind::Action => {}
        }
        props
    }

    fn all_properties(&self) -> Vec<(i32, HashMap<String, OwnedValue>)> {
        let mut props = vec![(self.id, self.props())];
        for item in self.children() {
            props.extend(item.all_properties());
        }
        props
    }

    fn layout(&self, depth: i32) -> ItemStruct {
        let children = if depth == 0 {
            Vec::new()
        } else {
            self.children()
                .iter()
                .map(|item| item_to_value(item.layout(depth.saturating_sub(1))))
                .collect()
        };
        (self.id, self.props(), children)
    }
}

fn pause_action_label(paused: bool) -> &'static str {
    if paused {
        tr("Resume")
    } else {
        tr("Pause")
    }
}

fn mute_action_label(muted: bool) -> &'static str {
    if muted {
        tr("Unmute")
    } else {
        tr("Mute")
    }
}

fn item_to_value(item: ItemStruct) -> OwnedValue {
    let s = StructureBuilder::new()
        .add_field(item.0)
        .add_field(item.1)
        .add_field(item.2)
        .build();
    OwnedValue::try_from(Value::from(s)).unwrap()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn controls(id: i64, name: &str, shuffle: bool, interval_secs: u32) -> PlaybackControls {
        PlaybackControls {
            playlist: Some((id, name.to_owned())),
            shuffle,
            interval_secs,
        }
    }

    fn checked(item: &Item) -> bool {
        i32::try_from(item.props().remove("toggle-state").unwrap()).unwrap() == 1
    }

    #[test]
    fn playlist_controls_follow_identity_across_grouping_and_removal() {
        let mut model = MenuModel::default();
        let a = controls(5, "A", true, 30);
        let b = controls(i64::MAX, "B", false, 0);
        let one = model.build(vec![a.clone()], false, false);
        let shuffle_a = &one.children()[4];
        assert!(checked(shuffle_a));
        assert!(one.find(ID_SHUFFLE).is_none());

        let both = model.build(vec![a, b.clone()], false, false);
        let groups = &both.children()[4..6];
        assert_eq!(groups[0].label, "A");
        assert_eq!(groups[1].label, "B");
        assert_eq!(&groups[0].children()[0], shuffle_a);
        assert!(checked(&groups[0].children()[1].children()[1]));
        let shuffle_b = &groups[1].children()[0];
        assert!(!checked(shuffle_b));
        assert!(checked(&groups[1].children()[1].children()[0]));
        assert!(matches!(
            shuffle_b.kind,
            Kind::Toggle {
                playlist: Some(i64::MAX),
                action: PlaybackAction::ToggleShuffle,
                ..
            }
        ));
        assert_eq!(both.layout(1).2.len(), both.children().len());
        assert_eq!(groups[0].layout(1).2.len(), 2);

        let remaining = model.build(vec![b], false, false);
        assert!(remaining.find(shuffle_a.id).is_none());
        assert_eq!(&remaining.children()[4], shuffle_b);

        let global = model.build(
            vec![PlaybackControls {
                playlist: None,
                shuffle: false,
                interval_secs: 300,
            }],
            false,
            false,
        );
        assert!(global.find(shuffle_b.id).is_none());
        assert!(!checked(global.find(ID_SHUFFLE).unwrap()));
        assert!(checked(global.find(ID_ROT_5M).unwrap()));
    }

    #[test]
    fn custom_interval_has_one_checked_radio_and_rename_keeps_the_target() {
        let mut model = MenuModel::default();
        let b = controls(4, "Same", false, 0);
        let both = model.build(vec![controls(3, "Same", true, 90), b.clone()], false, false);
        let first = &both.children()[4];
        let options = first.children()[1].children();
        assert_eq!(options.iter().filter(|item| checked(item)).count(), 1);
        let custom = options.last().unwrap();
        assert!(checked(custom));
        assert_eq!(custom.label, "00:01:30");
        let renamed = model.build(vec![controls(3, "New", true, 60), b], false, false);
        assert_eq!(renamed.find(first.id).unwrap().label, "New");
        assert!(renamed.find(custom.id).is_none());
    }
}
