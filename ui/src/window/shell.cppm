export module waywallen.vui_ui:window.shell;
import :backend.connection;
import :backend.plugin_translation;
import :discover.acquisition;
import :discover.detail_feed;
import :discover.detail_page;
import :discover.manage_feed;
import :discover.manage_page;
import :discover.page;
import :discover.tweak_state;
import :displays.page;
import :images.thumbnails;
import :library.badge_controls;
import :library.browser_controls;
import :library.detail_page;
import :library.filter_overlay;
import :library.management;
import :library.model;
import :library.page;
import :library.selection_sheet;
import :playlists.edit_feed;
import :playlists.editor;
import :playlists.sheet;
import :playlists.feed;
import :plugins.page;
import :plugins.settings_page;
import :presentation.now_playing;
import :settings.overlay;
import :status.page;
import :window.start_page;
import rstd;
import vui;
import vui.host.chrome;
import vui.material3;

using namespace rstd::prelude;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct LibraryPageInputs {
    vui::state::Value<LibrarySnapshot::Ptr> snapshot;
    vui::state::Value<NowPlayingSnapshot::Ptr> now_playing;
    cx::Action<void(ref<str>)> search;
    cx::Action<void(ref<str>)> search_edited;
    cx::Action<void()> more;
    cx::Action<void()> refresh;
    cx::Action<void()> scan;
    vui::state::Value<bool> scan_pending;
    rstd::rc::Rc<const OpenWallpaper> open;
    DetailPageInputs detail;
    FilterOverlayInputs filters;
    LibraryControlsInputs controls;
    LibraryManagementInputs management;
    mat::ClickAction refresh_library_sources;
    BadgeControls badges;
    vui::state::Value<Scalar> scale;
    ThumbnailStore *images;
    LibrarySelectionCardActions selection;
    LibrarySelectionSheetActions selection_sheet;
    mat::ClickAction discard_selection;
};

export struct DiscoverTweakScope {
    using Ptr = rstd::rc::Rc<const DiscoverTweakScope>;

    String source_id;
    TweakControlsInputs controls;
};

export struct DiscoverRouteInputs {
    DiscoverPageInputs page;
    DiscoverPageInputs artist_page;
    vui::state::Value<DiscoverTweakScope::Ptr> tweak_scope, artist_tweak_scope;
    vui::state::Value<rstd::sync::Arc<DiscoverTweakState>> tweak_preferences;
    vui::state::Value<PluginTranslations::Ptr> translations;
    cx::Action<void(ref<str>, ref<str>, bool)> set_badge_visibility;
    vui::state::Value<DiscoverDetail::Ptr> detail;
    vui::state::Value<DiscoverDetail::Ptr> artist_detail;
    vui::state::Value<Option<DiscoverArtist::Ptr>> artist;
    vui::state::Value<bool> artist_active;
    DiscoverDetailActions detail_actions;
    DiscoverDetailActions artist_detail_actions;
    cx::Action<void()> close_artist;
    cx::Action<void(bool)> set_visible;
    vui::state::Value<AcquisitionSnapshot::Ptr> acquisition;
    cx::Action<void(AcquisitionIntent)> submit_acquisition;
    vui::state::Value<RemoteManageSnapshot::Ptr> management;
    RemoteManageActions manage_actions;
    mat::ClickAction refresh_artist_helpers;
};

export struct PlaylistWindowInputs {
    vui::state::Value<PlaylistSnapshot::Ptr> state;
    cx::Action<void(int)> step;
    cx::Action<void(PlaylistPane)> set_pane;
    PlaylistActions actions;
    vui::state::Value<PlaylistEditSnapshot::Ptr> editor;
    PlaylistEditorActions editor_actions;
};

export struct PluginWindowInputs {
    PluginManageInputs page;
    vui::state::Value<bool> picking_file;
    mat::ClickAction refresh, close;
    PluginSettingsInputs settings;
    mat::ClickAction close_settings;
};

export [[vui::compose]]
auto shell(vui::host::WindowCaption *caption, vui::state::Value<vui::Size> viewport, vui::state::Value<DaemonView> connection,
           LibraryPageInputs library, DiscoverRouteInputs discover,
           DisplaysPageInputs displays, StatusPageInputs diagnostics, PlaylistWindowInputs playlists,
           PluginWindowInputs plugins,
           vui::state::Value<mat::Theme> appearance,
           vui::state::Value<cx::LocaleContext> language, SettingsOverlayInputs settings,
           mat::SnackbarHostState notices, vui::state::Value<PageRequest> page_request) -> cx::Element;
} // namespace waywallen::vui_ui
