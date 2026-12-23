export module waywallen.vui_ui:settings.overlay;
import :images.thumbnail_cache;
import :presentation.targets;
import :settings.image_cache_preferences;
import :settings.page_feed;
import :settings.preferences;
import :settings.updates;
import rstd;
import vui;
import vui.compose;

using namespace rstd::prelude;
using vui::Size;
namespace cx = vui::compose;

namespace waywallen::vui_ui {
export template <class View>
struct DiskCacheInputs {
    vui::state::Value<View> view;
    cx::Action<void()> clear;
    cx::Action<void(u32)> set_maximum;
};

export struct SettingsOverlayInputs {
    vui::state::Value<AppearancePreferences> preferences;
    vui::state::Value<String> error;
    cx::Action<void(AppearancePreferences)> save;
    vui::state::Value<SettingsSnapshot::Ptr> global;
    cx::Action<void(SettingsEdit)> edit;
    cx::Action<void(SnapshotAction)> manage_snapshots;
    cx::Action<void()> refresh, flush, refresh_playback_streams;
    cx::Action<void(bool)> set_autostart;
    cx::Action<void(ref<str>)> open_log;
    vui::state::Value<TargetSnapshot::Ptr> exclusion_targets;
    vui::state::Value<ImageCachePreferences> image_caches;
    cx::Action<void(ImageCacheEdit)> set_image_cache;
    DiskCacheInputs<NetworkThumbnailCacheView> network_cache;
    DiskCacheInputs<LocalThumbnailCacheView> local_cache;
    vui::state::Value<bool> quit_with_daemon;
    cx::Action<void(bool)> set_quit_with_daemon;
    vui::state::Value<AppUpdateSnapshot::Ptr> updates;
    cx::Action<void()> check_for_updates;
    cx::Action<void(bool)> set_update_check;
    vui::state::Value<bool> single_ui_instance;
    bool single_ui_supported;
    cx::Action<void(bool)> set_single_ui_instance;
    vui::state::Value<bool> diagnostics_panel;
    cx::Action<void(bool)> set_diagnostics_panel;
};

export [[vui::compose]]
auto settings_overlay(Size viewport, const SettingsOverlayInputs &inputs,
                      cx::Action<void()> close, bool standalone_about = false,
                      ref<str> daemon_version = {}) -> cx::Element;
} // namespace waywallen::vui_ui
